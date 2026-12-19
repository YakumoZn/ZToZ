#pragma once
#include <string>

namespace z2z {

// 加载语言文件 <exe_dir>/lang/<language>.json；失败返回 false
bool i18n_load(const std::string& language);

// 查表翻译；找不到 key 时回退返回 key 本身（保证不崩溃）
const char* tr(const char* key);

} // namespace z2z
