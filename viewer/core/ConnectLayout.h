#pragma once
#include <vector>

namespace viewer {

// The parts of the connect window. 1 is IDOK, and 2 would be IDCANCEL.
enum ConnectPart {
    kConnect = 1,
    kAddress = 101, kSecret, kStatus, kAddressLabel, kSecretLabel, kNotice,
    kRecentLabel, kRecent, kRemove, kWake,
    kUpdateYes, kUpdateNo, // shown only while there is something to say about a new version
};

struct PartBox { int id, x, y, w, h; };

struct ConnectLayout {
    int width = 0, height = 0;
    std::vector<PartBox> boxes; // a part that is not here is hidden
};

// In pixels. With no recent hosts, the window is only as tall as the parts for a new one need. A long status takes
// more room, given at 96 dpi, and so do the buttons about a new version, of which there are none, one or two.
inline ConnectLayout connectLayout(bool recent, int dpi, int more = 0, int buttons = 0) {
    std::vector<PartBox> boxes;
    const int top = recent ? 150 : 0;
    if (recent) boxes = {{kRecentLabel, 16, 16, 348, 18}, {kRecent, 16, 36, 348, 80}, {kRemove, 234, 122, 130, 26}, {kWake, 194, 286, 170, 30}};
    const int said = more, row = buttons ? 36 : 0;
    for (const PartBox& b : {PartBox{kAddressLabel, 16, 16, 348, 18}, {kAddress, 16, 36, 348, 26}, {kSecretLabel, 16, 74, 348, 18}, {kSecret, 16, 94, 348, 26},
                         {kConnect, 16, 136, recent ? 170 : 348, 30}, {kStatus, 16, 178, 348, 54 + said}, {kNotice, 16, 236 + said + row, 348, 34}})
        boxes.push_back({b.id, b.x, b.y + top, b.w, b.h});
    const int y = 236 + said + top;
    if (buttons == 1) boxes.push_back({kUpdateYes, 16, y, 348, 30});
    if (buttons == 2) boxes.insert(boxes.end(), {{kUpdateYes, 16, y, 170, 30}, {kUpdateNo, 194, y, 170, 30}});
    auto px = [&](int v) { return (v * dpi + 48) / 96; };
    for (PartBox& b : boxes) b = {b.id, px(b.x), px(b.y), px(b.w), px(b.h)};
    return {px(380), px(280 + top + said + row), std::move(boxes)};
}

} // namespace viewer
