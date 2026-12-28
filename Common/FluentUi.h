#pragma once
// Presentation only. No engine, file system, registry or worker dependencies.
#include <afxwin.h>
#include <afxdialogex.h>
#include <afxcmn.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>
#include <initializer_list>
#include <objidl.h>
namespace Gdiplus { using std::min; using std::max; }
#include <gdiplus.h>
#pragma comment(lib, "gdiplus.lib")
#include "DashboardAppearance.h"

namespace fsyn::fluent {
namespace gp = Gdiplus;
constexpr COLORREF canvas = RGB(241,245,250), paper = RGB(255,255,255),
    ink = RGB(22,40,65), muted = RGB(77,99,125), accent = RGB(0,120,212),
    edge = RGB(213,224,236), stripe = RGB(246,249,253);

inline gp::Color Color(COLORREF c, BYTE alpha = 255) {
    return gp::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
}
inline COLORREF Mix(COLORREF a, COLORREF b, int t) {
    auto mix = [t](int x,int y){ return x + (y-x)*t/100; };
    return RGB(mix(GetRValue(a),GetRValue(b)),mix(GetGValue(a),GetGValue(b)),mix(GetBValue(a),GetBValue(b)));
}
inline bool Motion() {
    BOOL on = TRUE;
    return !fsyn::IsHighContrastEnabled() &&
        (!SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION,0,&on,0) || on);
}
inline void Round(gp::GraphicsPath& path, float x,float y,float w,float h,float r) {
    const float d = (std::min)({w,h,r*2});
    if (d<=0) return;
    path.AddArc(x,y,d,d,180.f,90.f);
    path.AddArc(x+w-d,y,d,d,270.f,90.f);
    path.AddArc(x+w-d,y+h-d,d,d,0.f,90.f);
    path.AddArc(x,y+h-d,d,d,90.f,90.f);
    path.CloseFigure();
}

// Paint just the dirty area to an off-screen bitmap. Keep dialog coordinates
// for the painter. The visible DC receives a single blit, including on erase.
template<class Draw>
inline void Buffered(HDC target, CRect bounds, Draw draw) {
    CRect clip;
    if (::GetClipBox(target,&clip)!=ERROR) bounds.IntersectRect(bounds,clip);
    if (bounds.IsRectEmpty()) return;
    HDC mem = ::CreateCompatibleDC(target);
    HBITMAP bmp = mem ? ::CreateCompatibleBitmap(target,bounds.Width(),bounds.Height()) : nullptr;
    if (!bmp) { if (mem) ::DeleteDC(mem); draw(target); return; }
    HGDIOBJ old = ::SelectObject(mem,bmp);
    ::SetViewportOrgEx(mem,-bounds.left,-bounds.top,nullptr);
    draw(mem);
    ::BitBlt(target,bounds.left,bounds.top,bounds.Width(),bounds.Height(),mem,bounds.left,bounds.top,SRCCOPY);
    ::SelectObject(mem,old);
    ::DeleteObject(bmp);
    ::DeleteDC(mem);
}

// Native button semantics (commands, focus and accessibility) stay in Windows.
// Only the face and the short hover transition are owner drawn.
class ActionButton final : public CButton {
    int fade_ = 0;
    bool hot_ = false, primary_ = false, default_ = false;
    COLORREF background_ = paper;
    static constexpr UINT_PTR fadeTimer = 0xF501;
    void Hover(bool on) {
        if (hot_==on) return;
        hot_=on;
        if (!Motion() || !SetTimer(fadeTimer,16,nullptr)) {
            fade_=on?100:0; Invalidate(FALSE);
        }
    }
    LRESULT WindowProc(UINT msg, WPARAM wp, LPARAM lp) override {
        // BS_OWNERDRAW occupies the pushbutton type bits. Keep the dialog
        // manager's default-button and keyboard navigation contract.
        if (msg==WM_GETDLGCODE) return DLGC_BUTTON|(default_?DLGC_DEFPUSHBUTTON:DLGC_UNDEFPUSHBUTTON);
        if (msg==BM_SETSTYLE) {
            default_=(wp&BS_TYPEMASK)==BS_DEFPUSHBUTTON;
            if (lp) Invalidate(FALSE);
            return 0;
        }
        if (msg==WM_MOUSEMOVE && !hot_) {
            TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,m_hWnd,0};
            if (::TrackMouseEvent(&track)) Hover(true);
        } else if (msg==WM_MOUSELEAVE || msg==WM_CANCELMODE || (msg==WM_ENABLE && !wp)) {
            Hover(false);
        } else if (msg==WM_TIMER && wp==fadeTimer) {
            fade_=std::clamp(fade_+(hot_?16:-16),0,100);
            if (fade_==0 || fade_==100) KillTimer(fadeTimer);
            Invalidate(FALSE);
            return 0;
        } else if (msg==WM_ERASEBKGND) return TRUE;
        return CButton::WindowProc(msg,wp,lp);
    }
public:
    bool Bind(HWND window, bool primary) {
        if (!SubclassWindow(window)) return false;
        primary_=primary;
        default_=(GetStyle()&BS_TYPEMASK)==BS_DEFPUSHBUTTON;
        ModifyStyle(BS_TYPEMASK,BS_OWNERDRAW);
        return true;
    }
    void Background(COLORREF color) { background_=color; }
    void DrawItem(LPDRAWITEMSTRUCT item) override {
        const bool disabled = (item->itemState & ODS_DISABLED)!=0;
        const bool down = (item->itemState & ODS_SELECTED)!=0;
        const bool contrast = fsyn::IsHighContrastEnabled();
        CRect r(item->rcItem);
        Buffered(item->hDC,r,[&](HDC dc) {
            auto fill = primary_ ? Mix(accent,RGB(0,91,168),fade_) : Mix(paper,RGB(229,242,255),fade_);
            if (down) fill = primary_?RGB(0,74,142):RGB(206,230,252);
            if (disabled) fill=RGB(237,242,247);
            auto text = disabled?RGB(115,130,149):(primary_?paper:ink);
            auto line = primary_&&!disabled?fill:Mix(RGB(193,208,225),accent,fade_);
            if (contrast) {
                fill=GetSysColor(down?COLOR_HIGHLIGHT:COLOR_BTNFACE);
                text=GetSysColor(disabled?COLOR_GRAYTEXT:(down?COLOR_HIGHLIGHTTEXT:COLOR_BTNTEXT));
                line=text;
            }
            {
                gp::Graphics g(dc);
                g.Clear(Color(contrast?fill:background_));
                g.SetSmoothingMode(gp::SmoothingModeAntiAlias);
                gp::GraphicsPath path;
                Round(path,.5f,.5f,float(r.Width()-1),float(r.Height()-1),5.f);
                gp::SolidBrush brush(Color(fill));
                gp::Pen pen(Color(line));
                g.FillPath(&brush,&path);
                g.DrawPath(&pen,&path);
            }
            CString label;
            GetWindowText(label);
            HGDIOBJ font = ::SelectObject(dc,(HFONT)::SendMessage(m_hWnd,WM_GETFONT,0,0));
            ::SetTextColor(dc,text);
            ::SetBkMode(dc,TRANSPARENT);
            CRect labelRect(r);
            if (down) labelRect.OffsetRect(0,1);
            ::DrawTextW(dc,label,-1,&labelRect,DT_CENTER|DT_VCENTER|DT_SINGLELINE|
                ((item->itemState&ODS_NOACCEL)?DT_HIDEPREFIX:0));
            ::SelectObject(dc,font);
            if ((item->itemState & (ODS_FOCUS|ODS_NOFOCUSRECT))==ODS_FOCUS) {
                CRect focus(r); focus.DeflateRect(3,3); ::DrawFocusRect(dc,&focus);
            }
        });
    }
};

constexpr COLORREF gridLine = RGB(194,208,224);

// Use the native header metrics plus the ListView's actual scroll offset and
// per-row bounds so lines never lag or smear during horizontal/vertical scrolling.
inline void DrawReportGrid(HWND list,HDC dc) {
    HWND header=ListView_GetHeader(list);
    CRect area,head;
    if (!dc || !header || !::GetClientRect(list,&area) || !::GetWindowRect(header,&head)) return;
    ::MapWindowPoints(nullptr,list,reinterpret_cast<POINT*>(&head),2);
    const int top=head.bottom;
    if (top>=area.bottom) return;
    const int saved=::SaveDC(dc);
    if (!saved) return;
    ::SelectObject(dc,::GetStockObject(DC_PEN));
    ::SetDCPenColor(dc,gridLine);
    const int scrollX=::GetScrollPos(list,SB_HORZ);
    const int count=Header_GetItemCount(header);
    for (int i=0;i<count;++i) {
        RECT cell{};
        if (!Header_GetItemRect(header,i,&cell) || cell.right<=cell.left) continue;
        const int x=cell.right-scrollX-1;
        if (x<0 || x>=area.right) continue;
        ::MoveToEx(dc,x,top,nullptr);
        ::LineTo(dc,x,area.bottom);
    }
    const int itemCount=ListView_GetItemCount(list);
    int lastBottom=top;
    int height=0;
    if (itemCount>0) {
        const int first=(std::max)(0,ListView_GetTopIndex(list));
        for (int i=first;i<itemCount;++i) {
            RECT row{};
            if (!ListView_GetItemRect(list,i,&row,LVIR_BOUNDS)) break;
            if (row.top>=area.bottom) break;
            if (row.bottom>row.top) height=row.bottom-row.top;
            lastBottom=row.bottom;
            const int y=row.bottom-1;
            if (y>=top && y<area.bottom) {
                ::MoveToEx(dc,0,y,nullptr);
                ::LineTo(dc,area.right,y);
            }
        }
    }
    if (height<=0) height=HIWORD(ListView_GetItemSpacing(list,TRUE));
    if (height>0) {
        for (int y=lastBottom+height-1;y<area.bottom;y+=height) {
            if (y<top) continue;
            ::MoveToEx(dc,0,y,nullptr);
            ::LineTo(dc,area.right,y);
        }
    }
    ::RestoreDC(dc,saved);
}

// A dialog owns this decorator. Existing control IDs, DDX and handlers are
// retained. Progress controls still own their native range and value.
class Surface {
    HWND window_ = nullptr, spinner_ = nullptr;
    ULONG_PTR token_ = 0;
    bool automatic_ = false, busy_ = false, animate_ = false, contrast_ = false;
    CBrush white_{paper}, base_{canvas}, input_{RGB(238,245,253)};
    CFont title_, heading_;
    std::vector<UINT> subtle_, lists_;
    std::vector<CRect> cards_;
    std::vector<std::unique_ptr<ActionButton>> actions_;
    std::vector<HWND> meters_, tables_;
    HWND tree_ = nullptr;
    static constexpr UINT_PTR pulseTimer = 0xF502;
    bool OnPaper(HWND child) const {
        CRect r;
        ::GetWindowRect(child,&r);
        CPoint center=r.CenterPoint();
        ::ScreenToClient(window_,&center);
        for (auto& card: cards_) if (card.PtInRect(center)) return true;
        return false;
    }
    void Paint(HDC dc) {
        CRect r;
        ::GetClientRect(window_,&r);
        Buffered(dc,r,[&](HDC mem){
            ::FillRect(mem,r,base_);
            gp::Graphics g(mem);
            g.SetSmoothingMode(gp::SmoothingModeAntiAlias);
            gp::SolidBrush face(Color(paper));
            gp::Pen outline(Color(edge));
            for (auto& card:cards_) {
                gp::GraphicsPath path;
                Round(path,card.left+.5f,card.top+.5f,float(card.Width()-1),float(card.Height()-1),10.f);
                g.FillPath(&face,&path);
                g.DrawPath(&outline,&path);
            }
            // Frame each list outside its bounds so the columns and scrollbars stay unchanged.
            gp::Pen border(Color(RGB(151,171,195)));
            g.SetSmoothingMode(gp::SmoothingModeNone);
            for (HWND list:tables_) {
                CRect box;
                if (!(::GetWindowLongPtrW(list,GWL_STYLE)&WS_VISIBLE) || !::GetWindowRect(list,&box)) continue;
                ::MapWindowPoints(nullptr,window_,reinterpret_cast<POINT*>(&box),2);
                g.DrawRectangle(&border,int(box.left)-1,int(box.top)-1,box.Width()+1,box.Height()+1);
            }
        });
    }
    // Draw the current fraction without changing the value used by DDX.
    // Clip both the gradient and its moving highlight to the filled area.
    void PaintMeter(HWND child,HDC target) {
        CRect r;
        ::GetClientRect(child,&r);
        Buffered(target,r,[&](HDC dc) {
            const float w=float(r.Width()), h=float(r.Height());
            gp::Graphics g(dc);
            g.Clear(Color(OnPaper(child)?paper:canvas));
            g.SetSmoothingMode(gp::SmoothingModeAntiAlias);
            const auto tick = animate_ && busy_ ? ::GetTickCount64() : 0;
            if (child==spinner_) {
                const float size=(std::min)(w,h)-6.f;
                if (size<3.f) return;
                const float a=(w-size)/2,b=(h-size)/2;
                gp::Pen ring(Color(RGB(193,222,248)),3.f), pen(Color(accent),3.f);
                pen.SetLineCap(gp::LineCapRound,gp::LineCapRound,gp::DashCapRound);
                g.DrawEllipse(&ring,a,b,size,size);
                if (!busy_) {
                    gp::SolidBrush idle(Color(accent));
                    g.FillEllipse(&idle,w/2-3.f,h/2-3.f,6.f,6.f);
                    return;
                }
                const float angle = float(tick%1200)*.30f - 85.f;
                g.DrawArc(&pen,a,b,size,size,angle,120.f);
                g.DrawArc(&pen,a,b,size,size,angle+180,120.f);
                gp::SolidBrush dot(Color(accent));
                g.FillEllipse(&dot,w/2-2.f,h/2-2.f,4.f,4.f);
                return;
            }
            PBRANGE range{};
            ::SendMessage(child,PBM_GETRANGE,0,(LPARAM)&range);
            const double pos = double(::SendMessage(child,PBM_GETPOS,0,0));
            const float ratio=range.iHigh>range.iLow ?
                float(std::clamp((pos-range.iLow)/(double(range.iHigh)-range.iLow),0.,1.)) : 0.f;
            gp::GraphicsPath rail;
            Round(rail,0,0,w,h,h/2);
            gp::SolidBrush track(Color(RGB(224,233,244)));
            g.FillPath(&track,&rail);
            if (ratio<=0 || w<2) return;
            const float filled=w*ratio;
            gp::GraphicsPath bar;
            Round(bar,0,0,filled,h,h/2);
            gp::LinearGradientBrush gradient(gp::PointF(0,0),gp::PointF(w,0),
                Color(RGB(0,104,201)),Color(RGB(0,174,197)));
            g.FillPath(&gradient,&bar);
            if (!tick) return;
            g.SetClip(&bar);
            const float len=(std::min)(150.f,w*.35f);
            const float left=float(tick%1900)/1900.f*(w+len)-len;
            if (left>filled) return;
            gp::LinearGradientBrush light(gp::PointF(left,0),gp::PointF(left+len,0),Color(paper,0),Color(paper,100));
            float levels[]{0.f,1.f,0.f}, stops[]{0.f,.5f,1.f};
            light.SetBlend(levels,stops,3);
            g.FillRectangle(&light,left,0.f,len,h);
        });
    }
    static LRESULT CALLBACK MeterProc(HWND h,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR ref) {
        auto& s=*reinterpret_cast<Surface*>(ref);
        if (msg==WM_NCDESTROY) {
            ::KillTimer(h,pulseTimer);
            ::RemoveWindowSubclass(h,MeterProc,id);
        } else if (msg==WM_TIMER && wp==pulseTimer) {
            if (::IsWindowVisible(h) && !::IsIconic(s.window_)) ::InvalidateRect(h,nullptr,FALSE);
            return 0;
        } else if (!s.contrast_) {
            if (msg==WM_ERASEBKGND) return TRUE;
            if (msg==WM_PAINT || msg==WM_PRINTCLIENT) {
                PAINTSTRUCT ps{};
                HDC dc = msg==WM_PAINT?::BeginPaint(h,&ps):HDC(wp);
                if (dc) s.PaintMeter(h,dc);
                if (msg==WM_PAINT) ::EndPaint(h,&ps);
                return 0;
            }
        }
        auto result=::DefSubclassProc(h,msg,wp,lp);
        if (msg==PBM_SETPOS || msg==PBM_DELTAPOS || msg==PBM_SETRANGE32) ::InvalidateRect(h,nullptr,FALSE);
        return result;
    }
    void Meter(HWND h) {
        if (h && ::SetWindowSubclass(h,MeterProc,1,DWORD_PTR(this))) meters_.push_back(h);
    }
    void UpdateMotion() {
        contrast_=fsyn::IsHighContrastEnabled();
        animate_=Motion();
        for (auto meter:meters_) {
            if (!::IsWindow(meter)) continue;
            if (busy_ && animate_ && ::IsWindowVisible(window_) && !::IsIconic(window_)) ::SetTimer(meter,pulseTimer,33,nullptr);
            else ::KillTimer(meter,pulseTimer);
            ::InvalidateRect(meter,nullptr,FALSE);
        }
    }
    // Force a full client repaint on scroll so ScrollWindowEx never carries
    // stale custom-drawn grid lines across cells.
    static LRESULT CALLBACK ScrollRepaintProc(HWND h,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR isList) {
        if (msg==WM_NCDESTROY) {
            ::RemoveWindowSubclass(h,ScrollRepaintProc,id);
            return ::DefSubclassProc(h,msg,wp,lp);
        }
        const auto result=::DefSubclassProc(h,msg,wp,lp);
        if (msg==WM_HSCROLL || msg==WM_VSCROLL || msg==WM_MOUSEWHEEL ||
            msg==WM_MOUSEHWHEEL || (isList && msg==LVM_SCROLL)) {
            ::InvalidateRect(h,nullptr,FALSE);
        } else if (msg==WM_NOTIFY) {
            const auto* hdr=reinterpret_cast<NMHDR*>(lp);
            if (hdr && (hdr->code==HDN_ITEMCHANGEDW || hdr->code==HDN_ITEMCHANGEDA ||
                hdr->code==HDN_ENDTRACKW || hdr->code==HDN_ENDTRACKA ||
                hdr->code==HDN_TRACKW || hdr->code==HDN_TRACKA)) {
                ::InvalidateRect(h,nullptr,FALSE);
            }
        }
        return result;
    }
    // TreeView and the log have no report columns. Follow their native row
    // boundaries without changing item heights, selection, or hit testing.
    static void DrawRows(HWND h,HDC dc,bool tree) {
        CRect area;
        if (!dc || !::GetClientRect(h,&area) || area.IsRectEmpty()) return;
        const int saved=::SaveDC(dc);
        if (!saved) return;
        ::SelectObject(dc,::GetStockObject(DC_PEN));
        ::SetDCPenColor(dc,gridLine);
        ::SetROP2(dc,R2_COPYPEN);
        const auto line=[dc](int x,int y,int endX,int endY) {
            ::MoveToEx(dc,x,y,nullptr);
            ::LineTo(dc,endX,endY);
        };
        if (tree) {
            const int indent=int(TreeView_GetIndent(h));
            for (HTREEITEM node=TreeView_GetFirstVisible(h);node;node=TreeView_GetNextVisible(h,node)) {
                RECT text{};
                if (!TreeView_GetItemRect(h,node,&text,TRUE) || text.top>=area.bottom) break;
                line(0,text.bottom-1,area.right,text.bottom-1);
                // End each vertical separator before the folder label. Paths
                // can scroll horizontally or have different nesting levels.
                if (indent>0) {
                    for (int x=text.left-1;x>3;x-=indent)
                        if (x<area.right) line(x,text.top,x,text.bottom-1);
                }
            }
        } else {
            const int height=int(::SendMessage(h,LB_GETITEMHEIGHT,0,0));
            if (height>0)
                for (int y=height-1;y<area.bottom;y+=height) line(0,y,area.right,y);
        }
        ::RestoreDC(dc,saved);
    }
    static LRESULT CALLBACK LogProc(HWND h,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR) {
        if (msg==WM_NCDESTROY) {
            ::RemoveWindowSubclass(h,LogProc,id);
            return ::DefSubclassProc(h,msg,wp,lp);
        }
        const auto result=::DefSubclassProc(h,msg,wp,lp);
        if (msg==WM_HSCROLL || msg==WM_VSCROLL || msg==WM_MOUSEWHEEL || msg==WM_MOUSEHWHEEL) {
            ::InvalidateRect(h,nullptr,FALSE);
            return result;
        }
        if ((msg==WM_PAINT || msg==WM_PRINTCLIENT) && !fsyn::IsHighContrastEnabled()) {
            HDC dc=wp?HDC(wp) : ::GetDC(h);
            DrawRows(h,dc,false);
            if (!wp && dc) ::ReleaseDC(h,dc);
        }
        return result;
    }
    static LRESULT CALLBACK DialogProc(HWND h,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR id,DWORD_PTR ref) {
        auto& s=*reinterpret_cast<Surface*>(ref);
        if (msg==WM_NCDESTROY) {
            const bool automatic = s.automatic_;
            ::RemoveWindowSubclass(h,DialogProc,id);
            s.window_=nullptr;
            if (automatic) delete &s;
            return ::DefSubclassProc(h,msg,wp,lp);
        }
        if (msg==WM_SETTINGCHANGE || msg==WM_SYSCOLORCHANGE ||
            msg==WM_SHOWWINDOW || msg==WM_SIZE ||
            (msg==WM_WINDOWPOSCHANGED && (reinterpret_cast<WINDOWPOS*>(lp)->flags&(SWP_SHOWWINDOW|SWP_HIDEWINDOW)))) {
            s.UpdateMotion();
            if ((msg==WM_SHOWWINDOW && !wp) || (msg==WM_SIZE && wp==SIZE_MINIMIZED))
                for (auto meter:s.meters_) ::KillTimer(meter,pulseTimer);
        }
        if (!s.contrast_) switch (msg) {
        case WM_ERASEBKGND:
        case WM_PRINTCLIENT:
            if (wp) s.Paint(HDC(wp));
            return TRUE;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc=::BeginPaint(h,&ps);
            if (dc) s.Paint(dc);
            ::EndPaint(h,&ps);
            return 0;
        }
        case WM_CTLCOLOREDIT:
            ::SetTextColor(HDC(wp),ink);
            ::SetBkColor(HDC(wp),RGB(238,245,253));
            return LRESULT(s.input_.GetSafeHandle());
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            auto child=HWND(lp);
            wchar_t type[32]{};
            ::GetClassNameW(child,type,32);
            if (_wcsicmp(type,L"Static") && _wcsicmp(type,L"Button")) break;
            const bool card=s.OnPaper(child);
            auto key=UINT(::GetDlgCtrlID(child));
            const bool secondary=std::find(s.subtle_.begin(),s.subtle_.end(),key)!=s.subtle_.end();
            ::SetTextColor(HDC(wp),secondary?muted:ink);
            ::SetBkColor(HDC(wp),card?paper:canvas);
            ::SetBkMode(HDC(wp),TRANSPARENT);
            return LRESULT((card?s.white_:s.base_).GetSafeHandle());
        }
        case WM_CTLCOLORLISTBOX:
            ::SetTextColor(HDC(wp),ink);
            ::SetBkColor(HDC(wp),paper);
            return LRESULT(s.white_.GetSafeHandle());
        case WM_NOTIFY: {
            auto draw=reinterpret_cast<NMCUSTOMDRAW*>(lp);
            if (draw && s.tree_ && draw->hdr.hwndFrom==s.tree_ && draw->hdr.code==NM_CUSTOMDRAW) {
                if (draw->dwDrawStage==CDDS_PREPAINT) return CDRF_NOTIFYPOSTPAINT;
                if (draw->dwDrawStage==CDDS_POSTPAINT) DrawRows(s.tree_,draw->hdc,true);
                return CDRF_DODEFAULT;
            }
            auto nm=reinterpret_cast<NMLVCUSTOMDRAW*>(lp);
            if (!nm || nm->nmcd.hdr.code!=NM_CUSTOMDRAW ||
                std::find(s.lists_.begin(),s.lists_.end(),UINT(nm->nmcd.hdr.idFrom))==s.lists_.end()) break;
            if (nm->nmcd.dwDrawStage==CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW|CDRF_NOTIFYPOSTPAINT;
            if (nm->nmcd.dwDrawStage==CDDS_POSTPAINT) {
                DrawReportGrid(nm->nmcd.hdr.hwndFrom,nm->nmcd.hdc);
                return CDRF_DODEFAULT;
            }
            if (nm->nmcd.dwDrawStage==CDDS_ITEMPREPAINT) {
                nm->clrTextBk=(nm->nmcd.dwItemSpec&1)?stripe:paper;
                nm->clrText=ink;
                return CDRF_NEWFONT;
            }
            break;
        }
        }
        return ::DefSubclassProc(h,msg,wp,lp);
    }
    void Font(UINT id,CFont& font) {
        if (window_ && font.GetSafeHandle())
            ::SendDlgItemMessage(window_,id,WM_SETFONT,WPARAM(font.GetSafeHandle()),TRUE);
    }
public:
    Surface()=default;
    Surface(const Surface&)=delete;
    Surface& operator=(const Surface&)=delete;
    ~Surface() {
        if (window_ && ::IsWindow(window_)) {
            ::RemoveWindowSubclass(window_,DialogProc,1);
            for (auto h:meters_) if (::IsWindow(h)) {
                ::KillTimer(h,pulseTimer);
                ::RemoveWindowSubclass(h,MeterProc,1);
            }
        }
        if (token_) gp::GdiplusShutdown(token_);
    }
    void Attach(CDialogEx& dialog,UINT primaryId=0) {
        if (window_ || token_) return;
        gp::GdiplusStartupInput input;
        if (gp::GdiplusStartup(&token_,&input,nullptr)!=gp::Ok) return;
        if (!::SetWindowSubclass(dialog.m_hWnd,DialogProc,1,DWORD_PTR(this))) return;
        window_=dialog.m_hWnd;
        UpdateMotion();
        dialog.ModifyStyle(0,WS_CLIPCHILDREN);
        LOGFONTW lf{};
        if (dialog.GetFont() && dialog.GetFont()->GetLogFont(&lf)) {
            lf.lfWeight=FW_SEMIBOLD;
            heading_.CreateFontIndirect(&lf);
            lf.lfHeight=MulDiv(lf.lfHeight,15,10);
            title_.CreateFontIndirect(&lf);
        }
        for (HWND h=::GetWindow(window_,GW_CHILD);h;h=::GetWindow(h,GW_HWNDNEXT)) {
            wchar_t type[64]{};
            ::GetClassNameW(h,type,64);
            if (!_wcsicmp(type,PROGRESS_CLASSW)) Meter(h);
            if (!_wcsicmp(type,WC_LISTVIEWW) || !_wcsicmp(type,WC_TREEVIEWW) || !_wcsicmp(type,L"ListBox"))
                tables_.push_back(h);
            if (!_wcsicmp(type,WC_LISTVIEWW) || !_wcsicmp(type,WC_TREEVIEWW))
                ::SetWindowSubclass(h,ScrollRepaintProc,2,!_wcsicmp(type,WC_LISTVIEWW)?1:0);
            if (!_wcsicmp(type,WC_TREEVIEWW)) tree_=h;
            if (!_wcsicmp(type,L"ListBox")) ::SetWindowSubclass(h,LogProc,1,0);
            if (_wcsicmp(type,L"Button") || CWnd::FromHandlePermanent(h)) continue;
            const auto kind=::GetWindowLongPtr(h,GWL_STYLE)&BS_TYPEMASK;
            if (kind!=BS_PUSHBUTTON && kind!=BS_DEFPUSHBUTTON) continue;
            auto button=std::make_unique<ActionButton>();
            if (button->Bind(h,UINT(::GetDlgCtrlID(h))==primaryId)) actions_.push_back(std::move(button));
        }
    }
    void Cards(std::initializer_list<CRect> rects) {
        if (!window_) return;
        cards_=rects;
        for (auto& button:actions_) if (button->GetSafeHwnd())
            button->Background(OnPaper(button->m_hWnd)?paper:canvas);
        ::InvalidateRect(window_,nullptr,FALSE);
    }
    void Title(UINT id) { Font(id,title_); }
    void Heading(UINT id) { Font(id,heading_); }
    void Subtle(UINT id) { subtle_.push_back(id); }
    void List(UINT id) {
        lists_.push_back(id);
        if (window_) ::SendDlgItemMessage(window_,id,LVM_SETEXTENDEDLISTVIEWSTYLE,LVS_EX_DOUBLEBUFFER,LVS_EX_DOUBLEBUFFER);
    }
    void Spinner(UINT id) {
        if (window_ && !spinner_) { spinner_=::GetDlgItem(window_,id); Meter(spinner_); UpdateMotion(); }
    }
    void Busy(bool active) {
        if (busy_!=active) { busy_=active; UpdateMotion(); }
    }
    friend Surface& Install(CDialogEx&,UINT);
};

// Convenience for simple modal dialogs. A member is preferable for dashboards.
inline Surface& Install(CDialogEx& dialog,UINT primaryId=0) {
    auto s=new Surface;
    s->automatic_=true;
    s->Attach(dialog,primaryId);
    if (s->window_) return *s;
    delete s;
    static Surface disabled;
    return disabled;
}
} // namespace fsyn::fluent