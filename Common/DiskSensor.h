#pragma once
#include "DiskBudget.h"
#include <windows.h>
#include <winioctl.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <filesystem>
#include <string>
#pragma comment(lib,"pdh.lib")
namespace fsyn::disk {
// The selected storage directory can be a mounted volume. Resolve the actual
// volume, and use a physical counter only if there is exactly one disk extent.
class Sensor {
    HANDLE device_=INVALID_HANDLE_VALUE;
    int number_=-1;
    DISK_PERFORMANCE prev_{};
    PDH_HQUERY query_=nullptr;
    PDH_HCOUNTER c_[6]{};
    uint64_t total_=0,idle_=0;
    static uint64_t FileTicks(FILETIME f){return (uint64_t(f.dwHighDateTime)<<32)|f.dwLowDateTime;}
    static double Value(PDH_HCOUNTER h){
        PDH_FMT_COUNTERVALUE v{};
        if(!h||PdhGetFormattedCounterValue(h,PDH_FMT_DOUBLE|PDH_FMT_NOCAP100,nullptr,&v)||
            (v.CStatus!=PDH_CSTATUS_VALID_DATA&&v.CStatus!=PDH_CSTATUS_NEW_DATA))return -1;
        return v.doubleValue;
    }
    bool Physical(Sample& s){
        DWORD got=0;DISK_PERFORMANCE now{};
        if(device_==INVALID_HANDLE_VALUE||!DeviceIoControl(device_,IOCTL_DISK_PERFORMANCE,
           nullptr,0,&now,sizeof(now),&got,nullptr)||got<sizeof(now))return false;
        auto old=prev_;prev_=now;
        auto dt=now.QueryTime.QuadPart-old.QueryTime.QuadPart;
        auto idle=now.IdleTime.QuadPart-old.IdleTime.QuadPart;
        auto r=now.ReadTime.QuadPart-old.ReadTime.QuadPart,w=now.WriteTime.QuadPart-old.WriteTime.QuadPart;
        auto rb=now.BytesRead.QuadPart-old.BytesRead.QuadPart,wb=now.BytesWritten.QuadPart-old.BytesWritten.QuadPart;
        if(!old.QueryTime.QuadPart||dt<=0||idle<0||idle>dt*1.05||r<0||w<0||rb<0||wb<0||
           now.ReadCount<old.ReadCount||now.WriteCount<old.WriteCount)return false;
        auto nr=now.ReadCount-old.ReadCount,nw=now.WriteCount-old.WriteCount;
        s.busy=(std::max)(0.,100.-100.*idle/dt);
        s.read=double(rb)*1e7/dt/MiB;s.write=double(wb)*1e7/dt/MiB;
        s.readMs=nr?r/10000./nr:0;s.writeMs=nw?w/10000./nw:0;
        s.queue=(std::max)(double(now.QueueDepth),double(r+w)/dt);
        s.physical=number_;return true;
    }
public:
    Sensor()=default;
    Sensor(const Sensor&)=delete;
    ~Sensor(){
        if(device_!=INVALID_HANDLE_VALUE)CloseHandle(device_);
        if(query_)PdhCloseQuery(query_);
    }
    void Init(const std::wstring& root){
        wchar_t path[MAX_PATH]{},volume[MAX_PATH]{};
        if(root.empty()||!GetVolumePathNameW(root.c_str(),path,MAX_PATH)||GetDriveTypeW(path)!=DRIVE_FIXED)return;
        if(GetVolumeNameForVolumeMountPointW(path,volume,MAX_PATH)){
            size_t n=wcslen(volume);
            if(n&&volume[n-1]==L'\\')volume[n-1]=0;
            HANDLE v=CreateFileW(volume,0,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);
            if(v!=INVALID_HANDLE_VALUE){
                DWORD got=0; VOLUME_DISK_EXTENTS ext{};
                if(DeviceIoControl(v,IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,nullptr,0,&ext,sizeof(ext),&got,nullptr)
                    &&got>=sizeof(ext)&&ext.NumberOfDiskExtents==1){
                    const DWORD number=ext.Extents[0].DiskNumber;
                    wchar_t name[64]{};swprintf_s(name,L"\\\\.\\PhysicalDrive%lu",number);
                    device_=CreateFileW(name,0,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);
                    number_=int(number);
                }
                CloseHandle(v);
            }
        }
        const wchar_t* drive=wcsncmp(path,L"\\\\?\\",4)==0?path+4:path;
        if(wcslen(drive)==3&&drive[1]==L':'&&!PdhOpenQueryW(nullptr,0,&query_)){
            const wchar_t* names[]={L"% Idle Time",L"Avg. Disk Queue Length",L"Disk Read Bytes/sec",
                L"Disk Write Bytes/sec",L"Avg. Disk sec/Read",L"Avg. Disk sec/Write"};
            for(int i=0;i<6;++i){
                wchar_t key[128]{};swprintf_s(key,L"\\LogicalDisk(%lc:)\\%ls",towupper(*drive),names[i]);
                if(PdhAddEnglishCounterW(query_,key,0,&c_[i]))c_[i]=nullptr;
            }
        }
        Read();
    }
    Sample Read(){
        Sample s; FILETIME idle{},k{},u{};
        if(GetSystemTimes(&idle,&k,&u)){
            auto a=FileTicks(k)+FileTicks(u),b=FileTicks(idle);
            if(total_&&a>total_&&b>=idle_&&b-idle_<=a-total_)s.cpu=100.-100.*(b-idle_)/(a-total_);
            total_=a;idle_=b;
        }
        MEMORYSTATUSEX mem{};mem.dwLength=sizeof(mem);
        if(GlobalMemoryStatusEx(&mem)&&mem.ullTotalPhys)s.freePct=100.*mem.ullAvailPhys/mem.ullTotalPhys;
        const bool sampled=query_&&!PdhCollectQueryData(query_);
        if(!Physical(s)&&sampled){
            double idlePct=Value(c_[0]);
            if(idlePct>=0&&idlePct<=101)s.busy=(std::max)(0.,100.-idlePct);
            s.queue=Value(c_[1]);
            auto read=Value(c_[2]),write=Value(c_[3]),r=Value(c_[4]),w=Value(c_[5]);
            if(read>=0)s.read=read/MiB;
            if(write>=0)s.write=write/MiB;
            if(r>=0)s.readMs=1000*r;
            if(w>=0)s.writeMs=1000*w;
        }
        return s;
    }
};
// Cooperate across process/service boundaries via measured physical load.
// Only workers watching a server store (or a child) yield read bandwidth.
// No IPC permissions or changes to the storage root are required.
class Relay {
    Sensor sensor_;
    std::wstring root_;
    uint64_t check_=0,bytes_=0;
    bool active_=false;
    unsigned delay_=0;
    void Poll(){
        const auto now=GetTickCount64();
        if(now<check_)return;
        check_=now+(active_?1000:10000);
        if(!active_){
            try{
                for(auto p=std::filesystem::path(root_);!p.empty();p=p.parent_path()){
                    auto marker=p/L".fsync_state"/L"layout_v8614"/L"ACTIVE_V8614";
                    DWORD a=GetFileAttributesW(marker.c_str());
                    if(a!=INVALID_FILE_ATTRIBUTES&&!(a&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))){
                        active_=true;sensor_.Init(root_);check_=now+1000;return;
                    }
                    if(p==p.root_path())break;
                }
            }catch(...){}
            return;
        }
        auto s=sensor_.Read();
        delay_=s.busy>=90||s.Latency()>=35||s.queue>=8?40:
            s.busy>=75||s.Latency()>=15||s.queue>=4?10:0;
    }
public:
    explicit Relay(const std::wstring& root):root_(root){}
    static void ReadBudget(void* self,uint32_t n){
        auto& r=*static_cast<Relay*>(self);
        r.Poll();
        if(!r.active_)return;
        r.bytes_+=n;
        if(r.bytes_>=MiB){r.bytes_=0;if(r.delay_)Sleep(r.delay_);}
    }
    unsigned Delay()const{return delay_;}
    bool Active()const{return active_;}
};
}
