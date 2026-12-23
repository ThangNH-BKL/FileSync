#include "framework.h"
#include "MiniTest.h"
#include <cstdlib>
#include <string>
#include <utility>
int main(int argc,char** argv){
    std::setvbuf(stdout,nullptr,_IONBF,0);
    if(argc!=3)return 2;
    auto& cases=mt::Registry();
    auto all=std::move(cases);cases.clear();
    const int part=std::atoi(argv[1]), count=std::atoi(argv[2]);
    if(count<1||part<0||part>=count)return 2;
    for(size_t i=0;i<all.size();++i)if(i%count==part)cases.push_back(all[i]);
    std::printf("group %d/%d total=%zu\n",part+1,count,all.size());
    WSADATA wsa{};
    if(WSAStartup(MAKEWORD(2,2),&wsa)!=0)return 2;
    const int result=mt::RunAll();
    WSACleanup();
    return result;
}
