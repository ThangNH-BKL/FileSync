#pragma once
#include "Util.h"
#include <algorithm>
#include <deque>

namespace fsyn {

class DialogActivityLog : public CListBox {
public:
    void Append(const std::string& line) { AppendRange(&line, &line + 1); }
    void Append(const std::deque<std::string>& lines) { AppendRange(lines.begin(), lines.end()); }

private:
    template<class Iterator>
    void AppendRange(Iterator first, Iterator last) {
        if (first == last || !GetSafeHwnd()) return;

        CRect area;
        GetClientRect(&area);
        const int rowsVisible = (std::max)(1, area.Height() / (std::max)(1, GetItemHeight(0)));
        int top = (std::max)(0, GetTopIndex());
        const bool follow = GetCount() <= top + rowsVisible + 1;
        int extent = GetHorizontalExtent();

        SetRedraw(FALSE);
        CClientDC dc(this);
        CFont* font = GetFont();
        CFont* oldFont = font ? dc.SelectObject(font) : nullptr;
        for (; first != last; ++first) {
            if (GetCount() >= 5000) {
                for (int i = 0; i < 500; ++i) DeleteString(0);
                top = (std::max)(0, top - 500);
            }
            const auto text = Utf8ToWide(*first);
            if (AddString(text.c_str()) >= 0) {
                const auto size = dc.GetTextExtent(text.c_str(), static_cast<int>(text.size()));
                extent = (std::max)(extent, static_cast<int>(size.cx) + 8);
            }
        }
        if (oldFont) dc.SelectObject(oldFont);
        if (extent != GetHorizontalExtent()) SetHorizontalExtent(extent);
        if (GetCount() > 0) SetTopIndex(follow ? GetCount() - 1 : top);
        SetRedraw(TRUE);
        Invalidate(FALSE);
    }
};

} // namespace fsyn
