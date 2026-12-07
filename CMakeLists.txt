cmake_minimum_required(VERSION 3.20)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

project(JewelPlayer VERSION 1.2.1 LANGUAGES CXX C)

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
        src/SmtcManager.cpp
        src/YandexMusicManager.cpp
        src/main.cpp
        ${stb_SOURCE_DIR}/stb_vorbis.c
        ${glad_SOURCE_DIR}/src/glad.c
        ${imgui_SOURCE_DIR}/imgui.cpp
        ${imgui_SOURCE_DIR}/imgui_draw.cpp
        ${imgui_SOURCE_DIR}/imgui_tables.cpp
        ${imgui_SOURCE_DIR}/imgui_widgets.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
)

# Копируем ym_bridge.py для гарантированной доступности при запуске из IDE и папки сборки
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/ym_bridge.py ${CMAKE_CURRENT_BINARY_DIR}/ym_bridge.py COPYONLY)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/dist/ym_bridge.exe")
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/dist/ym_bridge.exe" "${CMAKE_CURRENT_BINARY_DIR}/ym_bridge.exe" COPYONLY)
endif()

target_include_directories(JewelPlayer PRIVATE
        src
        ${stb_SOURCE_DIR}
        ${glad_SOURCE_DIR}/include
        ${imgui_SOURCE_DIR}
        ${imgui_SOURCE_DIR}/backends
)

target_compile_definitions(JewelPlayer PRIVATE JEWELFLOW_VERSION="${PROJECT_VERSION}")

target_link_libraries(JewelPlayer PRIVATE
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
            ${glad_SOURCE_DIR}/src/glad.c
    )
    target_include_directories(jewelflow_tests PRIVATE
            src
            ${stb_SOURCE_DIR}
            ${glad_SOURCE_DIR}/include
    )
    target_link_libraries(jewelflow_tests PRIVATE opengl32 gdi32 user32 winhttp crypt32 ole32 windowscodecs winsqlite3 glm::glm)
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

    set(_pkg_commands
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${RELEASE_DIST_DIR}/${APP_DIST_FOLDER_NAME}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${RELEASE_DIST_DIR}/${APP_DIST_FOLDER_NAME}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:JewelPlayer>" "${RELEASE_DIST_DIR}/${APP_DIST_FOLDER_NAME}/JewelPlayer.exe"
    )

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/dist/ym_bridge.exe")
        set(_has_bridge TRUE)
        list(APPEND _pkg_commands
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/dist/ym_bridge.exe" "${RELEASE_DIST_DIR}/${APP_DIST_FOLDER_NAME}/ym_bridge.exe"
        )
    else()
        set(_has_bridge FALSE)
        message(WARNING "dist/ym_bridge.exe not found: release package will not include the Yandex Music bridge. Run build_bridge.bat first.")
    endif()

    list(APPEND _pkg_commands
        COMMAND ${CMAKE_COMMAND} -E chdir "${RELEASE_DIST_DIR}" ${CMAKE_COMMAND} -E tar cf "JewelFlow-Release.zip" --format=zip "${APP_DIST_FOLDER_NAME}"
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${ROOT_RELEASE_DIR}/${APP_DIST_FOLDER_NAME}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${ROOT_RELEASE_DIR}/${APP_DIST_FOLDER_NAME}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RELEASE_DIST_DIR}/${APP_DIST_FOLDER_NAME}/JewelPlayer.exe" "${ROOT_RELEASE_DIR}/${APP_DIST_FOLDER_NAME}/JewelPlayer.exe"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RELEASE_DIST_DIR}/JewelFlow-Release.zip" "${ROOT_RELEASE_DIR}/JewelFlow-Release.zip"
    )

    if(_has_bridge)
        list(APPEND _pkg_commands
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/dist/ym_bridge.exe" "${ROOT_RELEASE_DIR}/${APP_DIST_FOLDER_NAME}/ym_bridge.exe"
        )
    endif()

    add_custom_command(TARGET JewelPlayer POST_BUILD
        ${_pkg_commands}
        COMMENT "Packaging clean release into ${RELEASE_DIST_DIR} and ${ROOT_RELEASE_DIR}"
    )
endif()
