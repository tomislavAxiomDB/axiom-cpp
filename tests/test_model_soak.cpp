// Long-lived correctness worker. The controller owns elapsed-time scheduling,
// process crashes and retained evidence; engine fixture settings stay fixed.
#include "support/model_fixture.h"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sstream>
#include <sys/resource.h>

namespace {
Json EncodeModel(const Model& model) {
    Json out=Json::array();
    for(const auto& [family,values]:model) {
        Json records=Json::array();for(const auto& [key,value]:values)records.push_back({Hex(key),Hex(value)});
        out.push_back({{"family",family},{"records",std::move(records)}});
    }
    return out;
}
Model DecodeModel(const Json& input) {
    Model model;
    for(const auto& family:input)for(const auto& record:family.at("records"))
        Require(model[family.at("family")].emplace(Unhex(record.at(0)),Unhex(record.at(1))).second,"duplicate saved model key");
    return model;
}
void DurableSave(const std::filesystem::path& path,const Json& value) {
    Require(!std::filesystem::exists(path),"soak state must have a fresh path");
    Save(path,value);const int fd=::open(path.c_str(),O_RDONLY|O_CLOEXEC);
    Require(fd>=0,"state open failed");const auto synced=::fsync(fd);::close(fd);Require(synced==0,"state sync failed");
    const int directory=::open(path.parent_path().c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    Require(directory>=0,"state parent open failed");const auto committed=::fsync(directory);::close(directory);Require(committed==0,"state directory sync failed");
}
Json Statistics(Harness& h) {
    Json result;std::ifstream input("/proc/self/status");std::string line;
    while(std::getline(input,line))for(const auto* field:{"VmRSS:","VmHWM:"})if(line.rfind(field,0)==0) {
        std::istringstream values(line.substr(std::strlen(field)));uint64_t kb=0;values>>kb;result[field]=kb*1024;
    }
    uint64_t files=0,bytes=0;
    for(const auto& entry:axiom::storage::fs::directory_iterator(h.directory)) {
        std::error_code error;const auto regular=axiom::storage::fs::is_regular_file(entry.path(),error);
        if(error==std::errc::no_such_file_or_directory)continue;
        Ok(axiom::Status::FromError(error));
        if(!regular)continue;
        const auto size=axiom::storage::fs::file_size(entry.path(),error);
        if(error==std::errc::no_such_file_or_directory)continue;
        Ok(axiom::Status::FromError(error));++files;bytes+=size;
    }
    uint64_t live=0,records=0;for(const auto& [family,values]:h.model){(void)family;for(const auto& [key,value]:values){live+=key.size()+value.size();++records;}}
    result["logical_files"]=files;result["logical_file_bytes"]=bytes;result["model_live_bytes"]=live;result["model_records"]=records;
    if(h.mount){const auto pool=h.mount->stats();result["pool_allocated_bytes"]=pool.allocated_bytes;result["pool_reserved_bytes"]=pool.reserved_bytes;}
    return result;
}
void Reply(int fd,const Json& message) {
    const auto bytes=message.dump()+"\n";size_t done=0;
    while(done<bytes.size()){
        const auto count=::write(fd,bytes.data()+done,bytes.size()-done);
        if(count<0&&errno==EINTR)continue;
        Require(count>0,"soak report pipe failed");done+=size_t(count);
    }
}
}
int main(int argc,char** argv) {
    std::filesystem::path root;Json trace,command;size_t step=0;int report=-1;
    try {
        Require(argc==10,"usage: test_model_soak ROOT directory|pool SEED OPS_PER_CYCLE KEYS SNAPSHOTS VALUE_BYTES REPORT_FD STATE_OR_DASH");
        const auto number=[](const char* text){size_t end=0;const auto n=std::stoull(text,&end);Require(text[0]!='-'&&end==std::string(text).size(),"invalid unsigned argument");return n;};
        root=argv[1];const std::string backend=argv[2];Require(backend=="directory"||backend=="pool","invalid backend");
        const uint64_t initial_seed=number(argv[3]),operations=number(argv[4]),key_count=number(argv[5]),snapshot_count=number(argv[6]),value_bytes=number(argv[7]);
        const auto fd=number(argv[8]);Require(fd<=INT32_MAX,"invalid report descriptor");report=int(fd);
        const Json definition={{"backend",backend},{"initial_seed",initial_seed},{"operations_per_cycle",operations},
            {"keys",key_count},{"snapshots",snapshot_count},{"value_bytes",value_bytes}};
        const bool existing=std::string(argv[9])!="-";Json state;
        if(existing){std::ifstream input(argv[9]);Require(bool(input),"cannot open saved model");input>>state;Require(state.at("definition")==definition,"soak definition drift");}
        else{Require(!std::filesystem::exists(root),"fresh soak root already exists");std::filesystem::create_directories(root);}
        auto domain=Generate(initial_seed,1,key_count,snapshot_count,value_bytes,true,backend=="pool");
        std::vector<std::string> keys;for(const auto& key:domain.at("keys"))keys.push_back(Unhex(key));
        Harness harness(root,true,backend=="pool",snapshot_count,std::move(keys),existing);
        uint64_t seed=initial_seed,cycles=0,completed=0;
        if(existing){harness.model=DecodeModel(state.at("model"));seed=state.at("next_seed");cycles=state.at("cycles");completed=state.at("completed_operations");harness.coverage=state.at("coverage").get<std::map<std::string,size_t>>();harness.CheckAll();}
        Reply(report,{{"state","READY"},{"resumed",existing},{"cycles",cycles},{"completed_operations",completed},{"statistics",Statistics(harness)}});
        std::string line;
        while(std::getline(std::cin,line)) {
            command=Json::parse(line);const auto kind=command.at("command").get<std::string>();
            if(kind=="cycle") {
                trace=Generate(seed,operations,key_count,snapshot_count,value_bytes,true,backend=="pool");step=0;
                for(const auto& op:trace.at("operations")) {
                    // The controller owns the requested crash/reopen cadence.
                    // Graceful reopen already has a separate mixed-model gate.
                    if(op.at("op")!="reopen"){harness.Run(op);++completed;}++step;
                }
                ++seed;++cycles;
                Reply(report,{{"state","CYCLE"},{"seed",seed-1},{"cycles",cycles},{"completed_operations",completed},
                    {"coverage",harness.coverage},{"statistics",Statistics(harness)}});
            } else if(kind=="checkpoint") {
                const std::filesystem::path destination=command.at("path").get<std::string>();
                Require(!std::filesystem::exists(destination),"checkpoint must be fresh");std::filesystem::create_directories(destination);
                axiom::CheckpointInfo info;Ok(harness.db->CreateCheckpoint((destination/"db").string(),&info));
                Ok(axiom::Checkpoint::Verify((destination/"db").string()));
                Harness copy(destination,true,false,1,harness.keys,true);copy.model=harness.model;copy.CheckAll();copy.families={};Ok(copy.db->Close());copy.db.reset();
                Reply(report,{{"state","CHECKPOINT"},{"path",destination.string()},{"files",info.files},{"copied_bytes",info.copied_bytes},
                    {"cycles",cycles},{"completed_operations",completed},{"statistics",Statistics(harness)}});
            } else if(kind=="freeze") {
                harness.snapshots.assign(snapshot_count,{});Ok(harness.db->SyncWAL());harness.CheckAll();
                state={{"definition",definition},{"next_seed",seed},{"cycles",cycles},{"completed_operations",completed},
                    {"coverage",harness.coverage},{"model",EncodeModel(harness.model)}};
                const std::filesystem::path destination=command.at("path").get<std::string>();DurableSave(destination,state);
                Reply(report,{{"state","FROZEN"},{"path",destination.string()},{"cycles",cycles},{"completed_operations",completed},{"statistics",Statistics(harness)}});
            } else if(kind=="stop") {
                harness.CheckAll();const auto statistics=Statistics(harness);harness.snapshots.clear();harness.families={};Ok(harness.db->Close());harness.db.reset();harness.mount.reset();
                Reply(report,{{"state","STOPPED"},{"cycles",cycles},{"completed_operations",completed},{"coverage",harness.coverage},{"statistics",statistics}});return 0;
            } else throw std::runtime_error("unknown soak command");
        }
        throw std::runtime_error("controller closed input without stop");
    }catch(const std::exception& error){
        Json failure={{"state","FAILED"},{"error",error.what()},{"command",command},{"completed_cycle_steps",step}};
        if(!root.empty()&&std::filesystem::exists(root)){Save(root/"soak-failure.json",failure);if(!trace.empty())Save(root/"failed-cycle-trace.json",trace);}
        if(report>=0)try{Reply(report,failure);}catch(...){}
        std::cerr<<"SOAK FAILED "<<error.what()<<std::endl;return 1;
    }
}
