cmake_minimum_required(VERSION 3.20)
project(MFA_3D_Splitter LANGUAGES C CXX)

set_property(GLOBAL PROPERTY USE_FOLDERS ON)
set(CMAKE_CXX_STANDARD 23)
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
option(MFA_BUILD_GUI "Build the MfaGui mesh inspector (needs the engine's render, shared and webview modules)" ${MFA_IS_TOP_LEVEL})

if(MFA_IS_TOP_LEVEL)
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON CACHE BOOL "Generate compile commands for clangd")
endif()

# Submodules: git tracks only their pinned commits (.gitmodules + gitlinks), never their files.
# Configure fetches the ones this configuration needs when they are missing, so a plain clone builds without a
# manual step. The split library needs lib3mf, expat and Manifold. The engine (engine/, the MFA engine) is a
# submodule too; it fetches its own SDL2 and Vulkan submodules when the gui needs them.
option(MFA_UPDATE_SUBMODULES "Run 'git submodule update --init --recursive' when a needed submodule is missing" ON)
set(MFA_SUBMODULES engine submodules/lib3mf submodules/libexpat submodules/manifold)
set(MFA_SUBMODULE_MARKERS
    engine/CMakeLists.txt
    submodules/lib3mf/CMakeLists.txt
    submodules/lib3mf/submodules/libzip/CMakeLists.txt
    submodules/lib3mf/submodules/zlib/CMakeLists.txt
    submodules/libexpat/expat/CMakeLists.txt
    submodules/manifold/CMakeLists.txt)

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
            COMMAND "${GIT_EXECUTABLE}" submodule update --init -- engine
            COMMAND "${GIT_EXECUTABLE}" submodule update --init --recursive -- submodules/lib3mf submodules/libexpat submodules/manifold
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
        "Run: git submodule update --init engine && git submodule update --init --recursive -- submodules")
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

# The MFA engine (engine/ submodule). The split library needs only mfa::bedrock (and glm); the gui adds the
# render, shared and webview modules.
set(MFA_ENGINE_WITH_RENDER ${MFA_BUILD_GUI})
set(MFA_ENGINE_WITH_SHARED ${MFA_BUILD_GUI})
set(MFA_ENGINE_WITH_WEBVIEW ${MFA_BUILD_GUI})
add_subdirectory(engine)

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

#################################################################################
# GUI (executables/gui): the engine's render, shared and webview modules.
#################################################################################

if(MFA_BUILD_GUI)
    add_subdirectory(executables/gui)
endif()
