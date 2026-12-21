cmake_minimum_required(VERSION 3.20)
project(EatLeadRecomp C CXX)

# A first configure that fails (no compiler found yet, say) leaves empty Release
# flags in the cache, and every later configure keeps them: the whole runtime
# and the GPU emulator were then built without optimisation, several times
# slower. Put the usual flags back whenever they are missing.
foreach(_lang C CXX)
    if(CMAKE_${_lang}_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        set(_rel "/O2 /Ob2 /DNDEBUG")
        set(_rwd "/Zi /O2 /Ob1 /DNDEBUG")
    else()
        set(_rel "-O3 -DNDEBUG")
        set(_rwd "-O2 -g -DNDEBUG")
    endif()
    if(NOT CMAKE_${_lang}_FLAGS_RELEASE MATCHES "[-/]O")
        set(CMAKE_${_lang}_FLAGS_RELEASE "${_rel}" CACHE STRING "" FORCE)
    endif()
    if(NOT CMAKE_${_lang}_FLAGS_RELWITHDEBINFO MATCHES "[-/]O")
        set(CMAKE_${_lang}_FLAGS_RELWITHDEBINFO "${_rwd}" CACHE STRING "" FORCE)
    endif()
endforeach()

# Release version (VERSION file) plus the git commit, e.g. "0.1.0 (f421997)".
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/VERSION EL_VERSION)
string(STRIP "${EL_VERSION}" EL_VERSION)
find_package(Git QUIET)
set(EL_COMMIT "")
if(GIT_FOUND)
    execute_process(COMMAND ${GIT_EXECUTABLE} rev-parse --short HEAD
                    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                    OUTPUT_VARIABLE EL_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
endif()
set(EL_VERSION_STRING "${EL_VERSION}")
if(EL_COMMIT)
    set(EL_VERSION_STRING "${EL_VERSION} (${EL_COMMIT})")
endif()
# A generated header (only the files that show the version include it, so a new
# commit doesn't rebuild everything).
file(WRITE ${CMAKE_BINARY_DIR}/el_version.h.tmp "#pragma once\n#define EL_VERSION \"${EL_VERSION_STRING}\"\n")
configure_file(${CMAKE_BINARY_DIR}/el_version.h.tmp ${CMAKE_BINARY_DIR}/generated_include/el_version.h COPYONLY)
set(EL_VERSION_INCLUDE ${CMAKE_BINARY_DIR}/generated_include)
# The same version as numbers, for the exes' version-info block (launcher/versioninfo.rc).
string(REGEX MATCHALL "[0-9]+" EL_VERSION_PARTS "${EL_VERSION}")
list(APPEND EL_VERSION_PARTS 0 0 0)
list(GET EL_VERSION_PARTS 0 EL_VER_MAJOR)
list(GET EL_VERSION_PARTS 1 EL_VER_MINOR)
list(GET EL_VERSION_PARTS 2 EL_VER_PATCH)
file(WRITE ${CMAKE_BINARY_DIR}/el_version_rc.h.tmp
     "#pragma once\n#define EL_VER_MAJOR ${EL_VER_MAJOR}\n#define EL_VER_MINOR ${EL_VER_MINOR}\n"
     "#define EL_VER_PATCH ${EL_VER_PATCH}\n#define EL_VER_STRING \"${EL_VERSION}\"\n")
configure_file(${CMAKE_BINARY_DIR}/el_version_rc.h.tmp ${CMAKE_BINARY_DIR}/generated_include/el_version_rc.h COPYONLY)
# Re-run configure when the version or the checked-out commit changes.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/VERSION)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/.git/HEAD)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/.git/HEAD)
    file(READ ${CMAKE_CURRENT_SOURCE_DIR}/.git/HEAD EL_GIT_HEAD)
    if(EL_GIT_HEAD MATCHES "^ref: (.*)\n?$")
        string(STRIP "${CMAKE_MATCH_1}" EL_GIT_REF)
        if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/.git/${EL_GIT_REF})
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/.git/${EL_GIT_REF})
        endif()
    endif()
endif()
message(STATUS "Eat Lead Recomp ${EL_VERSION_STRING}")

# The generated code relies on GNU extensions (weak/alias attributes, __int128,
# __builtin_*), so the whole project is built with Clang. On Windows that means
# clang-cl from Visual Studio's "C++ Clang tools for Windows" component.
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR
        "Eat Lead Recomp must be built with Clang.\n"
        "Windows: install Visual Studio 2022 with 'C++ Clang tools for Windows', then configure with\n"
        "  cmake -B build -G Ninja -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_BUILD_TYPE=Release")
endif()

# Newer Visual Studio STL versions refuse a slightly older clang-cl
# (STL1000); the STL works with it.
if(MSVC)
    add_compile_definitions(_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(BUILD_SHARED_LIBS OFF)

set(EL_ROOT ${CMAKE_CURRENT_SOURCE_DIR})
set(XR_DIR ${EL_ROOT}/thirdparty/XenonRecomp)
set(EL_GENERATED_DIR ${EL_ROOT}/generated/ppc)

# CI: build and link the whole runtime against a tiny stand-in for the generated
# code (ci/stub_ppc), so Windows builds can be checked without any game files.
option(EL_CI_STUB "Build against ci/stub_ppc instead of generated/ppc (no game files needed)" OFF)
if(EL_CI_STUB)
    set(EL_GENERATED_DIR ${EL_ROOT}/ci/stub_ppc)
endif()

# MinGW (llvm-mingw, MSYS2 clang64): link the C++ runtime statically so the
# executables run without extra DLLs next to them.
if(MINGW)
    add_link_options(-static)
    # The fmt bundled with XenonRecomp uses malloc/free without including
    # <cstdlib>; libc++ (llvm-mingw) doesn't provide them transitively.
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include cstdlib>")
endif()

# ---------------------------------------------------------------------------
# XenonRecomp (submodule) + the WET patch set
# ---------------------------------------------------------------------------
if(NOT EXISTS ${XR_DIR}/CMakeLists.txt OR NOT EXISTS ${XR_DIR}/thirdparty/simde/x86/sse.h)
    message(FATAL_ERROR "XenonRecomp submodule missing. Run:\n  git submodule update --init --recursive")
endif()

find_package(Git REQUIRED)
# Applies patches/<patch> to a submodule once (re-applies from a clean checkout
# when the patch set changes).
function(el_apply_patch dir patch)
    set(file ${EL_ROOT}/patches/${patch})
    execute_process(
        COMMAND ${GIT_EXECUTABLE} apply --reverse --check ${file}
        WORKING_DIRECTORY ${dir} RESULT_VARIABLE present OUTPUT_QUIET ERROR_QUIET)
    if(NOT present EQUAL 0)
        execute_process(COMMAND ${GIT_EXECUTABLE} checkout -- . WORKING_DIRECTORY ${dir} OUTPUT_QUIET ERROR_QUIET)
        # checkout doesn't remove files an earlier version of the patch added.
        file(READ ${file} text)
        string(REGEX MATCHALL "\n--- /dev/null\n\\+\\+\\+ b/[^\n]+" added "\n${text}")
        foreach(entry ${added})
            string(REGEX REPLACE ".*\\+\\+\\+ b/" "" path "${entry}")
            string(STRIP "${path}" path)
            file(REMOVE ${dir}/${path})
        endforeach()
        execute_process(
            COMMAND ${GIT_EXECUTABLE} apply --whitespace=nowarn ${file}
            WORKING_DIRECTORY ${dir} RESULT_VARIABLE result)
        if(NOT result EQUAL 0)
            message(FATAL_ERROR "Could not apply patches/${patch} to ${dir}.\n"
                "Reset the submodule (git -C ${dir} checkout .) and configure again.")
        endif()
        message(STATUS "Applied patches/${patch}")
    endif()
endfunction()
el_apply_patch(${XR_DIR} xenonrecomp-el.patch)

add_subdirectory(${XR_DIR} thirdparty/XenonRecomp EXCLUDE_FROM_ALL)

# `cmake --build build --target recompile` : default.xex -> generated/ppc/*.cpp
# Cross-compiling (Windows build made on Linux), XenonRecomp has to run on the
# build machine: EL_HOST_XENONRECOMP names a native build of it.
set(EL_HOST_XENONRECOMP "" CACHE FILEPATH "XenonRecomp built for the build machine (cross-compiling)")
if(CMAKE_CROSSCOMPILING AND NOT EL_HOST_XENONRECOMP)
    add_custom_target(recompile
        COMMAND ${CMAKE_COMMAND} -E echo "Cross-compiling: set EL_HOST_XENONRECOMP to a XenonRecomp built for this machine"
        COMMAND ${CMAKE_COMMAND} -E false
        VERBATIM)
else()
    if(CMAKE_CROSSCOMPILING)
        set(EL_RECOMPILER ${EL_HOST_XENONRECOMP})
        set(EL_RECOMPILER_DEPENDS "")
    else()
        set(EL_RECOMPILER $<TARGET_FILE:XenonRecomp>)
        set(EL_RECOMPILER_DEPENDS XenonRecomp)
    endif()
    add_custom_target(recompile
        COMMAND ${CMAKE_COMMAND} -E make_directory ${EL_GENERATED_DIR}
        COMMAND ${EL_RECOMPILER} ${EL_ROOT}/config/EL_config.toml ${XR_DIR}/XenonUtils/ppc_context.h
        WORKING_DIRECTORY ${EL_ROOT}/config
        DEPENDS ${EL_RECOMPILER_DEPENDS}
        COMMENT "Recompiling game/extracted/default.xex into generated/ppc (re-run CMake configure afterwards)"
        VERBATIM)
endif()

# Only the recompiler tools (the native half of a cross build).
option(EL_HOST_TOOLS_ONLY "Configure only XenonRecomp / XenonAnalyse" OFF)
if(EL_HOST_TOOLS_ONLY)
    return()
endif()

# ---------------------------------------------------------------------------
# Renderer: Xenia's GPU emulation (Vulkan)
# ---------------------------------------------------------------------------
option(EL_RENDERER "Build the Vulkan renderer (Xenia's GPU emulation)" ON)
if(EL_RENDERER)
    include(cmake/xenia.cmake)
endif()

include(cmake/sdl.cmake)

# ---------------------------------------------------------------------------
# Eat Lead Launcher: settings window that edits eatlead.ini and starts the game (Windows)
# ---------------------------------------------------------------------------
if(WIN32)
    enable_language(RC)
    # Drawn on the GPU (Direct3D 11) with Dear ImGui, the same drawing as the F1 menu.
    set(EL_IMGUI ${CMAKE_SOURCE_DIR}/thirdparty/xenia/third_party/imgui)
    add_executable(EatLeadLauncher WIN32 launcher/launcher.cpp launcher/launcher.rc
                   ${EL_IMGUI}/imgui.cpp ${EL_IMGUI}/imgui_draw.cpp ${EL_IMGUI}/imgui_tables.cpp ${EL_IMGUI}/imgui_widgets.cpp
                   ${EL_IMGUI}/backends/imgui_impl_dx11.cpp ${EL_IMGUI}/backends/imgui_impl_win32.cpp)
    set_target_properties(EatLeadLauncher PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/runtime)
    target_compile_definitions(EatLeadLauncher PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
    target_include_directories(EatLeadLauncher PRIVATE ${EL_VERSION_INCLUDE} ${CMAKE_SOURCE_DIR}/runtime/src
                               ${CMAKE_SOURCE_DIR}/thirdparty/xenia ${EL_IMGUI})
    # The menus' fonts (assets/fonts, SIL Open Font License, with their licences).
    add_custom_command(TARGET EatLeadLauncher POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/assets/fonts $<TARGET_FILE_DIR:EatLeadLauncher>/fonts)
    # Matt in ink, for the comic look (assets/comic).
    add_custom_command(TARGET EatLeadLauncher POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/assets/comic $<TARGET_FILE_DIR:EatLeadLauncher>/comic)
    target_link_libraries(EatLeadLauncher PRIVATE comctl32 comdlg32 shell32 winhttp advapi32 winmm ole32 windowscodecs uuid dxgi d3d11 d3dcompiler dwmapi gdiplus)
    if(EL_HAVE_SDL)   # controllers in the launcher, as in the game
        target_link_libraries(EatLeadLauncher PRIVATE SDL2::SDL2-static)
        target_compile_definitions(EatLeadLauncher PRIVATE LAUNCHER_HAVE_SDL=1)
    endif()
    # Icon: launcher/game.ico, or your own launcher/launcher.ico (not in git) instead.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/launcher/launcher.ico)
        set_source_files_properties(launcher/launcher.rc PROPERTIES COMPILE_DEFINITIONS EL_LAUNCHER_ICON
                                    OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/launcher/launcher.ico;${CMAKE_CURRENT_SOURCE_DIR}/launcher/versioninfo.rc")
    else()
        set_source_files_properties(launcher/launcher.rc PROPERTIES
                                    OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/launcher/game.ico;${CMAKE_CURRENT_SOURCE_DIR}/launcher/versioninfo.rc")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/launcher)
    target_compile_definitions(EatLeadLauncher PRIVATE EL_VI_LAUNCHER)
    if(MINGW)
        # Release builds drop the symbol/debug sections (smaller, fewer antivirus false positives).
        target_link_options(EatLeadLauncher PRIVATE -municode $<$<CONFIG:Release>:-s>)
    elseif(MSVC)
        target_link_options(EatLeadLauncher PRIVATE /MANIFEST:NO)
    endif()
endif()

# ---------------------------------------------------------------------------
# Eat Lead Setup: downloads the tools and the source, builds from the player's ISO
# (Windows). Contains nothing from the game; published with each release.
# ---------------------------------------------------------------------------
if(WIN32)
    add_executable(EatLeadSetup WIN32 launcher/setup.cpp launcher/launcher.rc)
    set_target_properties(EatLeadSetup PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/runtime)
    target_compile_definitions(EatLeadSetup PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
    target_include_directories(EatLeadSetup PRIVATE ${EL_VERSION_INCLUDE})
    target_compile_definitions(EatLeadSetup PRIVATE EL_VI_SETUP)
    target_link_libraries(EatLeadSetup PRIVATE comctl32 comdlg32 shell32 ole32 uuid winhttp windowscodecs)
    if(MINGW)
        # One file that runs anywhere (no libc++ / unwind DLLs next to it).
        target_link_options(EatLeadSetup PRIVATE -municode -static $<$<CONFIG:Release>:-s>)
    elseif(MSVC)
        # launcher.rc carries the manifest; don't let the linker add a second one.
        target_link_options(EatLeadSetup PRIVATE /MANIFEST:NO)
    endif()
endif()

# ---------------------------------------------------------------------------
# Runtime (only once the generated code exists)
# ---------------------------------------------------------------------------
if(EXISTS ${EL_GENERATED_DIR}/ppc_func_mapping.cpp)
    add_subdirectory(runtime)
else()
    message(WARNING
        "generated/ppc/ does not exist yet, so the game itself is not part of this build.\n"
        "  1. python tools/prepare_game.py <your Eat Lead .iso>\n"
        "  2. cmake --build build --target recompile\n"
        "  3. cmake build   (re-configure; the EatLeadRecomp target appears)\n"
        "  4. cmake --build build")
endif()
