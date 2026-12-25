#pragma once

#include "resource.h"
#include "FluentUi.h"

namespace fsyn::client_ui {

// FileClient.rc uses dialog units. Scale the card edges with the same font and
// DPI as the controls, retaining the outside margins when the log is resized.
inline CRect Frame(CDialogEx& dialog) {
    CRect margin(0, 0, 10, 8), frame;
    ::MapDialogRect(dialog.GetSafeHwnd(), &margin);
    dialog.GetClientRect(frame);
    frame.DeflateRect(margin.right, margin.bottom);
    return frame;
}

inline void TwoCards(CDialogEx& dialog, fluent::Surface& surface, int split) {
    CRect edge(0, 0, 0, split);
    ::MapDialogRect(dialog.GetSafeHwnd(), &edge);
    CRect upper = Frame(dialog), lower = upper;
    upper.bottom = edge.bottom;
    lower.top += upper.bottom;
    if (!upper.IsRectEmpty() && !lower.IsRectEmpty()) surface.Cards({upper, lower});
}

inline void Form(CDialogEx& dialog) {
    auto& surface = fluent::Install(dialog, IDOK);
    surface.Title(IDC_STATIC_TITLE);
    surface.Cards({Frame(dialog)});
}

} // namespace fsyn::client_ui
