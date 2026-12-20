# Windowed macOS build of the translated game. stage.py copies this file and main.cpp into the
# staging directory, next to the manifest and generated code, and that directory is the source tree.

cmake_minimum_required(VERSION 3.25)
project(caspian LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(rexglue 0.13.1 REQUIRED CONFIG)
rexglue_project(caspian OUTPUT_DIR generated/default)

add_executable(caspian src/main.cpp src/input_script.cpp src/test_commands.cpp src/game_fixes.cpp)
rexglue_setup_target(caspian)
# input_script.cpp drives a virtual SDL gamepad; SDL3 comes with the SDK.
target_link_libraries(caspian PRIVATE "${rexglue_DIR}/../../libSDL3.dylib" objc "-framework Foundation")
