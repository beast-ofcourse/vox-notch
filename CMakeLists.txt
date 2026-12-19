cmake_minimum_required(VERSION 3.16)
option(VOX_NEEDLE "Build the Needle backend when its artifacts are present" ON)

set(CACTUS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/cactus")
set(CACTUS_LIB "${CACTUS_DIR}/linux-x86_64/libcactus.a")
set(CACTUS_LIBCXX_INCLUDE "${CACTUS_DIR}/libcxx/usr/include/c++/v1")
set(CACTUS_LIBCXX_LIBDIR "${CACTUS_DIR}/libcxx/usr/lib64")
set(VOX_NEEDLE_ARTIFACTS FALSE)
if(VOX_NEEDLE AND EXISTS "${CACTUS_LIB}" AND EXISTS "${CACTUS_LIBCXX_INCLUDE}/vector" AND EXISTS "${CACTUS_LIBCXX_LIBDIR}/libc++.so.1")
  set(VOX_NEEDLE_ARTIFACTS TRUE)
endif()

if(VOX_NEEDLE_ARTIFACTS AND NOT DEFINED CMAKE_CXX_COMPILER)
  find_program(VOX_CLANGXX clang++)
  if(VOX_CLANGXX)
    set(CMAKE_CXX_COMPILER "${VOX_CLANGXX}" CACHE FILEPATH "C++ compiler" FORCE)
  endif()
endif()

project(vox_notch LANGUAGES CXX)

add_compile_definitions(VOX_SESSION_DIR_DEFAULT="${CMAKE_SOURCE_DIR}/sessions")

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
  src/launcher.cpp
  src/session_log.cpp
  src/overlay.cpp)

target_include_directories(vox-notch PRIVATE src third_party)
target_link_libraries(vox-notch PRIVATE PkgConfig::GTK4 PkgConfig::GIO Threads::Threads)

function(configure_needle_target target)
  target_compile_definitions(${target} PRIVATE VOX_HAVE_NEEDLE=1)
  target_include_directories(${target} PRIVATE third_party/cactus)
  target_compile_options(${target} PRIVATE -nostdinc++ -isystem "${CACTUS_LIBCXX_INCLUDE}")
  target_link_options(${target} PRIVATE -stdlib=libc++)
  target_link_directories(${target} PRIVATE "${CACTUS_LIBCXX_LIBDIR}")
  target_link_libraries(${target} PRIVATE "${CACTUS_LIB}" c++ c++abi)
  set_target_properties(${target} PROPERTIES
    BUILD_RPATH "$ORIGIN"
    INSTALL_RPATH "$ORIGIN"
    BUILD_WITH_INSTALL_RPATH FALSE)
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${CACTUS_LIBCXX_LIBDIR}/libc++.so.1" "${CACTUS_LIBCXX_LIBDIR}/libc++abi.so.1"
      "$<TARGET_FILE_DIR:${target}>")
endfunction()

if(VOX_NEEDLE_ARTIFACTS)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "The Needle backend requires clang++ with libc++ (found ${CMAKE_CXX_COMPILER_ID}); remove the build directory and configure again")
  endif()
  target_sources(vox-notch PRIVATE src/needle.cpp src/needle_plan.cpp)
  configure_needle_target(vox-notch)

  add_executable(vox-needle-matrix
    tests/needle_matrix.cpp
    src/needle.cpp
    src/needle_plan.cpp
    src/input.cpp
    src/screen.cpp
    src/launcher.cpp
    src/session_log.cpp
    src/audio.cpp)
  target_include_directories(vox-needle-matrix PRIVATE src third_party)
  target_link_libraries(vox-needle-matrix PRIVATE PkgConfig::GIO Threads::Threads)
  configure_needle_target(vox-needle-matrix)
  message(STATUS "Needle backend enabled (Cactus + libc++)")
else()
  message(STATUS "Needle backend not enabled (run scripts/fetch-cactus.sh to fetch engine, weights and libc++)")
endif()
if(NOT GTK4_LAYER_SHELL_LIB)
  message(FATAL_ERROR "libgtk4-layer-shell runtime library not found (needed for the notch overlay)")
endif()
if(NOT CURL_RUNTIME_LIB)
  message(FATAL_ERROR "libcurl runtime library not found (needed for gateway requests)")
endif()
target_link_libraries(vox-notch PRIVATE ${GTK4_LAYER_SHELL_LIB} ${CURL_RUNTIME_LIB})

add_executable(vox-selftest tests/selftest.cpp src/audio.cpp src/input.cpp src/screen.cpp
  src/session_log.cpp)
target_include_directories(vox-selftest PRIVATE src third_party)
target_link_libraries(vox-selftest PRIVATE PkgConfig::GIO Threads::Threads)

add_executable(vox-needle-test tests/needle_plan.cpp src/needle_plan.cpp)
target_include_directories(vox-needle-test PRIVATE src third_party)

add_executable(vox-test-window tests/test_window.cpp)
target_link_libraries(vox-test-window PRIVATE PkgConfig::GTK4)

add_executable(vox-eval-window tests/eval_window.cpp)
target_link_libraries(vox-eval-window PRIVATE PkgConfig::GTK4)
