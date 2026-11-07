// Production framed reader against a deterministic file with counted reads.
// The fake I/O is confined to this executable; native recovery tests separately
// exercise Directory and pool storage through the production backend.
#include "wal_frame.h"
#include "storage_io.h"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <tuple>
namespace {
namespace frame=axiom::wal_frame;
std::vector<uint8_t> image;
size_t calls=0,read_bytes=0,maximum_read=0,short_read=0;
unsigned opened=0;bool interrupts=false;
void Check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
void Append(uint64_t sequence,size_t bytes){
 axiom::WriteBatch batch;Check(batch.Put("key-"+std::to_string(sequence),std::string(bytes,char(sequence))).ok(),"fixture put");
 const auto data=batch.Data();const auto header=frame::Header(frame::kBatchMagic,data.size(),sequence);
 image.insert(image.end(),header.begin(),header.end());image.insert(image.end(),data.data(),data.data()+data.size());
 const auto end=image.size();image.resize(end+frame::kTrailer);frame::Store64(image.data()+end,frame::Checksum(data.data(),data.size()));
}
using Result=std::tuple<uint64_t,uint64_t,uint64_t,uint64_t,bool,std::vector<std::pair<uint64_t,std::string>>>;
Result Read(size_t allowance){
 std::vector<std::pair<uint64_t,std::string>> records;
 const auto r=frame::Read("fixture",image.size(),[&](uint64_t seq,const axiom::WriteBatch& b){records.emplace_back(seq,b.Data().ToString());},false,allowance);
 Check(opened==0,"descriptor leak");return {r.frames,r.first,r.last,r.valid_bytes,r.incomplete_tail,std::move(records)};
}
}
namespace axiom::storage {
int open(const char*,int flags,mode_t){Check((flags&O_ACCMODE)==O_RDONLY&&opened==0,"open mode");++opened;return 77;}
int close(int fd){Check(fd==77&&opened==1,"close identity");--opened;return 0;}
int fstat(int fd,struct stat* out){Check(fd==77,"stat identity");*out={};out->st_size=image.size();return 0;}
ssize_t pread(int fd,void* out,size_t bytes,off_t offset){
 Check(fd==77&&offset>=0,"read identity");++calls;
 if(interrupts&&calls%7==0){errno=EINTR;return -1;}
 if(uint64_t(offset)>=image.size())return 0;
 auto n=std::min(bytes,image.size()-size_t(offset));if(short_read)n=std::min(n,short_read);
 maximum_read=std::max(maximum_read,bytes);read_bytes+=n;std::memcpy(out,image.data()+offset,n);return n;
}
}
int main(){try{
 image.resize(frame::kPage);const auto h=frame::Header(frame::kFileMagic,frame::kPage,0);std::copy(h.begin(),h.end(),image.begin());
 for(uint64_t seq=0;seq<10000;++seq)Append(seq,seq%31==0?128:120);
 Append(10000,2*65536+19); // Payload spans several windows and a partial last page.
 const auto reference=Read(0);const auto direct_calls=calls;calls=read_bytes=maximum_read=0;
 Check(Read(65536)==reference,"buffer changed complete frames or values");
 Check(read_bytes==image.size()&&maximum_read<=65536,"buffer reread input or exceeded budget");
 Check(calls==(image.size()+65535)/65536&&calls*100<direct_calls,"sequential I/O did not coalesce");
 const auto buffered_calls=calls;
 for(size_t allowance:{size_t{4095},size_t{4096},size_t{65537}})Check(Read(allowance)==reference,"window alignment changed output");
 short_read=17;interrupts=true;Check(Read(65536)==reference,"short read or EINTR changed output");
 image.back()^=1;bool rejected=false;try{Read(65536);}catch(const std::system_error& e){rejected=e.code()==std::errc::illegal_byte_sequence;}
 Check(rejected&&opened==0,"bad checksum accepted or descriptor leaked");
 std::cout<<"WAL BUFFER PASS bytes="<<image.size()<<" direct_calls="<<direct_calls<<" buffered_calls="<<buffered_calls<<'\n';return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
