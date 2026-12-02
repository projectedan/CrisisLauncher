#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include <chrono>
#include <vector>
#include <map>
#include <tuple>
#include <cstdio>
#include <cstdlib>
#include <string>
struct Thread {DWORD id;HANDLE h;ULONG64 start;};
int main(int argc,char** argv){if(argc!=4&&argc!=5)return 2;DWORD pid=std::strtoul(argv[1],nullptr,10);double seconds=std::atof(argv[2]);HANDLE process=OpenProcess(PROCESS_QUERY_INFORMATION|PROCESS_VM_READ,FALSE,pid);if(!process)return 3;
HANDLE snap=CreateToolhelp32Snapshot(TH32CS_SNAPMODULE|TH32CS_SNAPMODULE32,pid);MODULEENTRY32 module{};module.dwSize=sizeof(module);if(!Module32First(snap,&module))return 4;const uintptr_t base=(uintptr_t)module.modBaseAddr,end=base+module.modBaseSize;CloseHandle(snap);
std::vector<Thread> threads;snap=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);THREADENTRY32 te{};te.dwSize=sizeof(te);for(BOOL ok=Thread32First(snap,&te);ok;ok=Thread32Next(snap,&te))if(te.th32OwnerProcessID==pid){HANDLE h=OpenThread(THREAD_SUSPEND_RESUME|THREAD_GET_CONTEXT|THREAD_QUERY_INFORMATION,FALSE,te.th32ThreadID);if(h){ULONG64 cycles=0;QueryThreadCycleTime(h,&cycles);threads.push_back({te.th32ThreadID,h,cycles});}}CloseHandle(snap);
std::map<std::pair<DWORD,unsigned>,unsigned> phaseHits;const uintptr_t phaseAddress=argc==5?base+std::strtoull(argv[4],nullptr,16):0;
std::map<std::tuple<DWORD,uintptr_t,uintptr_t>,unsigned> hits;std::map<DWORD,unsigned> totals;unsigned rounds=0;auto start=std::chrono::steady_clock::now();
while(std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count()<seconds){for(auto& t:threads){if(SuspendThread(t.h)==DWORD(-1))continue;CONTEXT c{};c.ContextFlags=CONTEXT_CONTROL;bool ok=GetThreadContext(t.h,&c)!=0;uintptr_t caller=0;if(ok&&(c.Rip<base||c.Rip>=end)){uintptr_t stack[1024];SIZE_T count=0;ReadProcessMemory(process,(void*)c.Rsp,stack,sizeof(stack),&count);for(size_t i=0;i<count/8;++i)if(stack[i]>=base+0x1000&&stack[i]<end){caller=stack[i];break;}}if(ok&&phaseAddress){uint64_t slots[32]{};SIZE_T bytes=0;if(ReadProcessMemory(process,(void*)phaseAddress,slots,sizeof(slots),&bytes))for(auto slot:slots)if((slot>>32)==t.id){++phaseHits[{t.id,unsigned(slot)}];break;}}ResumeThread(t.h);if(ok){++hits[{t.id,c.Rip,caller}];++totals[t.id];}}++rounds;Sleep(2);}
FILE* phases=std::fopen((std::string(argv[3])+".phases").c_str(),"w");if(phases){for(auto [key,n]:phaseHits)std::fprintf(phases,"%lu %u %u\n",key.first,key.second,n);std::fclose(phases);}
FILE* modules=std::fopen((std::string(argv[3])+".modules").c_str(),"w");
if(modules){HANDLE ms=CreateToolhelp32Snapshot(TH32CS_SNAPMODULE|TH32CS_SNAPMODULE32,pid);MODULEENTRY32 me{};me.dwSize=sizeof(me);for(BOOL ok=Module32First(ms,&me);ok;ok=Module32Next(ms,&me))std::fprintf(modules,"%llx %llx %s\n",(unsigned long long)me.modBaseAddr,(unsigned long long)me.modBaseAddr+me.modBaseSize,me.szExePath);CloseHandle(ms);std::fclose(modules);}
FILE* f=std::fopen(argv[3],"w");if(!f)return 5;std::fprintf(f,"base %llx rounds %u\n",(unsigned long long)base,rounds);for(auto [id,count]:totals)std::fprintf(f,"thread %lu %u\n",id,count);for(auto [key,count]:hits)std::fprintf(f,"%lu %llx %u %llx remote\n",std::get<0>(key),(unsigned long long)std::get<1>(key),count,(unsigned long long)std::get<2>(key));std::fclose(f);
for(auto& t:threads){ULONG64 cycles=0;QueryThreadCycleTime(t.h,&cycles);std::printf("thread %lu cycles %llu\n",t.id,(unsigned long long)(cycles-t.start));CloseHandle(t.h);}CloseHandle(process);return 0;}
