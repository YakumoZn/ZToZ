// Z2z v0.4.2 —— 无钩子鼠标点击高亮实现（严禁 WH_MOUSE_LL 全局钩子）。
#include "mouse_highlight.h"
#include <algorithm>

namespace z2z {

void MouseHighlight::update() {
    if (!enabled) { ripples_.clear(); prev_l_ = prev_r_ = prev_m_ = false; return; }
    const bool l = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    const bool r = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
    const bool m = (GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0;
    if (l && !prev_l_) add(0);
    if (r && !prev_r_) add(1);
    if (m && !prev_m_) add(2);
    prev_l_ = l; prev_r_ = r; prev_m_ = m;

    const auto now = std::chrono::steady_clock::now();
    ripples_.erase(std::remove_if(ripples_.begin(), ripples_.end(),
        [&](const ClickRipple& c) {
            return std::chrono::duration<double>(now - c.start).count() > 0.35;
        }), ripples_.end());
}

void MouseHighlight::add(int btn) {
    POINT p{}; GetCursorPos(&p);
    ripples_.push_back({ p, btn, std::chrono::steady_clock::now() });
}

} // namespace z2z
