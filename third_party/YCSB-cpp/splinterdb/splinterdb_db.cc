#include "splinterdb_db.h"
#include "core/core_workload.h"
#include "core/db_factory.h"
#include <splinterdb/default_data_config.h>
#include <charconv>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>

namespace {
using Props = ycsbc::utils::Properties;
uint64_t U64(const Props& p, const char* n, uint64_t d) {
  const auto s=p.GetProperty(n,std::to_string(d)); uint64_t v=0;
  auto r=std::from_chars(s.data(),s.data()+s.size(),v);
  if(r.ec!=std::errc{}||r.ptr!=s.data()+s.size()) throw std::runtime_error(std::string("invalid ")+n+"="+s);
  return v;
}
bool Bool(const Props& p,const char*n,bool d) { auto s=p.GetProperty(n,d?"true":"false"); if(s=="true"||s=="1")return true;if(s=="false"||s=="0")return false;throw std::runtime_error(std::string("invalid ")+n+"="+s); }
std::string Encode(const std::vector<ycsbc::DB::Field>& fs) { std::string o; for(auto&f:fs){uint32_t n=f.name.size(),v=f.value.size();o.append((char*)&n,4);o+=f.name;o.append((char*)&v,4);o+=f.value;}return o; }
bool Decode(slice s,std::vector<ycsbc::DB::Field>&fs){size_t p=0;auto*d=(const char*)slice_data(s);size_t z=slice_length(s);while(p<z){uint32_t n,v;if(z-p<4)return false;memcpy(&n,d+p,4);p+=4;if(z-p<n+4)return false;std::string name(d+p,n);p+=n;memcpy(&v,d+p,4);p+=4;if(z-p<v)return false;fs.push_back({std::move(name),std::string(d+p,v)});p+=v;}return true;}
}
namespace ycsbc {
std::mutex SplinterDB::mu_; splinterdb* SplinterDB::db_=nullptr; unsigned SplinterDB::refs_=0;
void SplinterDB::Init(){std::lock_guard<std::mutex>l(mu_);++refs_;if(db_)return;static data_config dc;default_data_config_init(&dc);splinterdb_config c{};static std::string path;path=props_->GetProperty("splinterdb.dbpath","./splinter-ycsb.db");c.filename=path.c_str();c.data_cfg=&dc;c.cache_size=U64(*props_,"splinterdb.cache_mb",64)<<20;c.disk_size=U64(*props_,"splinterdb.disk_gb",64)<<30;c.page_size=U64(*props_,"splinterdb.page_kb",4)<<10;c.extent_size=U64(*props_,"splinterdb.extent_kb",128)<<10;c.memtable_capacity=U64(*props_,"splinterdb.memtable_mb",24)<<20;c.fanout=U64(*props_,"splinterdb.fanout",8);c.io_async_queue_depth=U64(*props_,"splinterdb.io_qd",256);c.filter_hash_size=U64(*props_,"splinterdb.filter_hash_bits",26);c.use_log=Bool(*props_,"splinterdb.use_log",true);c.checkpoint_log_size_bytes=U64(*props_,"splinterdb.checkpoint_mb",256)<<20;c.num_memtable_bg_threads=U64(*props_,"splinterdb.memtable_bg",0);c.num_normal_bg_threads=U64(*props_,"splinterdb.normal_bg",0);c.queue_scale_percent=U64(*props_,"splinterdb.queue_scale",100);c.prefetch_budget=U64(*props_,"splinterdb.prefetch_kb",0)<<10;c.disable_scan_prefetch=!Bool(*props_,"splinterdb.scan_prefetch",true);c.use_stats=1;if(Bool(*props_,"splinterdb.direct",false))c.io_flags=O_DIRECT|O_RDWR|O_CREAT;if(Bool(*props_,"splinterdb.open_existing",false)){if(splinterdb_open(&c,&db_))throw std::runtime_error("splinterdb_open failed: "+path);}else if(splinterdb_create(&c,&db_))throw std::runtime_error("splinterdb_create failed: "+path);}
void SplinterDB::Cleanup(){std::lock_guard<std::mutex>l(mu_);if(refs_&&--refs_==0)splinterdb_close(&db_);}
DB::Status SplinterDB::Read(const std::string&,const std::string&k,const std::vector<std::string>*wanted,std::vector<Field>&out){char buf[4096];splinterdb_lookup_result r;splinterdb_lookup_result_init(db_,&r,SPLINTERDB_LOOKUP_VALUE,sizeof(buf),buf);int rc=splinterdb_lookup(db_,slice_create(k.size(),k.data()),&r);if(rc){splinterdb_lookup_result_deinit(&r);return kError;}if(!splinterdb_lookup_found(&r)){splinterdb_lookup_result_deinit(&r);return kNotFound;}slice v;if(splinterdb_lookup_result_value(&r,&v)){splinterdb_lookup_result_deinit(&r);return kError;}std::vector<Field>all;bool ok=Decode(v,all);splinterdb_lookup_result_deinit(&r);if(!ok)return kError;if(!wanted)out=std::move(all);else for(auto&f:all)for(auto&n:*wanted)if(f.name==n)out.push_back(f);return kOK;}
DB::Status SplinterDB::Insert(const std::string&,const std::string&k,std::vector<Field>&v){auto raw=Encode(v);return splinterdb_insert(db_,slice_create(k.size(),k.data()),slice_create(raw.size(),raw.data()),nullptr)?kError:kOK;}
DB::Status SplinterDB::Update(const std::string&t,const std::string&k,std::vector<Field>&v){int fc=std::stoi(props_->GetProperty(CoreWorkload::FIELD_COUNT_PROPERTY,CoreWorkload::FIELD_COUNT_DEFAULT));if((int)v.size()==fc)return Insert(t,k,v);std::vector<Field>cur;auto s=Read(t,k,nullptr,cur);if(s!=kOK)return s;for(auto&x:v){bool f=false;for(auto&o:cur)if(o.name==x.name){o.value=x.value;f=true;break;}if(!f)cur.push_back(x);}return Insert(t,k,cur);}
DB::Status SplinterDB::Delete(const std::string&,const std::string&k){return splinterdb_delete(db_,slice_create(k.size(),k.data()),nullptr)?kError:kOK;}
// Range scan: SplinterDB's iterator merges the memtable, branches and the
// trunk itself; we take `len` records from the first key >= `k` and decode
// each value with the same field encoding Insert wrote. Values are copied out
// before next() because get_current's slices only live until the iterator
// moves. Iterator errors surface through status(); end-of-range is not one.
DB::Status SplinterDB::Scan(const std::string&,const std::string&k,int len,const std::vector<std::string>*wanted,std::vector<std::vector<Field>>&out){
  splinterdb_iterator*it=nullptr;
  if(splinterdb_iterator_init(db_,&it,greater_than_or_equal,slice_create(k.size(),k.data())))return kError;
  Status st=kOK;
  for(int i=0;i<len&&splinterdb_iterator_valid(it);++i,splinterdb_iterator_next(it)){
    slice key,val;splinterdb_iterator_get_current(it,&key,&val);
    std::vector<Field>all;if(!Decode(val,all)){st=kError;break;}
    out.emplace_back();auto&row=out.back();
    if(!wanted)row=std::move(all);else for(auto&f:all)for(auto&n:*wanted)if(f.name==n)row.push_back(f);
  }
  if(st==kOK&&splinterdb_iterator_status(it)!=0)st=kError;
  splinterdb_iterator_deinit(it);
  return st;
}
DB* NewSplinterDB(){return new SplinterDB;} namespace{const bool registered=DBFactory::RegisterDB("splinterdb",NewSplinterDB);}
}
