#pragma once
// Z2z v0.4.2 —— 无钩子鼠标点击高亮：GetCursorPos + GetAsyncKeyState 边沿检测维护涟漪队列。
#include <Windows.h>
#include <vector>
#include <chrono>

namespace z2z {

struct ClickRipple {
    POINT pos;      // 屏幕坐标
    int button;     // 0=左键 1=右键 2=中键
    std::chrono::steady_clock::time_point start;
};

class MouseHighlight {
public:
    void update();
    const std::vector<ClickRipple>& ripples() const { return ripples_; }
    bool enabled = false;

private:
    void add(int btn);
    std::vector<ClickRipple> ripples_;
    bool prev_l_ = false, prev_r_ = false, prev_m_ = false;
};

extern MouseHighlight g_mouse_highlight;   // 定义于 main.cpp

} // namespace z2z
