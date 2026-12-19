#pragma once
#include <deque>
#include <string>

namespace z2z {

// 轻量级撤销/重做历史栈（快照为 SceneCollection 的 JSON 字符串）
class History {
public:
    // 压入新快照（清空重做栈，最多保留 30 步）
    void record(const std::string& snapshot) {
        undo_stack_.push_back(snapshot);
        if (undo_stack_.size() > kMax) undo_stack_.pop_front();
        redo_stack_.clear();
    }

    // 撤销：返回上一状态；失败返回 false
    bool undo(const std::string& current, std::string& out) {
        if (undo_stack_.empty()) return false;
        redo_stack_.push_back(current);
        out = undo_stack_.back();
        undo_stack_.pop_back();
        return true;
    }

    // 重做：返回下一状态；失败返回 false
    bool redo(const std::string& current, std::string& out) {
        if (redo_stack_.empty()) return false;
        undo_stack_.push_back(current);
        out = redo_stack_.back();
        redo_stack_.pop_back();
        return true;
    }

    void clear() { undo_stack_.clear(); redo_stack_.clear(); }

private:
    static const size_t kMax = 30;
    std::deque<std::string> undo_stack_;
    std::deque<std::string> redo_stack_;
};

} // namespace z2z
