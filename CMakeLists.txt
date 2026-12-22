cmake_minimum_required(VERSION 3.20)
project(z2z_render LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)

add_executable(z2z_render
    src/main.cpp
    src/compositor.cpp
    src/effect.cpp
    src/texture.cpp
    src/capture.cpp
    src/command.cpp
    src/ui.cpp
    src/ui_preview.cpp
    src/ui_layers.cpp
    src/ui_properties.cpp
    src/ui_mixer.cpp
    src/ui_settings.cpp
    src/effects/effect_registry.cpp
    src/effects/effect_crop.cpp
    src/effects/effect_chroma_key.cpp
    src/effects/effect_audio_gain.cpp
    src/effects/effect_audio_gate.cpp
    src/effects/effect_audio_compressor.cpp
    src/effects/effect_color_correction.cpp
    src/effects/effect_rounded_rect.cpp
    src/image.cpp
    src/project.cpp
    src/output.cpp
    src/wgc_capture.cpp
    src/window_capture.cpp
    src/game_capture.cpp
    src/settings.cpp
    src/i18n.cpp
    src/audio.cpp
    src/updater.cpp
    src/text_source.cpp
    src/media_source.cpp
    src/browser_source.cpp
    src/browser_installer.cpp
    src/ffmpeg_installer.cpp
    src/z2z.rc
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/imgui_impl_win32.cpp
    ${IMGUI_DIR}/imgui_impl_dx11.cpp
)

target_include_directories(z2z_render PRIVATE src ${IMGUI_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/third_party)

if(MSVC)
    # 源码为 UTF-8（含中文注释）；_CRT_SECURE_NO_WARNINGS 抑制 ImGui 的 sprintf 类告警；/O2 发布优化
    target_compile_options(z2z_render PRIVATE /utf-8 /D_CRT_SECURE_NO_WARNINGS /O2)
endif()

target_link_libraries(z2z_render PRIVATE
    d3d11
    dxgi
    d3dcompiler
    dxguid
    user32
    windowscodecs
    ole32
    comdlg32
    shell32
    gdi32
    winhttp
    gdiplus
    mfplat
    mfreadwrite
    mfuuid
    winmm
)
