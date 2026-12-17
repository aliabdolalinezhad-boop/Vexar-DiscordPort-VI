cmake_minimum_required(VERSION 3.21)
project(VexarDiscordPortVI VERSION 1.2.0 LANGUAGES CXX)

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Vexar DiscordPort VI requires 64-bit Windows.")
endif()

enable_language(RC)

add_library(VexarDiscordPortVIDiscord STATIC src/discord_presence.cpp)
target_compile_features(VexarDiscordPortVIDiscord PUBLIC cxx_std_20)

add_executable(VexarDiscordPortVIPresence src/presence.cpp)
target_link_libraries(VexarDiscordPortVIPresence PRIVATE VexarDiscordPortVIDiscord)

add_executable(VexarDiscordPortVI WIN32 src/larp_presence.cpp assets/app.rc)
target_include_directories(VexarDiscordPortVI PRIVATE assets)
target_compile_definitions(VexarDiscordPortVI PRIVATE VEXAR_VERSION="${PROJECT_VERSION}")
target_link_libraries(VexarDiscordPortVI PRIVATE VexarDiscordPortVIDiscord shell32 winhttp)

# MinGW-w64 toolchains need -municode to resolve wWinMain.
if(MINGW)
    target_link_options(VexarDiscordPortVI PRIVATE -municode)
    target_link_options(VexarDiscordPortVIPresence PRIVATE -static)
endif()

set(VEXARDISCORDPORTVI_VISE_SDK "" CACHE PATH "Optional VISE SDK directory containing include/vise_game.hpp")
if(VEXARDISCORDPORTVI_VISE_SDK)
    set(vise_include "${VEXARDISCORDPORTVI_VISE_SDK}/include")
    if(NOT EXISTS "${vise_include}/vise_game.hpp")
        message(FATAL_ERROR "VEXARDISCORDPORTVI_VISE_SDK must point to a VISE SDK directory with include/vise_game.hpp.")
    endif()
    add_library(VexarDiscordPortVIVise MODULE src/vise_gameplay.cpp)
    target_compile_features(VexarDiscordPortVIVise PRIVATE cxx_std_20)
    target_include_directories(VexarDiscordPortVIVise PRIVATE "${vise_include}")
    set_target_properties(VexarDiscordPortVIVise PROPERTIES PREFIX "" SUFFIX ".asi")
endif()
