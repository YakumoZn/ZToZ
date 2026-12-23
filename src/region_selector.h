#pragma once
// Z2z v0.4.2 —— 区域框选：全虚拟桌面分层窗口拖拽选择，返回选区与所属显示器。
#include <Windows.h>

namespace z2z {

struct RegionResult {
    bool valid = false;
    int left = 0, top = 0, right = 0, bottom = 0;  // 虚拟桌面坐标
    int monitor_index = 0;   // 选区中心所属显示器下标
    int mon_left = 0, mon_top = 0, mon_w = 0, mon_h = 0;  // 该显示器信息
};

// 阻塞式框选（自带消息循环），Esc/右键取消；<16×16 视为无效
RegionResult select_region();

} // namespace z2z
