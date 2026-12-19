cmake_minimum_required(VERSION 3.16)
project(vox_notch LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra -Wno-unused-parameter)

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)

# gtk4-layer-shell and libcurl ship at runtime but their -devel headers are not
# installed on this machine. Only the small public C APIs declared in
# src/overlay.cpp and src/http.cpp are used, so the runtime libraries are linked directly.
find_library(GTK4_LAYER_SHELL_LIB
  NAMES gtk4-layer-shell libgtk4-layer-shell.so.0 libgtk4-layer-shell.so
  PATHS /usr/lib64 /usr/lib /usr/local/lib /usr/local/lib64)
find_library(CURL_RUNTIME_LIB
  NAMES curl libcurl.so.4 libcurl.so
  PATHS /usr/lib64 /usr/lib /usr/local/lib /usr/local/lib64 /usr/lib/x86_64-linux-gnu /usr/lib/aarch64-linux-gnu)

add_executable(vox-notch
  src/main.cpp
  src/http.cpp
  src/kilo.cpp
  src/local_llm.cpp
  src/audio.cpp
  src/input.cpp
  src/screen.cpp
  src/agent.cpp
  src/overlay.cpp)

target_include_directories(vox-notch PRIVATE src third_party)
target_link_libraries(vox-notch PRIVATE PkgConfig::GTK4 PkgConfig::GIO Threads::Threads)
if(NOT GTK4_LAYER_SHELL_LIB)
  message(FATAL_ERROR "libgtk4-layer-shell runtime library not found (needed for the notch overlay)")
endif()
if(NOT CURL_RUNTIME_LIB)
  message(FATAL_ERROR "libcurl runtime library not found (needed for gateway requests)")
endif()
target_link_libraries(vox-notch PRIVATE ${GTK4_LAYER_SHELL_LIB} ${CURL_RUNTIME_LIB})

add_executable(vox-selftest tests/selftest.cpp src/audio.cpp src/input.cpp src/screen.cpp)
target_include_directories(vox-selftest PRIVATE src third_party)
target_link_libraries(vox-selftest PRIVATE PkgConfig::GIO Threads::Threads)

add_executable(vox-test-window tests/test_window.cpp)
target_link_libraries(vox-test-window PRIVATE PkgConfig::GTK4)

add_executable(vox-eval-window tests/eval_window.cpp)
target_link_libraries(vox-eval-window PRIVATE PkgConfig::GTK4)
