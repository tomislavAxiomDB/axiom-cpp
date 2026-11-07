// Bounded WAL power-loss gate. The pending atomic program fits the existing
// correctness memtable, so these cases do not claim flush/namespace coverage.
#include "support/model_fixture.h"
#include "support/power_loss_overlay.h"
#include <cerrno>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#include <thread>

namespace {
Json Change(const char* kind, size_t family, const std::string& key, char value) {
    return {{"kind",kind},{"family",family},{"key",Hex(key)},
            {"value",Hex(std::string(12000,value))}};
}
Model Reference(const Model& old, const Json& program) {
    auto next=old;
    for (const auto& change:program.at("changes")) Apply(next[change.at("family")],change);
    return next;
}
bool Matches(Harness& h, const Model& model) {
    for (size_t family=0;family<3;++family) {
        Values actual; auto cursor=h.db->NewIterator({},h.Family(family));
        for (cursor->SeekToFirst();cursor->Valid();cursor->Next())
            Require(actual.emplace(cursor->key().ToString(),cursor->value().ToString()).second,"duplicate recovered key");
        Ok(cursor->status()); if (actual!=View(model,h.Family(family).id())) return false;
    }
    return true;
}
void Child(const std::filesystem::path& root, bool pool, const std::string& mode,
           unsigned boundary, uint64_t seed, const Json& initial, const Json& pending,
           const std::vector<std::string>& keys, int ack, int receipt) {
    try {
        Harness h(root,true,pool,1,keys); h.Run(initial); Ok(h.db->SyncWAL());
        const char committed='A'; Require(::write(ack,&committed,1)==1,"initial acknowledgement failed");
        power_loss::Arm(root,mode,boundary,seed,receipt);
        h.Run(pending);
        // A run which reaches here without the injection cannot qualify.
        ::_exit(88);
    } catch (const std::exception& error) {
        std::cerr<<"power-loss child failed: "<<error.what()<<std::endl; ::_exit(89);
    }
}
}
int main(int argc,char** argv) {
    std::filesystem::path root; pid_t child=-1; bool reaped=false;
    try {
        Require(argc==7,"usage: test_power_loss_model ROOT directory|pool drop|subset|tear batch|transaction DIRTY_SYNC_BOUNDARY SEED");
        root=argv[1]; const std::string backend=argv[2],mode=argv[3],program=argv[4];
        Require(backend=="directory"||backend=="pool","invalid backend");
        Require(program=="batch"||program=="transaction","invalid atomic program");
        const auto number=[](const char* text) {
            size_t end=0; const auto n=std::stoull(text,&end);
            Require(text[0]!='-'&&end==std::string(text).size(),"invalid unsigned argument");return n;
        };
        const auto boundary=number(argv[5]),seed=number(argv[6]);
        Require(boundary>0&&boundary<3&&(backend=="pool"||boundary==1),"invalid sync boundary");
        Require(!std::filesystem::exists(root),"output root must be fresh");
        std::filesystem::create_directories(root);
        const Json initial={{"op","batch"},{"sync",true},{"changes",Json::array({
            Change("put",0,"k0",'a'),Change("put",1,"k1",'b'),Change("put",2,"k2",'c')})}};
        const Json pending={{"op",program},{"sync",true},{"abort",false},{"pessimistic",false},
            {"serializable",true},{"changes",Json::array({Change("put",0,"ka",'\0'),
                Change("delete",1,"k1",'x'),Change("merge",2,"k2",'d'),Change("put",1,"kb",'e')})}};
        const std::vector<std::string> keys{"k0","k1","k2","ka","kb"};
        Save(root/"trace.json",{{"initial",initial},{"pending",pending},{"backend",backend},
            {"mode",mode},{"dirty_sync_boundary",boundary},{"seed",seed}});
        const auto old=Reference({},initial),next=Reference(old,pending);
        int pipefd[2]; Require(::pipe(pipefd)==0,"pipe failed");
        const int receipt=::open((root/"injection.json").c_str(),O_WRONLY|O_CREAT|O_EXCL,0600);
        Require(receipt>=0,"injection receipt open failed");
        child=::fork();Require(child>=0,"fork failed");
        if (!child) { ::close(pipefd[0]); Child(root,backend=="pool",mode,unsigned(boundary),seed,initial,pending,keys,pipefd[1],receipt); }
        ::close(pipefd[1]);::close(receipt);
        int status=0; const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
        for (;;) {
            const auto got=::waitpid(child,&status,WNOHANG);
            if (got==child) { reaped=true;break; }
            if (got<0&&errno==EINTR) continue;
            Require(got==0,"waitpid failed");
            Require(std::chrono::steady_clock::now()<deadline,"power-loss child deadline exceeded");
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        Require(WIFEXITED(status)&&WEXITSTATUS(status)==86,"child did not complete the selected power-loss injection; status="+std::to_string(status));
        char ack=0;Require(::read(pipefd[0],&ack,1)==1&&ack=='A',"initial synchronous batch was not acknowledged");::close(pipefd[0]);
        Json injection;std::ifstream(root/"injection.json")>>injection;
        Require(injection.at("state")=="INJECTED"&&injection.at("restored_pages").get<size_t>()>0,"no loss evidence");
        Harness recovered(root,true,backend=="pool",1,keys,true);
        const bool before=Matches(recovered,old),after=Matches(recovered,next);
        Require(before||after,"power-loss recovery lost an acknowledged write or exposed a partial atomic program");
        recovered.model=before?old:next;recovered.CheckAll();recovered.families={};Ok(recovered.db->Close());recovered.db.reset();recovered.mount.reset();
        Save(root/"result.json",{{"state","PASS"},{"backend",backend},{"program",program},{"injection",injection},
            {"recovered",before?"last acknowledged synchronous prefix":"complete pending atomic program"},
            {"scope","Test-only physical page-loss emulation for existing-file WAL batch/transaction; no namespace, flush, io_uring-write or full-device qualification."}});
        std::cout<<"POWER LOSS MODEL PASS "<<backend<<' '<<program<<' '<<mode<<' '<<boundary<<std::endl;return 0;
    } catch(const std::exception& error) {
        if(child>0&&!reaped) {::kill(child,SIGKILL);int status=0;while(::waitpid(child,&status,0)<0&&errno==EINTR){}}
        if(!root.empty()&&std::filesystem::exists(root/"trace.json")) Save(root/"failure.json",{{"state","FAILED"},{"error",error.what()}});
        std::cerr<<"POWER LOSS MODEL FAILED "<<error.what()<<std::endl;return 1;
    }
}
