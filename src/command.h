#pragma once
// Z2z 命令队列：UI 只 push 命令，帧边界由合成线程 drain_into 应用到 SceneCollection。
#include <Windows.h>
#include <DirectXMath.h>
#include <vector>
#include <string>
#include "scene.h"
#include "history.h"

namespace z2z {

struct CompositionCommand {
    enum class Type {
        Set2D, Set3D, SetIs3D, SetAnchor, SetVisible, SetName, SetSource,
        MoveLayer, MoveLayerTo, AddLayer, RemoveLayer, SetCamera,
        SwitchScene, NewScene, RenameScene, DeleteScene, NewProject, DuplicateLayer,
        AddNull, SetParent, AddAudio, SetAudio,
        SetComp, DuplicateScene, FitToCanvas,
        AddSolid, SetSolidColor, AddComp, SetCompTarget,
        AddText, SetText, AddMedia, SetMedia, AddBrowser, SetBrowser, SetLocked,
        SetCameraParent, AddWindowCapture, SetWindowCapture, AddGameCapture, SetGameCapture,
        AddCamera, SetCameraSource,
        SetOpacity, AddLayerEffect, RemoveLayerEffect, MoveLayerEffect, SetLayerEffectEnabled, UpdateLayerEffect,
    };
    Type type = Type::Set2D;
    LayerId layer = 0;
    int index = 0;              // 场景下标（SwitchScene / RenameScene / DeleteScene / SetComp / DuplicateScene）

    // Set2D
    float x = 0, y = 0, w = 0, h = 0, rot = 0;
    // Set3D
    DirectX::XMFLOAT3 pos{0, 0, 0};
    DirectX::XMFLOAT3 rot3{0, 0, 0};
    DirectX::XMFLOAT3 scl{1, 1, 1};
    DirectX::XMFLOAT3 anchor3{0, 0, 0};
    // SetIs3D / SetAnchor / SetVisible
    bool flag = false;
    // SetName / RenameScene / NewScene
    std::string name;
    // Add* 命令：创建后可见
    bool visible = true;
    // SetSource / AddLayer
    SourceId source = 0;
    // SetParent
    LayerId parent = 0;
    // MoveLayer
    int dir = 0;
    // AddAudio
    AudioCaptureKind audio_kind = AudioCaptureKind::DesktopLoopback;
    // SetAudio
    std::string audio_device_id;
    float audio_volume = 1.0f;
    bool audio_muted = false;
    float audio_ref_dist = 2.0f;
    float audio_max_dist = 15.0f;
    // SetComp
    int comp_width = 0, comp_height = 0, comp_fps = 0;
    float comp_bg[4] = {0, 0, 0, 0};
    // AddSolid / SetSolidColor
    float solid_color[4] = {1, 1, 1, 1};
    // AddComp / SetCompTarget
    SceneId nested_scene = 0;
    // AddText / SetText
    TextProps text_props;
    // AddMedia / SetMedia
    MediaProps media_props;
    // AddBrowser / SetBrowser
    BrowserProps browser_props;
    // SetCamera
    DirectX::XMFLOAT3 cam_pos{0, 0, 0};
    DirectX::XMFLOAT3 cam_tgt{0, 0, 0};
    float fov = 60;
    // AddWindowCapture / SetWindowCapture
    WindowCaptureProps window_props;
    // AddGameCapture / SetGameCapture
    GameCaptureProps game_props;
    // AddCamera / SetCamera
    CameraProps camera_props;
    // SetOpacity
    float opacity = 1.0f;
    // 效果栈命令（Add/Remove/Move/SetEnabled/Update LayerEffect）
    int effect_type = 0;            // EffectType
    uint64_t effect_instance = 0;   // 效果实例 id
    int effect_dir = 0;             // MoveLayerEffect：-1 上移 / +1 下移
    bool effect_enabled = true;
    CropEffectParams crop_params;
    ChromaKeyEffectParams chroma_key_params;
    GainEffectParams gain_params;
    GateEffectParams gate_params;
    CompressorEffectParams compressor_params;
    ColorCorrectionEffectParams color_correction_params;
    RoundedRectEffectParams rounded_rect_params;
    LayerEffect effect_data;        // UpdateLayerEffect 完整快照（含未来所有效果参数，彻底告别漏接）
};

// 工程载入后同步效果实例 id 计数器，避免新增效果与已载入效果撞 id。
void note_effect_instance_id(uint64_t id);

class CompositionCommandQueue {
public:
    void push(const CompositionCommand& c) { pending_.push_back(c); }
    void clear() { pending_.clear(); }

    void drain_into(SceneCollection& collection, SourceRegistry& sources,
                    float screen_w, float screen_h, History* history,
                    bool ui_gesture_active, ID3D11Device* device);

private:
    std::vector<CompositionCommand> pending_;
    bool gesture_open_ = false;   // 当前是否处于一次连续手势中（由 UI 显式驱动）
};

} // namespace z2z
