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
        MoveLayer, AddLayer, RemoveLayer, SetCamera,
        SwitchScene, NewScene, RenameScene, DeleteScene, NewProject, DuplicateLayer,
        AddNull, SetParent, AddAudio, SetAudio,
        SetComp, DuplicateScene, FitToCanvas,
        AddSolid, SetSolidColor, AddComp, SetCompTarget,
        AddText, SetText, AddMedia, SetMedia, AddBrowser, SetBrowser,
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
};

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
