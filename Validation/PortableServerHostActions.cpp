#include "../FileServer/ServerDialogLayout.h"
#include <cassert>
#include <iostream>
#include <vector>
struct Scenario{int w,h,pxX,pxY;};
int main(){
    // DPI and monitor sizes covered in the V8.6.6 dashboard regression suite.
    for(auto s:std::vector<Scenario>{{860,570,160,170},{1080,668,200,212},
                                    {1260,650,240,255},{1860,970,160,170},
                                    {1860,970,200,212},{3560,1920,240,255}}){
        const auto layout=fsyn::server_dialog_layout::Compute(s.w,s.h,s.pxX,s.pxY);
        assert(layout.fits);
        const int buttonW=(42*s.pxX+50)/100;
        const int gap=(4*s.pxX+50)/100;
        const int labelW=layout.clientsHeader.w-2*buttonW-2*gap;
        const int btnX=layout.clientsHeader.x+labelW+gap;
        const int btn2X=btnX+buttonW+gap;
        const int btnY=layout.clientsHeader.y-(s.pxY+50)/100;
        const int btnH=(14*s.pxY+50)/100;
        assert(labelW>=100);
        assert(btnX>layout.clientsHeader.x && btn2X+buttonW<=layout.clientsHeader.x+layout.clientsHeader.w);
        assert(btnY>=0 && btnY+btnH<=layout.clients.y);
        assert(layout.clients.y>=layout.clientsHeader.y+layout.clientsHeader.h);
    }
    std::cout<<"PASS V8.6.10 HostKey buttons 1366x768 100/125/150% and larger screens\n";
}
