#pragma once
// Z2z v0.4.2 —— Minecraft 式可扩展热键注册表 + OBS 风格列表 UI 的后端。
#include <Windows.h>
#include <string>
#include <atomic>
#include <vector>
#include <map>
#include "settings.h"

namespace z2z {

enum class HotkeyAction { None = 0, ToggleRecord = 1, TogglePause = 2, Screenshot = 3, ToggleStream = 4, SaveReplay = 5 };

// 挂起动作：热键/托盘写入，主循环交换清零后分发
inline std::atomic<int> g_pending_action{0};
// 热键录入期间临时注销 + 配置变更需重注册（设置页设置、主循环消费）
inline std::atomic<bool> g_hotkeys_capture{false};
inline std::atomic<bool> g_hotkeys_dirty{false};

struct HotkeyEntry {
    std::string id;             // 稳定命名空间 id，如 "core.record.toggle"
    std::string category_key;   // 分组 tr key
    std::string label_key;      // 动作名 tr key
    UINT default_mods = 0, default_vk = 0;
    UINT mods = 0, vk = 0;
    bool is_global = true;
    int action = 0;             // HotkeyAction
    bool conflict_in_app = false;    // 应用内 (mods,vk) 重复
    std::string conflict_with;       // 冲突对手 label（UTF-8）
    bool conflict_system = false;    // RegisterHotKey 失败
};

struct HotkeyManager {
    void init(HWND hwnd) { hwnd_ = hwnd; }
    void shutdown();

    // 注册表
    void register_hotkey(const char* id, const char* category_key, const char* label_key,
                         UINT default_mods, UINT default_vk, int action);
    HotkeyEntry* find(const std::string& id);
    const std::vector<HotkeyEntry>& entries() const { return entries_; }
    void set_binding(const std::string& id, UINT mods, UINT vk);
    void reset_entry(const std::string& id);
    void clear_entry(const std::string& id);
    void reset_all();

    // 从 settings 载入绑定（含旧字段迁移），检测冲突，注册系统热键
    bool apply(const AppSettings& s);
    // 回写已注册条目的绑定到 settings（未注册/未知 ID 原样保留，为 v0.5 扩展留底）
    void store_bindings(AppSettings& s);

private:
    void detect_conflicts();
    HWND hwnd_ = nullptr;
    bool registered_ = false;
    std::vector<HotkeyEntry> entries_;
};

extern HotkeyManager g_hotkeys;   // 定义于 main.cpp，供设置页回写绑定

} // namespace z2z
