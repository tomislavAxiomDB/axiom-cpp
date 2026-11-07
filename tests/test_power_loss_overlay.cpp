// Validate the fault injector independently: a completed sync must never be
// undone, even when the next partial-page write/sync uses a descriptor alias.
#include "support/power_loss_overlay.h"
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <sys/wait.h>
#include <unistd.h>

namespace {
void Check(bool ok,const char* message) { if(!ok) throw std::runtime_error(message); }
void Run(const std::filesystem::path& root,const std::string& mode,bool data_only=false) {
    std::filesystem::create_directories(root);
    const auto child=::fork();Check(child>=0,"fork failed");
    if(!child) {
        const int fd=::open((root/"file").c_str(),O_CREAT|O_EXCL|O_RDWR,0600);
        const int receipt=::open((root/"injection.json").c_str(),O_CREAT|O_EXCL|O_WRONLY,0600);
        if(fd<0||receipt<0) ::_exit(90);
        std::array<char,8192> bytes;bytes.fill('O');
        if(::pwrite(fd,bytes.data(),bytes.size(),0)!=ssize_t(bytes.size())||::fsync(fd)) ::_exit(91);
        power_loss::Arm(root,mode,data_only?1:2,1,receipt,data_only);
        bytes.fill('D');
        if(::pwrite(fd,bytes.data(),bytes.size(),0)!=ssize_t(bytes.size())||::fdatasync(fd)) ::_exit(92);
        const int alias=::dup(fd);if(alias<0)::_exit(93);::close(fd);
        bytes.fill('V');
        {
            power_loss::DataWriteScope scope(data_only);
            if(::pwrite(alias,bytes.data(),bytes.size()-64,32)!=ssize_t(bytes.size()-64))::_exit(94);
        }
        ::fsync(alias);::_exit(95);
    }
    int status=0;pid_t got;do{got=::waitpid(child,&status,0);}while(got<0&&errno==EINTR);
    Check(got==child&&WIFEXITED(status)&&WEXITSTATUS(status)==86,"overlay did not inject loss");
    std::ifstream input(root/"file",std::ios::binary);
    const std::string actual((std::istreambuf_iterator<char>(input)),{});
    Check(actual.size()==8192,"overlay changed durable length");
    size_t old=0,pending=0;
    for(size_t i=0;i<actual.size();++i) {
        Check(actual[i]=='D'||actual[i]=='V',"completed sync was lost");
        if(i<32||i>=actual.size()-32)Check(actual[i]=='D',"unwritten bytes changed");
        old+=actual[i]=='D';pending+=actual[i]=='V';
    }
    Check(old>64,"no volatile write was lost");
    Check(mode=="drop"?pending==0:pending>0,"loss mode did not preserve expected subset");
    if(data_only) {
        std::ifstream receipt(root/"injection.json");
        const std::string report((std::istreambuf_iterator<char>(receipt)),{});
        Check(report.find("\"restored_data_pages\":")!=std::string::npos &&
              report.find("\"restored_data_pages\":0")==std::string::npos,
              "data-filtered injection did not identify actual data loss");
    }
}
}
int main(int argc,char** argv) {
    try {
        Check(argc==2,"usage: test_power_loss_overlay ROOT");const std::filesystem::path root=argv[1];
        Check(!std::filesystem::exists(root),"output root must be fresh");
        for(const auto* mode:{"drop","subset","tear"})Run(root/mode,mode);
        for(const auto* mode:{"drop","subset","tear"})Run(root/(std::string("data-")+mode),mode,true);
        std::cout<<"PASS completed-sync retention, descriptor alias, partial-page drop/subset/tear\n";return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
