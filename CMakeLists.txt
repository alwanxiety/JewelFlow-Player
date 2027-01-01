cmake_minimum_required(VERSION 3.20)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

project(JewelPlayer VERSION 1.5.4 LANGUAGES CXX C)
enable_language(RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
include(FetchContent)

# 1. GLFW
FetchContent_Declare(
        glfw
        URL https://github.com/glfw/glfw/archive/refs/tags/3.4.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(glfw)

# 2. GLM
FetchContent_Declare(
        glm
        URL https://github.com/g-truc/glm/archive/refs/tags/1.0.1.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
set(GLM_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(glm)

# 3. GLAD
FetchContent_Declare(
        glad
        URL https://github.com/libigl/libigl-glad/archive/refs/heads/master.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(glad)

# 4. Dear ImGui
FetchContent_Declare(
        imgui
        URL https://github.com/ocornut/imgui/archive/refs/tags/v1.90.4.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(imgui)

# JewelFlow-local patched ImGui OpenGL3 backend (generated from upstream source; _deps stays untouched).
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(IMGUI_BACKEND_PATCHED "${CMAKE_CURRENT_BINARY_DIR}/imgui_impl_opengl3_jewelflow.cpp")
add_custom_command(
        OUTPUT "${IMGUI_BACKEND_PATCHED}"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/patch_imgui_backend.py"
                "${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp" "${IMGUI_BACKEND_PATCHED}"
        DEPENDS "${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp"
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/patch_imgui_backend.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/ImGuiGLCounters.hpp"
        VERBATIM)
list(APPEND JEWELFLOW_GENERATED_SOURCES "${IMGUI_BACKEND_PATCHED}")

# Rasterize UI fonts with hinting at the actual display size.
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
FetchContent_Declare(
        freetype
        URL https://codeload.github.com/freetype/freetype/zip/refs/tags/VER-2-13-3
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(freetype)

# 5. stb (stb_image and stb_vorbis)
FetchContent_Declare(
        stb
        URL https://github.com/nothings/stb/archive/refs/heads/master.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(stb)

add_executable(JewelPlayer WIN32
        src/AudioEngine.cpp
        src/MediaFoundationDecoder.cpp
        src/Metadata.cpp
        src/LibraryLoader.cpp
        src/Lyricsfetcher.cpp
        src/CoverFetcher.cpp
        src/CoverTextureCache.cpp
        src/Renderer.cpp
        src/WinterEffects.cpp
        src/SmtcManager.cpp
        src/YandexMusicManager.cpp
        src/EmbeddedRuntime.cpp
        src/lzma/LzmaDec.c
        src/lzma/Lzma2Dec.c
        src/ui/UIComponents.cpp
        src/ui/MetadataEditorUI.cpp
        src/ui/LyricsUI.cpp
        src/ui/SettingsUI.cpp
        src/ui/SearchUI.cpp
        src/ui/PlayerUI.cpp
        src/LibraryController.cpp
        src/PlaybackController.cpp
        src/ShelfSystem.cpp
        src/StoragePaths.cpp
        src/StorageMigration.cpp
        src/Application.cpp
        src/main.cpp
        ${stb_SOURCE_DIR}/stb_vorbis.c
        ${glad_SOURCE_DIR}/src/glad.c
        ${imgui_SOURCE_DIR}/imgui.cpp
        ${imgui_SOURCE_DIR}/imgui_draw.cpp
        ${imgui_SOURCE_DIR}/misc/freetype/imgui_freetype.cpp
        ${imgui_SOURCE_DIR}/imgui_tables.cpp
        ${imgui_SOURCE_DIR}/imgui_widgets.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
        ${JEWELFLOW_GENERATED_SOURCES}
)

# Копируем ym_bridge.py для гарантированной доступности при запуске из IDE и папки сборки
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/ym_bridge.py ${CMAKE_CURRENT_BINARY_DIR}/ym_bridge.py COPYONLY)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/jewel_paths.py ${CMAKE_CURRENT_BINARY_DIR}/jewel_paths.py COPYONLY)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/soundcloud_connection.py ${CMAKE_CURRENT_BINARY_DIR}/soundcloud_connection.py COPYONLY)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/soundcloud_downloader.py ${CMAKE_CURRENT_BINARY_DIR}/soundcloud_downloader.py COPYONLY)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/soundcloud_zapret.py ${CMAKE_CURRENT_BINARY_DIR}/soundcloud_zapret.py COPYONLY)
file(GLOB VK_MUSIC_PY_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/vk_music/*.py")
foreach(vk_py IN LISTS VK_MUSIC_PY_FILES)
    get_filename_component(vk_py_name "${vk_py}" NAME)
    configure_file("${vk_py}" "${CMAKE_CURRENT_BINARY_DIR}/vk_music/${vk_py_name}" COPYONLY)
endforeach()
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/resources/jewelflow.rc.in ${CMAKE_CURRENT_BINARY_DIR}/jewelflow.rc @ONLY)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/resources/jewelflow.ico ${CMAKE_CURRENT_BINARY_DIR}/jewelflow.ico COPYONLY)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/jewelflow.rc" PROPERTIES
    OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/resources/jewelflow.ico")
target_sources(JewelPlayer PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/jewelflow.rc")

set(ZAPRET_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/zapret")
set(ZAPRET_ASSETS winws.exe WinDivert.dll WinDivert64.sys cygwin1.dll stun.bin
    tls_clienthello_www_google_com.bin strategies.json NOTICE.txt LICENSE-Flowseal.txt
    LICENSE-WinDivert.txt LICENSE-Cygwin.txt)
set(ZAPRET_HASH_HEADER "#pragma once\n#include <cstddef>\nstruct ZapretAssetHash { const wchar_t* name; const char* sha256; };\nstatic constexpr ZapretAssetHash kZapretAssetHashes[] = {\n")
if(EXISTS "${ZAPRET_DIR}/winws.exe")
    foreach(file IN LISTS ZAPRET_ASSETS)
        configure_file("${ZAPRET_DIR}/${file}" "${CMAKE_CURRENT_BINARY_DIR}/Zapret/${file}" COPYONLY)
        file(SHA256 "${ZAPRET_DIR}/${file}" file_hash)
        string(APPEND ZAPRET_HASH_HEADER "    {L\"${file}\", \"${file_hash}\"},\n")
    endforeach()
endif()
string(APPEND ZAPRET_HASH_HEADER "};\nstatic constexpr size_t kZapretAssetHashCount = sizeof(kZapretAssetHashes) / sizeof(kZapretAssetHashes[0]);\n")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/ZapretHashes.generated.hpp" "${ZAPRET_HASH_HEADER}")

add_executable(SoundCloudNetworkHelper src/SoundCloudNetworkHelper.cpp)
target_include_directories(SoundCloudNetworkHelper PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(SoundCloudNetworkHelper PRIVATE ws2_32 advapi32 bcrypt)
add_dependencies(JewelPlayer SoundCloudNetworkHelper)

set(BYEDPI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/byedpi")
if(EXISTS "${BYEDPI_DIR}/ciadpi.exe")
    foreach(file ciadpi.exe LICENSE NOTICE.txt strategies.json)
        configure_file("${BYEDPI_DIR}/${file}" "${CMAKE_CURRENT_BINARY_DIR}/ByeDPI/${file}" COPYONLY)
    endforeach()
endif()

set(YM_BRIDGE_ONEDIR "${CMAKE_CURRENT_SOURCE_DIR}/dist/ym_bridge")
if(EXISTS "${YM_BRIDGE_ONEDIR}/ym_bridge.exe")
    file(GLOB_RECURSE YM_BRIDGE_DEV_FILES CONFIGURE_DEPENDS "${YM_BRIDGE_ONEDIR}/*")
    foreach(bridge_file IN LISTS YM_BRIDGE_DEV_FILES)
        if(IS_DIRECTORY "${bridge_file}")
            continue()
        endif()
        file(RELATIVE_PATH bridge_rel "${YM_BRIDGE_ONEDIR}" "${bridge_file}")
        configure_file("${bridge_file}" "${CMAKE_CURRENT_BINARY_DIR}/${bridge_rel}" COPYONLY)
    endforeach()
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/dist/ym_bridge.exe")
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/dist/ym_bridge.exe" "${CMAKE_CURRENT_BINARY_DIR}/ym_bridge.exe" COPYONLY)
endif()

target_include_directories(JewelPlayer PRIVATE
        src
        ${stb_SOURCE_DIR}
        ${glad_SOURCE_DIR}/include
        ${imgui_SOURCE_DIR}
        ${imgui_SOURCE_DIR}/backends
)

target_compile_definitions(JewelPlayer PRIVATE IMGUI_ENABLE_FREETYPE JEWELFLOW_VERSION="${PROJECT_VERSION}")

target_link_libraries(JewelPlayer PRIVATE
        freetype
        glfw
        glm::glm
        opengl32
        comdlg32
        gdi32
        shell32
        ole32
        windowscodecs
        winsqlite3
        dwmapi
        winmm
        winhttp
        crypt32
        bcrypt
        ws2_32
        psapi
        windowsapp
        mfplat
        mfreadwrite
        mfuuid
)

if(MSVC)
    # /utf-8 обязателен: исходники и строковые литералы в UTF-8.
    target_compile_options(JewelPlayer PRIVATE /utf-8 /W3)
    target_link_options(JewelPlayer PRIVATE "/SUBSYSTEM:WINDOWS" "/ENTRY:mainCRTStartup")
endif()

# --- Юнит-тесты чистых функций (не требуют окна и аудиоустройства) ---
option(JEWELFLOW_BUILD_TESTS "Build core unit tests" OFF)
if(JEWELFLOW_BUILD_TESTS)
    enable_testing()
    add_executable(jewelflow_tests
            tests/test_core.cpp
            src/Lyricsfetcher.cpp
            src/Metadata.cpp
            src/CoverFetcher.cpp
            src/LibraryLoader.cpp
            src/StoragePaths.cpp
            src/StorageMigration.cpp
            ${glad_SOURCE_DIR}/src/glad.c
    )
    target_include_directories(jewelflow_tests PRIVATE
            src
            ${stb_SOURCE_DIR}
            ${glad_SOURCE_DIR}/include
    )
    target_link_libraries(jewelflow_tests PRIVATE opengl32 gdi32 user32 winhttp crypt32 ole32 windowscodecs winsqlite3 glm::glm)
    target_compile_definitions(jewelflow_tests PRIVATE JEWELFLOW_VERSION="${PROJECT_VERSION}")
    if(MSVC)
        target_compile_options(jewelflow_tests PRIVATE /utf-8 /W3)
    endif()
    add_test(NAME core COMMAND jewelflow_tests)
endif()

# В Release-сборке автоматически формируем чистую папку для релиза (без ninja/cmake мусора)
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    set(RELEASE_DIST_DIR "${CMAKE_CURRENT_BINARY_DIR}/publish")
    set(ROOT_RELEASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/release")
    set(APP_DIST_FOLDER_NAME "JewelFlow")

    set(runtime_files)
    set(runtime_deps)
    set(YM_BRIDGE_ONEDIR "${CMAKE_CURRENT_SOURCE_DIR}/dist/ym_bridge")
    if(EXISTS "${YM_BRIDGE_ONEDIR}/ym_bridge.exe")
        list(APPEND runtime_files ".=dist/ym_bridge")
        file(GLOB_RECURSE YM_BRIDGE_RELEASE_FILES "${YM_BRIDGE_ONEDIR}/*")
        list(APPEND runtime_deps ${YM_BRIDGE_RELEASE_FILES})
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/dist/ym_bridge.exe")
        list(APPEND runtime_files "ym_bridge.exe=dist/ym_bridge.exe")
        list(APPEND runtime_deps "${CMAKE_CURRENT_SOURCE_DIR}/dist/ym_bridge.exe")
    endif()

    if(EXISTS "${YM_BRIDGE_ONEDIR}/ym_bridge.exe" OR EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/dist/ym_bridge.exe")
        if(EXISTS "${BYEDPI_DIR}/ciadpi.exe")
            foreach(file ciadpi.exe LICENSE NOTICE.txt strategies.json)
                list(APPEND runtime_files "ByeDPI/${file}=${BYEDPI_DIR}/${file}")
                list(APPEND runtime_deps "${BYEDPI_DIR}/${file}")
            endforeach()
        endif()
        if(EXISTS "${ZAPRET_DIR}/winws.exe")
            list(APPEND runtime_files "SoundCloudNetworkHelper.exe=$<TARGET_FILE:SoundCloudNetworkHelper>")
            list(APPEND runtime_deps SoundCloudNetworkHelper)
            foreach(file IN LISTS ZAPRET_ASSETS)
                list(APPEND runtime_files "Zapret/${file}=${ZAPRET_DIR}/${file}")
                list(APPEND runtime_deps "${ZAPRET_DIR}/${file}")
            endforeach()
        endif()

        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        set(runtime_bundle "${CMAKE_CURRENT_BINARY_DIR}/jewelflow-runtime.bin")
        set(runtime_rc "${CMAKE_CURRENT_BINARY_DIR}/jewelflow-runtime.rc")
        set(runtime_rc_content "501 RCDATA \"${runtime_bundle}\"\n")
        set(runtime_bundle_deps "${runtime_bundle}")
        add_custom_command(OUTPUT "${runtime_bundle}"
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-runtime.py"
                "${runtime_bundle}" "${CMAKE_CURRENT_SOURCE_DIR}"
                --exclude-prefix "_internal/playwright/" ${runtime_files}
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-runtime.py" ${runtime_deps}
            VERBATIM)
        if(EXISTS "${YM_BRIDGE_ONEDIR}/_internal/playwright")
            set(runtime_playwright_bundle "${CMAKE_CURRENT_BINARY_DIR}/jewelflow-playwright.bin")
            add_custom_command(OUTPUT "${runtime_playwright_bundle}"
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-runtime.py"
                    "${runtime_playwright_bundle}" "${CMAKE_CURRENT_SOURCE_DIR}"
                    --include-prefix "_internal/playwright/" ".=dist/ym_bridge"
                DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack-runtime.py" ${runtime_deps}
                VERBATIM)
            string(APPEND runtime_rc_content "502 RCDATA \"${runtime_playwright_bundle}\"\n")
            list(APPEND runtime_bundle_deps "${runtime_playwright_bundle}")
        endif()
        file(GENERATE OUTPUT "${runtime_rc}" CONTENT "${runtime_rc_content}")
        add_custom_target(JewelFlowEmbeddedRuntime DEPENDS ${runtime_bundle_deps})
        add_dependencies(JewelPlayer JewelFlowEmbeddedRuntime)
        set_source_files_properties("${runtime_rc}" PROPERTIES OBJECT_DEPENDS "${runtime_bundle_deps}")
        target_sources(JewelPlayer PRIVATE "${runtime_rc}")
    else()
        message(FATAL_ERROR "Release build requires an embedded music bridge: dist/ym_bridge/ym_bridge.exe or dist/ym_bridge.exe not found.")
    endif()

    set(_pkg_commands
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${RELEASE_DIST_DIR}/${APP_DIST_FOLDER_NAME}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${RELEASE_DIST_DIR}/${APP_DIST_FOLDER_NAME}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:JewelPlayer>" "${RELEASE_DIST_DIR}/${APP_DIST_FOLDER_NAME}/JewelPlayer.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/resources/jewelflow.ico" "${RELEASE_DIST_DIR}/${APP_DIST_FOLDER_NAME}/jewelflow.ico"
        COMMAND ${CMAKE_COMMAND} -E chdir "${RELEASE_DIST_DIR}" ${CMAKE_COMMAND} -E tar cf "JewelFlow-Release.zip" --format=zip "${APP_DIST_FOLDER_NAME}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${ROOT_RELEASE_DIR}/${APP_DIST_FOLDER_NAME}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RELEASE_DIST_DIR}/${APP_DIST_FOLDER_NAME}/JewelPlayer.exe" "${ROOT_RELEASE_DIR}/${APP_DIST_FOLDER_NAME}/JewelPlayer.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RELEASE_DIST_DIR}/${APP_DIST_FOLDER_NAME}/jewelflow.ico" "${ROOT_RELEASE_DIR}/${APP_DIST_FOLDER_NAME}/jewelflow.ico"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RELEASE_DIST_DIR}/JewelFlow-Release.zip" "${ROOT_RELEASE_DIR}/JewelFlow-Release.zip"
    )

    add_custom_command(TARGET JewelPlayer POST_BUILD
        ${_pkg_commands}
        COMMENT "Packaging clean release into ${RELEASE_DIST_DIR} and ${ROOT_RELEASE_DIR}"
    )
endif()
