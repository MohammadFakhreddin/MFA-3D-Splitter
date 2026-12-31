cmake_minimum_required(VERSION 3.20)
project(MFA_3D_Splitter LANGUAGES C CXX)

set_property(GLOBAL PROPERTY USE_FOLDERS ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Built on its own, everything is on. Added to another project with add_subdirectory (for example as a git
# submodule), only the MfaSplit library is built by default: no executables and no gui dependencies.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(MFA_IS_TOP_LEVEL ON)
else()
    set(MFA_IS_TOP_LEVEL OFF)
endif()
option(MFA_BUILD_CLI "Build the Mfa3dSplitter command-line tool" ${MFA_IS_TOP_LEVEL})
option(MFA_BUILD_GUI "Build the MfaGui mesh inspector (needs Vulkan, SDL2 and the engine modules)" ${MFA_IS_TOP_LEVEL})
option(MFA_BUILD_TESTS "Build the split library's tests (run them with ctest)" OFF)

if(MFA_IS_TOP_LEVEL)
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON CACHE BOOL "Generate compile commands for clangd")
endif()

# Submodules: git tracks only their pinned commits (.gitmodules + gitlinks), never their files.
# Configure fetches the ones this configuration needs when they are missing, so a plain clone builds without a
# manual step. The split library needs lib3mf, expat and Manifold; the gui adds SDL2 and Vulkan.
option(MFA_UPDATE_SUBMODULES "Run 'git submodule update --init --recursive' when a needed submodule is missing" ON)
set(MFA_SUBMODULES submodules/lib3mf submodules/libexpat submodules/manifold)
set(MFA_SUBMODULE_MARKERS
    submodules/lib3mf/CMakeLists.txt
    submodules/lib3mf/submodules/libzip/CMakeLists.txt
    submodules/lib3mf/submodules/zlib/CMakeLists.txt
    submodules/libexpat/expat/CMakeLists.txt
    submodules/manifold/CMakeLists.txt)
if(MFA_BUILD_GUI)
    list(APPEND MFA_SUBMODULES submodules/SDL2 submodules/Vulkan-Headers submodules/Vulkan-Loader)
    list(APPEND MFA_SUBMODULE_MARKERS
        submodules/SDL2/CMakeLists.txt
        submodules/Vulkan-Headers/CMakeLists.txt
        submodules/Vulkan-Loader/CMakeLists.txt)
endif()

function(mfa_missing_submodules out)
    set(missing "")
    foreach(marker IN LISTS MFA_SUBMODULE_MARKERS)
        if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${marker}")
            list(APPEND missing "${marker}")
        endif()
    endforeach()
    set(${out} "${missing}" PARENT_SCOPE)
endfunction()

mfa_missing_submodules(missing_submodules)
if(missing_submodules AND MFA_UPDATE_SUBMODULES AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
    find_package(Git QUIET)
    if(GIT_FOUND)
        message(STATUS "Fetching git submodules (missing: ${missing_submodules})")
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" submodule update --init --recursive -- ${MFA_SUBMODULES}
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            RESULT_VARIABLE submodule_result)
        if(NOT submodule_result EQUAL 0)
            message(WARNING "git submodule update failed with code ${submodule_result}")
        endif()
        mfa_missing_submodules(missing_submodules)
    endif()
endif()
if(missing_submodules)
    message(FATAL_ERROR "Missing submodules: ${missing_submodules}\n"
        "Run: git submodule update --init --recursive -- ${MFA_SUBMODULES}")
endif()

set(LIB3MF_BUILD_SHARED OFF CACHE BOOL "Build lib3mf as a shared library")
set(LIB3MF_TESTS OFF CACHE BOOL "Build lib3mf's upstream tests")
add_subdirectory(submodules/lib3mf EXCLUDE_FROM_ALL)

# lib3mf supplies these MinGW macros as -DNAME (which means NAME=1).
# Match the empty definitions in libzip's generated header to avoid redefining them.
set(libzip_config "${CMAKE_CURRENT_BINARY_DIR}/submodules/lib3mf/libzip/config.h")
if(MINGW AND USE_INCLUDED_LIBZIP AND EXISTS "${libzip_config}")
    get_target_property(lib3mf_compile_options lib3mf COMPILE_OPTIONS)
    file(STRINGS "${libzip_config}" libzip_defines
        REGEX "^#define[ \t]+HAVE_(FSEEKO|FTELLO|STRCASECMP|UNISTD_H)[ \t]*$")
    foreach(definition IN LISTS libzip_defines)
        string(REGEX MATCH "HAVE_[A-Z_]+" macro "${definition}")
        list(TRANSFORM lib3mf_compile_options REPLACE "^-D${macro}$" "-D${macro}=")
    endforeach()
    set_property(TARGET lib3mf PROPERTY COMPILE_OPTIONS "${lib3mf_compile_options}")
endif()

# glm (header-only) is used by Bedrock, so it comes before it; V2's conventions travel with the target.
add_subdirectory(engine/libs/glm/glm EXCLUDE_FROM_ALL)
target_compile_definitions(glm INTERFACE
    GLM_FORCE_SILENT_WARNINGS GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_SWIZZLE GLM_FORCE_LEFT_HANDED)
include_directories(engine/libs/glm/glm)

add_subdirectory(bedrock)
include_directories(bedrock)

set(EXPAT_SHARED_LIBS OFF CACHE BOOL "Build Expat statically")
set(EXPAT_BUILD_DOCS OFF CACHE BOOL "Build Expat documentation")
set(EXPAT_BUILD_EXAMPLES OFF CACHE BOOL "Build Expat examples")
set(EXPAT_BUILD_TESTS OFF CACHE BOOL "Build Expat tests")
set(EXPAT_BUILD_TOOLS OFF CACHE BOOL "Build Expat tools")
add_subdirectory(submodules/libexpat/expat EXCLUDE_FROM_ALL)

# Manifold: exact mesh booleans and level-set meshing for the color split.
set(BUILD_SHARED_LIBS OFF)
set(MANIFOLD_TEST OFF CACHE BOOL "Build Manifold's tests")
set(MANIFOLD_CROSS_SECTION OFF CACHE BOOL "Build Manifold's 2D CrossSection (needs Clipper2)")
set(MANIFOLD_PYBIND OFF CACHE BOOL "Build Manifold's Python bindings")
set(MANIFOLD_PAR OFF CACHE BOOL "Build Manifold with the TBB parallel backend")
set(MANIFOLD_DOWNLOADS OFF CACHE BOOL "Let Manifold download missing dependencies")
# Booleans on a 2M-triangle mesh are far too slow at -O0, so optimize Manifold even in Debug builds.
set(MANIFOLD_OPTIMIZED ON CACHE BOOL "Optimize Manifold even in Debug builds")
add_subdirectory(submodules/manifold EXCLUDE_FROM_ALL)

# Defines the MfaSplit library (the split pipeline, used by the cli, the gui and parent projects) and the
# Mfa3dSplitter executable, which is only built when MFA_BUILD_CLI is on.
add_subdirectory(executables/cli)
if(NOT MFA_BUILD_CLI)
    set_target_properties(Mfa3dSplitter PROPERTIES EXCLUDE_FROM_ALL ON)
endif()

if(MFA_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

#################################################################################
# GUI (executables/gui): MFA_Engine_V2 modules + litehtml webview, same layout as V2.
#################################################################################

if(MFA_BUILD_GUI)
    if(MSVC)
        add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
    endif()
    if(WIN32)
        # lib3mf and SDL pull in <windows.h>; keep std::min/std::max usable.
        add_compile_definitions(NOMINMAX)
    endif()

    ### Vulkan
    add_subdirectory(submodules/Vulkan-Headers EXCLUDE_FROM_ALL)
    include_directories(submodules/Vulkan-Headers/include)
    set(BUILD_TESTS OFF CACHE BOOL "Build Vulkan-Loader tests")
    set(ENABLE_WERROR OFF CACHE BOOL "Vulkan-Loader: warnings as errors (MinGW printf %zu warnings)")
    if(MINGW)
        # No MASM under MinGW: use the loader's C fallback for unknown-extension trampolines.
        set(USE_MASM OFF CACHE BOOL "Vulkan-Loader: use MASM")
        set(JWASM_FOUND OFF CACHE FILEPATH "Vulkan-Loader: hide Strawberry's jwasm so the C fallback is used" FORCE)
    endif()
    add_subdirectory(submodules/Vulkan-Loader EXCLUDE_FROM_ALL)

    ### LibConfig (stb, nlohmann json, tinygltf, tinyobj)
    add_subdirectory(engine/libs/libconfig EXCLUDE_FROM_ALL)
    include_directories(
        engine/libs/libconfig
        engine/libs/libconfig/stb_image
        engine/libs/libconfig/nlohmann
        engine/libs/libconfig/tiny_gltf_loader)

    ### SDL2
    set(SDL_SHARED OFF CACHE BOOL "Build SDL2 as a shared library")
    set(SDL_STATIC ON CACHE BOOL "Build SDL2 as a static library")
    set(SDL_TEST OFF CACHE BOOL "Build SDL2 tests")
    add_subdirectory(submodules/SDL2 EXCLUDE_FROM_ALL)
    include_directories(submodules/SDL2/include)

    ### litehtml
    add_subdirectory(webview/litehtml EXCLUDE_FROM_ALL)
    include_directories(webview/litehtml/include)

    ### ImGui / ImPlot: build dependencies of RenderSystem only; the gui draws no ImGui.
    add_subdirectory(engine/libs/imgui EXCLUDE_FROM_ALL)
    include_directories(engine/libs/imgui)
    add_subdirectory(engine/libs/implot EXCLUDE_FROM_ALL)
    include_directories(engine/libs/implot)

    ### Engine modules
    foreach(module entity_system asset_system importer time_system job_system render_system)
        add_subdirectory(engine/${module} EXCLUDE_FROM_ALL)
        include_directories(engine/${module})
    endforeach()

    ### Shared + WebView
    add_subdirectory(shared EXCLUDE_FROM_ALL)
    include_directories(shared)
    add_subdirectory(webview EXCLUDE_FROM_ALL)
    include_directories(webview)

    add_subdirectory(executables/gui)
endif()
