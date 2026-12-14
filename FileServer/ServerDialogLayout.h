#pragma once
// Portable, bounded dashboard layout for the MFC server dialog.
// Inputs are pixel dimensions of the client area, and the number of pixels
// corresponding to 100 horizontal and vertical dialog units respectively.
// All rectangles remain inside the visible client area at supported sizes.
#include <algorithm>

namespace fsyn::server_dialog_layout {
struct Rect { int x=0, y=0, w=0, h=0; };
struct Layout {
    Rect clientsHeader, treeHeader, hostSyncCounts, exportAll, exportButton, clients, tree, headline, progress, detail,
         logHeader, log, status;
    bool fits = false;
};
inline Layout Compute(int width, int height, int pxPer100X, int pxPer100Y) {
    const auto x = [pxPer100X](int du) { return (du * pxPer100X + 50) / 100; };
    const auto y = [pxPer100Y](int du) { return (du * pxPer100Y + 50) / 100; };
    Layout out{};
    if (width <= 0 || height <= 0 || pxPer100X <= 0 || pxPer100Y <= 0) return out;
    const int margin = x(12);
    const int gap = x(10);
    const int bodyWidth = width - 2 * margin - gap;
    if (bodyWidth <= 0) return out;
    const int leftWidth = bodyWidth / 2;
    const int rightWidth = bodyWidth - leftWidth;
    const int rightX = margin + leftWidth + gap;
    out.clientsHeader = {margin, y(125), leftWidth, y(13)};
    out.treeHeader = {rightX, y(125), rightWidth, y(13)};

    out.exportButton = {width - margin - x(72), y(139), x(72), y(153)-y(139)};
    out.exportAll = {out.exportButton.x - x(4) - x(58), y(139), x(58), y(153)-y(139)};
    out.hostSyncCounts = {margin, y(140), out.exportAll.x - x(4) - margin, y(12)};
    const int top = y(153);
    const int statusTop = height - y(16);
    const int logBottom = statusTop - y(4);
    // Between the data panels and the log are the progress gauges and labels.
    const int labels = 2*y(11) + y(8) + y(13);
    const int available = logBottom - top - labels;
    const bool compact = available < y(6) + y(5) + 3*y(2) + y(18) + y(10);
    const int progressGap = y(compact ? 3 : 6);
    const int logGap = y(compact ? 2 : 5);
    const int labelGap = y(compact ? 1 : 2);
    const int panelAndLog = available - progressGap - logGap - 3*labelGap;
    const int minPanel = y(compact ? 12 : 18);
    const int minLog = y(compact ? 8 : 10);
    if (panelAndLog < minPanel + minLog || bodyWidth < x(410)) return out;
    int panelHeight = panelAndLog * 63 / 100;
    panelHeight = (std::max)(minPanel, (std::min)(panelHeight, panelAndLog - minLog));
    out.clients = {margin, top, leftWidth, panelHeight};
    out.tree = {rightX, top, rightWidth, panelHeight};
    int cursor = top + panelHeight + progressGap;
    out.headline = {margin, cursor, width - 2*margin, y(11)};
    cursor += y(11) + labelGap;
    out.progress = {margin, cursor, width - 2*margin, y(8)};
    cursor += y(8) + labelGap;
    out.detail = {margin, cursor, width - 2*margin, y(11)};
    cursor += y(11) + logGap;
    out.logHeader = {margin, cursor, width - 2*margin, y(13)};
    cursor += y(13) + labelGap;
    out.log = {margin, cursor, width - 2*margin, logBottom - cursor};
    out.status = {margin, statusTop, width - 2*margin, y(13)};
    out.fits = out.log.h >= minLog && out.status.y >= out.log.y + out.log.h;
    return out;
}
}
