#pragma once
#include <Windows.h>
#include <d3d11.h>
#include <vector>
#include <memory>
#include "scene.h"

namespace z2z {

// 保存整个 SceneCollection 到 JSON（version 2）
bool save_project(const wchar_t* path, SceneCollection& collection);

// 从 JSON 加载（version 2 多场景；version 1 单场景向后兼容）
bool load_project(const wchar_t* path, SceneCollection& collection, SourceRegistry& registry,
                  std::vector<std::shared_ptr<Z2ZSource>>& source_list,
                  std::vector<ID3D11ShaderResourceView*>& textures,
                  ID3D11Device* device);

// 序列化集合为 JSON 字符串（撤销/重做快照用）
std::string serialize_collection(SceneCollection& collection);

// 从 JSON 字符串反序列化（源按 file_path/name 匹配已有源，不重新导入）
bool deserialize_collection(const std::string& text, SceneCollection& collection,
                            const std::vector<std::shared_ptr<Z2ZSource>>& source_list,
                            ID3D11Device* device);

} // namespace z2z
