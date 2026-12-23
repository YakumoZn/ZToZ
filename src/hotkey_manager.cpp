// Z2z v0.4.2 —— 可扩展热键注册表实现。数据驱动 + 双重冲突检测 + 未知 ID 保留。
#include "hotkey_manager.h"
#include <cstdio>

namespace z2z {

namespace {
const int kIdBase = 0x1000;
}

void HotkeyManager::shutdown() {
    if (!hwnd_ || !registered_) return;
    for (size_t i = 0; i < entries_.size(); ++i) UnregisterHotKey(hwnd_, (int)(kIdBase + i));
    registered_ = false;
}

void HotkeyManager::register_hotkey(const char* id, const char* category_key, const char* label_key,
                                    UINT default_mods, UINT default_vk, int action) {
    HotkeyEntry e;
    e.id = id; e.category_key = category_key; e.label_key = label_key;
    e.default_mods = default_mods; e.default_vk = default_vk;
    e.mods = default_mods; e.vk = default_vk;
    e.action = action;
    entries_.push_back(std::move(e));
}

HotkeyEntry* HotkeyManager::find(const std::string& id) {
    for (auto& e : entries_) if (e.id == id) return &e;
    return nullptr;
}

void HotkeyManager::set_binding(const std::string& id, UINT mods, UINT vk) {
    if (auto* e = find(id)) { e->mods = mods; e->vk = vk; }
}

void HotkeyManager::reset_entry(const std::string& id) {
    if (auto* e = find(id)) { e->mods = e->default_mods; e->vk = e->default_vk; }
}

void HotkeyManager::clear_entry(const std::string& id) {
    if (auto* e = find(id)) { e->mods = 0; e->vk = 0; }
}

void HotkeyManager::reset_all() {
    for (auto& e : entries_) { e.mods = e.default_mods; e.vk = e.default_vk; }
}

void HotkeyManager::detect_conflicts() {
    for (auto& e : entries_) { e.conflict_in_app = false; e.conflict_with.clear(); }
    for (size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].vk == 0) continue;
        for (size_t j = i + 1; j < entries_.size(); ++j) {
            if (entries_[j].vk == 0) continue;
            if (entries_[i].mods == entries_[j].mods && entries_[i].vk == entries_[j].vk) {
                entries_[i].conflict_in_app = true;
                entries_[j].conflict_in_app = true;
                entries_[i].conflict_with = entries_[j].label_key;
                entries_[j].conflict_with = entries_[i].label_key;
            }
        }
    }
}

bool HotkeyManager::apply(const AppSettings& s) {
    shutdown();
    if (!hwnd_) return false;
    for (auto& e : entries_) {
        auto it = s.hotkey_bindings.find(e.id);
        if (it != s.hotkey_bindings.end()) { e.mods = it->second.mods; e.vk = it->second.vk; }
        else { e.mods = e.default_mods; e.vk = e.default_vk; }
    }
    detect_conflicts();
    for (auto& e : entries_) e.conflict_system = false;
    if (!s.hotkeys_enabled) { registered_ = true; return true; }

    bool all_ok = true;
    for (size_t i = 0; i < entries_.size(); ++i) {
        auto& e = entries_[i];
        if (e.vk == 0) continue;
        if (!RegisterHotKey(hwnd_, (int)(kIdBase + i), e.mods | MOD_NOREPEAT, e.vk)) {
            e.conflict_system = true;
            all_ok = false;
        }
    }
    registered_ = true;
    if (!all_ok) std::printf("[hotkey] system register conflict (in use by other app)\n");
    return all_ok;
}

void HotkeyManager::store_bindings(AppSettings& s) {
    for (auto& e : entries_) s.hotkey_bindings[e.id] = { e.mods, e.vk };
}

} // namespace z2z
