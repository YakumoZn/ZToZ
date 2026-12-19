#pragma once
// Z2z 渲染层骨架 —— 统一图层与场景模型（阶段 A–E 重构版）
//
// AE 式交互：单一 Layer，is_3d 开关（3D 立方体）；同时保存 2D 与 3D 变换。
//   - is_3d=false 且 anchor_to_world=false：纯 2D（屏幕空间，正交投影）
//   - is_3d=false 且 anchor_to_world=true ：2D 锚定到 z=0 世界平面（仅 Z 旋转，参与透视）
//   - is_3d=true                          ：世界空间 TRS（参与透视）
//
// 矩阵约定（DirectXMath 行向量）：v' = v · M，最右矩阵先作用。故「先缩放→旋转→平移」写作 S·R·T。
#include <Windows.h>
#include <d3d11.h>
#include <DirectXMath.h>
#include <vector>
#include <memory>
#include <unordered_map>
#include <string>
#include <cmath>

namespace z2z {

using namespace DirectX;

using LayerId  = uint32_t;
using SourceId = uint32_t;

// 音频采集类型：桌面回环（Loopback）或麦克风
enum class AudioCaptureKind { DesktopLoopback, Microphone };

// 源：媒体生产者（多态）。CompositionThread 每帧 begin_read 取纹理、帧末 end_read 释放。
struct Z2ZSource {
    SourceId id = 0;
    std::string name;
    int width = 0, height = 0;          // 纹理宽高（用于新图层按宽高比初始化）
    std::string file_path;               // 本地图片路径（内置源为空）
    virtual ~Z2ZSource() = default;
    virtual HRESULT begin_read(ID3D11ShaderResourceView*& srv) = 0;
    virtual void end_read() = 0;
};

// 静态源（程序化纹理 / 导入图片）
struct StaticSource final : Z2ZSource {
    ID3D11ShaderResourceView* texture = nullptr;
    HRESULT begin_read(ID3D11ShaderResourceView*& srv) override {
        if (!texture) return E_FAIL;
        srv = texture;
        return S_OK;
    }
    void end_read() override {}
};

// 源注册表：SourceId -> shared_ptr<Z2ZSource>
class SourceRegistry {
public:
    SourceId add(std::shared_ptr<Z2ZSource> s) {
        s->id = next_id_++;
        map_[s->id] = s;
        return s->id;
    }
    std::shared_ptr<Z2ZSource> get(SourceId id) const {
        auto it = map_.find(id);
        return it != map_.end() ? it->second : nullptr;
    }
private:
    std::unordered_map<SourceId, std::shared_ptr<Z2ZSource>> map_;
    SourceId next_id_ = 1;
};

// z=0 平面的屏幕↔世界映射。
struct ScreenToWorldZ0 {
    float units_per_pixel_x = 0;
    float units_per_pixel_y = 0;
    float screen_w = 0;
    float screen_h = 0;
    XMFLOAT2 pixel_to_world(float px, float py) const {
        return XMFLOAT2{ (px - screen_w * 0.5f) * units_per_pixel_x,
                         (screen_h * 0.5f - py) * units_per_pixel_y };
    }
};

// 规范摄像机（默认位姿 (0,0,-5)、FOV 60°、正对 z=0）的像素→世界换算。
// 用于把 2D 图层一次性锚定/初始化到世界空间（世界固定，随摄像机透视移动）。
inline ScreenToWorldZ0 reference_z0(float screen_w, float screen_h) {
    const float dist = 5.0f, fov_deg = 60.0f;
    float visible_h = 2.0f * dist * std::tan(XMConvertToRadians(fov_deg) * 0.5f);
    float visible_w = visible_h * (screen_w / screen_h);
    ScreenToWorldZ0 m;
    m.units_per_pixel_x = visible_w / screen_w;
    m.units_per_pixel_y = visible_h / screen_h;
    m.screen_w = screen_w;
    m.screen_h = screen_h;
    return m;
}

class Scene;  // 前置声明（供 Layer 的带父级矩阵方法使用）

// 统一图层：同时保存 2D 与 3D 变换。
struct Layer {
    LayerId id = 0;
    std::string name;
    bool visible = true;
    bool is_3d = false;             // AE 式 3D 开关
    bool anchor_to_world = false;   // 2D 锚定到 z=0（参与 3D 投影）
    bool init_3d = false;           // 是否已从 2D 初始化过 3D 变换
    bool is_null = false;           // 空对象：不绑定源、不绘制，仅提供变换矩阵
    LayerId parent_id = 0;          // 父级图层 id（0 = 无父级）

    // 音频图层字段
    bool is_audio = false;          // 音频图层（不参与画面绘制）
    AudioCaptureKind audio_kind = AudioCaptureKind::DesktopLoopback;
    std::string audio_device_id;    // 空 = 系统默认设备
    float audio_volume = 1.0f;      // 0%–200%
    bool audio_muted = false;
    float audio_ref_dist = 2.0f;    // 3D 空间音频参考距离
    float audio_max_dist = 15.0f;   // 3D 空间音频最大距离

    // 2D 变换（屏幕像素语义，左上原点）
    float x = 0, y = 0, w = 100, h = 100, rot_deg = 0;

    // 3D 变换（世界空间）
    XMFLOAT3 position{0, 0, 0};
    XMFLOAT3 rotation_deg{0, 0, 0};
    XMFLOAT3 scale{1, 1, 1};
    XMFLOAT3 anchor_point{0, 0, 0};

    std::shared_ptr<Z2ZSource> source;

    bool participates_in_3d() const { return is_3d || anchor_to_world; }

    // 屏幕空间矩阵（2D 路径，ortho）
    XMMATRIX screen_matrix() const {
        float cx = x + w * 0.5f, cy = y + h * 0.5f;
        return XMMatrixScaling(w, h, 1.0f)
             * XMMatrixRotationZ(XMConvertToRadians(rot_deg))
             * XMMatrixTranslation(cx, cy, 0.0f);
    }

    // 世界空间矩阵（is_3d，AE 语义）：World = T(-anchor) · S · R · T(position)
    XMMATRIX world_matrix() const {
        return XMMatrixTranslation(-anchor_point.x, -anchor_point.y, -anchor_point.z)
             * XMMatrixScaling(scale.x, scale.y, scale.z)
             * XMMatrixRotationRollPitchYaw(
                   XMConvertToRadians(rotation_deg.x),
                   XMConvertToRadians(rotation_deg.y),
                   XMConvertToRadians(rotation_deg.z))
             * XMMatrixTranslation(position.x, position.y, position.z);
    }

    // 锚定 2D 的世界空间矩阵（z=0，仅 Z 旋转）
    XMMATRIX world_matrix_z0(const ScreenToWorldZ0& m) const {
        XMFLOAT2 c = m.pixel_to_world(x + w * 0.5f, y + h * 0.5f);
        float ww = w * m.units_per_pixel_x;
        float wh = h * m.units_per_pixel_y;
        return XMMatrixScaling(ww, wh, 1.0f)
             * XMMatrixRotationZ(XMConvertToRadians(rot_deg))
             * XMMatrixTranslation(c.x, c.y, 0.0f);
    }

    // 世界空间几何中心（is_3d）：本地原点经世界矩阵变换
    XMVECTOR geometry_center() const {
        return XMVector3TransformCoord(XMVectorSet(0, 0, 0, 1), world_matrix());
    }
    // 世界空间几何中心（锚定 2D）
    XMVECTOR geometry_center_z0(const ScreenToWorldZ0& m) const {
        XMFLOAT2 c = m.pixel_to_world(x + w * 0.5f, y + h * 0.5f);
        return XMVectorSet(c.x, c.y, 0.0f, 1.0f);
    }

    // ---- 父级传递帧：只含旋转+平移，不含自身几何缩放 ----
    // 2D 屏幕空间传递帧（剔除 w/h）
    XMMATRIX screen_parent_frame() const {
        float cx = x + w * 0.5f, cy = y + h * 0.5f;
        return XMMatrixRotationZ(XMConvertToRadians(rot_deg))
             * XMMatrixTranslation(cx, cy, 0.0f);
    }
    // 世界空间传递帧：3D 用完整 world_matrix（含缩放，AE 3D 会继承缩放）；锚定 2D 仅旋转+平移（剔除 ww/wh）
    XMMATRIX world_parent_frame(const ScreenToWorldZ0& z0) const {
        if (is_3d) return world_matrix();
        XMFLOAT2 c = z0.pixel_to_world(x + w * 0.5f, y + h * 0.5f);
        return XMMatrixRotationZ(XMConvertToRadians(rot_deg))
             * XMMatrixTranslation(c.x, c.y, 0.0f);
    }

    // ---- 带父级链的最终矩阵（定义在 Scene 之后）----
    XMMATRIX screen_parent_chain(const Scene* scene) const;   // 父级帧链（不含自身）
    XMMATRIX world_parent_chain(const Scene* scene, const ScreenToWorldZ0& z0) const;
    XMMATRIX screen_matrix_with_parent(const Scene* scene) const;   // Scaling(w,h) * frame * parent_chain
    XMMATRIX world_matrix_with_parent(const Scene* scene, const ScreenToWorldZ0& z0) const;  // local_world * parent_chain
    // 世界空间几何中心（含父级链）
    XMVECTOR geometry_center_with_parent(const Scene* scene, const ScreenToWorldZ0& z0) const;

    // 首次开启 is_3d 时，用当前 2D 矩形换算到 z=0 世界空间初始化 3D 变换
    void init_3d_from_2d(const ScreenToWorldZ0& m) {
        XMFLOAT2 c = m.pixel_to_world(x + w * 0.5f, y + h * 0.5f);
        position = XMFLOAT3{c.x, c.y, 0.0f};
        scale = XMFLOAT3{w * m.units_per_pixel_x, h * m.units_per_pixel_y, 1.0f};
        rotation_deg = XMFLOAT3{0.0f, 0.0f, rot_deg};   // 携带 2D 的 Z 旋转
        anchor_point = XMFLOAT3{0.0f, 0.0f, 0.0f};
        init_3d = true;
    }
};

struct SceneCamera {
    XMFLOAT3 position{0, 0, -5};
    XMFLOAT3 target{0, 0, 0};
    XMFLOAT3 up{0, 1, 0};
    float fov_deg = 60;
    float near_plane = 0.1f;
    float far_plane = 100;

    XMMATRIX view() const {
        return XMMatrixLookAtLH(XMLoadFloat3(&position), XMLoadFloat3(&target), XMLoadFloat3(&up));
    }
    XMMATRIX proj(float aspect) const {
        return XMMatrixPerspectiveFovLH(XMConvertToRadians(fov_deg), aspect, near_plane, far_plane);
    }
    XMMATRIX view_proj(float aspect) const { return view() * proj(aspect); }
};

struct Segment {
    enum class Type { Single2D, Group3D };
    Type type;
    std::shared_ptr<Layer> single;
    std::vector<std::shared_ptr<Layer>> group;
};

class Scene {
public:
    std::string name = "Scene";
    SceneCamera camera;
    bool has_3d = false;

    LayerId add_layer(std::shared_ptr<Layer> l) {
        l->id = next_layer_id_++;
        layers_.push_back(l);
        index_[l->id] = l;
        mark_dirty();
        return l->id;
    }

    std::shared_ptr<Layer> layer(LayerId id) const {
        auto it = index_.find(id);
        return it != index_.end() ? it->second : nullptr;
    }

    // ancestor 是否是 node 的祖先（沿 node 的 parent 链向上能否到达 ancestor）
    bool is_ancestor(LayerId ancestor, LayerId node) const {
        LayerId cur = node;
        int guard = 0;
        while (cur != 0 && guard++ < 10000) {
            auto l = layer(cur);
            if (!l) break;
            cur = l->parent_id;
            if (cur == ancestor) return true;
        }
        return false;
    }

    // 设置 child.parent = parent 是否会成环（parent == child，或 parent 是 child 的子孙）
    bool would_create_cycle(LayerId child, LayerId parent) const {
        if (child == parent) return true;
        return is_ancestor(child, parent);
    }

    const std::vector<std::shared_ptr<Layer>>& layers() const { return layers_; }

    void clear() {
        layers_.clear();
        index_.clear();
        next_layer_id_ = 1;
        mark_dirty();
    }

    void remove_layer(LayerId id, const ScreenToWorldZ0& z0) {
        auto it = index_.find(id);
        if (it == index_.end()) return;
        // 先把直接子图层重绑定到 0（保持原地不动），避免悬空引用
        for (auto& l : layers_) {
            if (l->parent_id == id) reparent_layer(l->id, 0, z0);
        }
        std::shared_ptr<Layer> sp = it->second;
        index_.erase(it);
        for (auto vit = layers_.begin(); vit != layers_.end(); ++vit) {
            if (*vit == sp) { layers_.erase(vit); break; }
        }
        mark_dirty();
    }

    // AE 式「绑定/解绑保持原地不动」（定义在 Scene 之后，依赖带父级链矩阵）
    void reparent_layer(LayerId child_id, LayerId new_parent_id, const ScreenToWorldZ0& z0);

    // dir = -1 上移（向更顶），dir = +1 下移
    void move_layer(LayerId id, int dir) {
        for (size_t i = 0; i < layers_.size(); ++i) {
            if (layers_[i]->id == id) {
                int t = (int)i + dir;
                if (t >= 0 && t < (int)layers_.size()) {
                    std::swap(layers_[i], layers_[t]);
                    mark_dirty();
                }
                return;
            }
        }
    }

    void mark_dirty() { dirty_ = true; }

    const std::vector<Segment>& segments() {
        if (!dirty_) return segments_;
        segments_.clear();
        has_3d = false;
        size_t i = 0;
        while (i < layers_.size()) {
            if (layers_[i]->is_null || layers_[i]->is_audio) { ++i; continue; }   // 空对象/音频不参与绘制
            if (!layers_[i]->participates_in_3d()) {
                Segment s; s.type = Segment::Type::Single2D; s.single = layers_[i];
                segments_.push_back(std::move(s));
                ++i;
            } else {
                Segment s; s.type = Segment::Type::Group3D;
                while (i < layers_.size()) {
                    if (layers_[i]->is_null || layers_[i]->is_audio) { ++i; continue; }  // 不打断 3D 段
                    if (!layers_[i]->participates_in_3d()) break;
                    s.group.push_back(layers_[i]);
                    ++i;
                }
                has_3d = true;
                segments_.push_back(std::move(s));
            }
        }
        dirty_ = false;
        return segments_;
    }

private:
    std::vector<std::shared_ptr<Layer>> layers_;                 // 有序，index 0 = 最顶层
    std::unordered_map<LayerId, std::shared_ptr<Layer>> index_;
    LayerId next_layer_id_ = 1;
    bool dirty_ = true;
    std::vector<Segment> segments_;
};

// ---- 带父级链的最终矩阵（递归，行向量：local * parent_chain）----
inline XMMATRIX Layer::screen_parent_chain(const Scene* scene) const {
    if (parent_id == 0 || !scene) return XMMatrixIdentity();
    auto p = scene->layer(parent_id);
    if (!p) return XMMatrixIdentity();
    return p->screen_parent_frame() * p->screen_parent_chain(scene);
}

inline XMMATRIX Layer::world_parent_chain(const Scene* scene, const ScreenToWorldZ0& z0) const {
    if (parent_id == 0 || !scene) return XMMatrixIdentity();
    auto p = scene->layer(parent_id);
    if (!p) return XMMatrixIdentity();
    return p->world_parent_frame(z0) * p->world_parent_chain(scene, z0);
}

inline XMMATRIX Layer::screen_matrix_with_parent(const Scene* scene) const {
    return XMMatrixScaling(w, h, 1.0f) * screen_parent_frame() * screen_parent_chain(scene);
}

inline XMMATRIX Layer::world_matrix_with_parent(const Scene* scene, const ScreenToWorldZ0& z0) const {
    XMMATRIX local = is_3d ? world_matrix() : world_matrix_z0(z0);
    return local * world_parent_chain(scene, z0);
}

inline XMVECTOR Layer::geometry_center_with_parent(const Scene* scene, const ScreenToWorldZ0& z0) const {
    XMMATRIX w = world_matrix_with_parent(scene, z0);
    return XMVector3TransformCoord(XMVectorSet(0, 0, 0, 1), w);
}

// AE 式「绑定/解绑保持原地不动」：改变 parent_id 并补偿局部变换，使世界/屏幕变换不变。
// 欧拉角反解严格对应 XMMatrixRotationRollPitchYaw = Ry(Yaw)·Rx(Pitch)·Rz(Roll)：
//   pitch = asin(-m12)、yaw = atan2(m02, m22)、roll = atan2(m10, m11)。
inline void Scene::reparent_layer(LayerId child_id, LayerId new_parent_id, const ScreenToWorldZ0& z0) {
    auto child = layer(child_id);
    if (!child) return;
    if (new_parent_id != 0 && would_create_cycle(child_id, new_parent_id)) return;

    if (!child->is_3d) {
        // 2D：保持屏幕空间帧（旋转+平移）不变
        XMMATRIX M_old = child->screen_parent_frame() * child->screen_parent_chain(this);
        child->parent_id = new_parent_id;
        XMMATRIX new_chain = child->screen_parent_chain(this);
        XMMATRIX M_local_new = M_old * XMMatrixInverse(nullptr, new_chain);
        float cx = M_local_new.r[3].m128_f32[0];
        float cy = M_local_new.r[3].m128_f32[1];
        // Z 旋转角：XMMatrixRotationZ 中 m00=cos, m01=sin → atan2(m01, m00)
        float rot = std::atan2f(M_local_new.r[0].m128_f32[1], M_local_new.r[0].m128_f32[0]);
        child->x = cx - child->w * 0.5f;
        child->y = cy - child->h * 0.5f;
        child->rot_deg = XMConvertToDegrees(rot);
    } else {
        // 3D：保持世界矩阵不变
        XMMATRIX M_world_old = child->world_matrix_with_parent(this, z0);
        child->parent_id = new_parent_id;
        XMMATRIX new_parent_world = child->world_parent_chain(this, z0);
        XMMATRIX M_trs_new = XMMatrixTranslation(child->anchor_point.x, child->anchor_point.y, child->anchor_point.z)
                           * M_world_old * XMMatrixInverse(nullptr, new_parent_world);

        XMVECTOR scale, pos, quat;
        XMMatrixDecompose(&scale, &quat, &pos, M_trs_new);
        child->scale = XMFLOAT3{scale.m128_f32[0], scale.m128_f32[1], scale.m128_f32[2]};
        child->position = XMFLOAT3{pos.m128_f32[0], pos.m128_f32[1], pos.m128_f32[2]};

        XMMATRIX rotM = XMMatrixRotationQuaternion(quat);
        // XMMatrixRotationRollPitchYaw = Rz(Roll)·Rx(Pitch)·Ry(Yaw)：m21 = sin(pitch)
        float v = -rotM.r[2].m128_f32[1];   // -m21
        if (v < -1.0f) v = -1.0f;
        if (v > 1.0f) v = 1.0f;
        float pitch = std::asinf(v);
        float yaw, roll;
        if (std::fabsf(std::cosf(pitch)) > 1e-5f) {
            yaw  = std::atan2f(rotM.r[2].m128_f32[0], rotM.r[2].m128_f32[2]); // m20, m22
            roll = std::atan2f(rotM.r[0].m128_f32[1], rotM.r[1].m128_f32[1]); // m01, m11
        } else {
            roll = 0.0f;
            yaw  = std::atan2f(-rotM.r[0].m128_f32[2], rotM.r[0].m128_f32[0]); // 万向锁：-m02, m00
        }
        child->rotation_deg = XMFLOAT3{XMConvertToDegrees(pitch), XMConvertToDegrees(yaw), XMConvertToDegrees(roll)};
    }
    mark_dirty();
}

// 多场景集合：多个独立 Scene + 当前激活下标
class SceneCollection {
public:
    std::vector<Scene> scenes;
    int active_index = 0;

    Scene* active() {
        return (active_index >= 0 && active_index < (int)scenes.size()) ? &scenes[active_index] : nullptr;
    }
    const Scene* active() const {
        return (active_index >= 0 && active_index < (int)scenes.size()) ? &scenes[active_index] : nullptr;
    }

    // 新建场景，返回其下标并设为激活
    int add_scene(const std::string& name) {
        Scene s;
        s.name = name;
        scenes.push_back(std::move(s));
        active_index = (int)scenes.size() - 1;
        return active_index;
    }

    // 删除场景（至少保留 1 个）
    void remove_scene(int index) {
        if ((int)scenes.size() <= 1) return;
        if (index < 0 || index >= (int)scenes.size()) return;
        scenes.erase(scenes.begin() + index);
        if (active_index >= (int)scenes.size()) active_index = (int)scenes.size() - 1;
        else if (active_index > index) active_index--;
    }

    void clear_to_single() {
        scenes.clear();
        Scene s;
        s.name = "Scene";
        scenes.push_back(std::move(s));
        active_index = 0;
    }
};

} // namespace z2z
