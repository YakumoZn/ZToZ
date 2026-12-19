cmake_minimum_required(VERSION 3.20)
project(z2z_browser LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CEF_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/cef")
set(USE_SANDBOX OFF CACHE BOOL "" FORCE)

add_subdirectory(${CEF_ROOT} cef)

add_executable(z2z_browser WIN32 main.cpp)
set_target_properties(z2z_browser PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../browser"
    OUTPUT_NAME "z2z_browser")

target_include_directories(z2z_browser PRIVATE
    ${CEF_ROOT}
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party)

if(MSVC)
    # 与 CEF 的 /MT（静态 CRT）保持一致，避免链接冲突
    target_compile_options(z2z_browser PRIVATE /utf-8 /EHsc /MT)
    set_property(TARGET z2z_browser PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

target_link_libraries(z2z_browser PRIVATE libcef_dll_wrapper)
