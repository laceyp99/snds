# Pinned JUCE acquisition and the shared-module pattern used by snds_core.
include_guard(GLOBAL)

include(FetchContent)

# JUCE 8.0.15 (tag 8.0.15). The archive URL names the full commit and the SHA-256 makes the
# download immutable: CMake rejects any archive whose content differs. Evidence and the
# GIT_REPOSITORY fallback are in spikes/juce-fetch/README.md. For offline configures, point
# FETCHCONTENT_SOURCE_DIR_JUCE at an extracted copy of the same commit.
set(SNDS_JUCE_VERSION 8.0.15)
set(SNDS_JUCE_COMMIT 91ad83ae34a81e0833b1a2b0866f54846370ae53)
set(SNDS_JUCE_SHA256 04f8d5055382582c757be9da069ea98338005f98248facd9c2804435ac853e70)

# Setting up JUCE inside a build tree means building its juceaide helper, which took about 45 s
# of every fresh configure. Instead, the first configure on a machine installs the pinned JUCE
# into a shared folder, and every build tree (each clone or worktree) reuses it. An empty
# SNDS_JUCE_CACHE_DIR keeps JUCE inside the build tree.
if(DEFINED ENV{LOCALAPPDATA})
    file(TO_CMAKE_PATH "$ENV{LOCALAPPDATA}/snds-build" _snds_default_juce_cache)
else()
    set(_snds_default_juce_cache "")
endif()
set(SNDS_JUCE_CACHE_DIR "${_snds_default_juce_cache}" CACHE PATH
    "Folder holding a JUCE install shared by all SNDS build trees; empty keeps JUCE in the build tree")

set(_snds_juce_fetch_args
    URL "https://github.com/juce-framework/JUCE/archive/${SNDS_JUCE_COMMIT}.tar.gz"
    URL_HASH SHA256=${SNDS_JUCE_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)

# Configures, builds and installs the JUCE source in <source_dir> into <prefix>. It installs into a
# private folder first and renames it into place, so <prefix> only ever holds a complete install,
# even when two build trees configure at the same time.
function(snds_install_shared_juce source_dir prefix)
    string(RANDOM LENGTH 8 suffix)
    # Short names: MSBuild fails once its tracking files pass 260 characters.
    cmake_path(GET prefix PARENT_PATH cache_dir)
    set(work "${cache_dir}/tmp-${suffix}")
    set(generator_args -G "${CMAKE_GENERATOR}")
    if(CMAKE_GENERATOR_PLATFORM)
        list(APPEND generator_args -A "${CMAKE_GENERATOR_PLATFORM}")
    endif()
    if(CMAKE_MAKE_PROGRAM AND NOT CMAKE_GENERATOR MATCHES "^Visual Studio")
        list(APPEND generator_args "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}")
    endif()

    message(STATUS "Installing JUCE ${SNDS_JUCE_VERSION} into ${prefix} (once per machine, about a minute)")
    foreach(step
            "-S;${source_dir};-B;${work}/b;${generator_args};-DCMAKE_INSTALL_PREFIX=${work}/i"
            "--build;${work}/b;--config;Release;--parallel"
            "--install;${work}/b;--config;Release")
        execute_process(COMMAND "${CMAKE_COMMAND}" ${step}
            OUTPUT_VARIABLE output ERROR_VARIABLE output RESULT_VARIABLE result)
        if(result)
            file(REMOVE_RECURSE "${work}")
            message(FATAL_ERROR "Installing the shared JUCE failed at: cmake ${step}\n${output}")
        endif()
    endforeach()

    # Another build tree may have finished first. Check before renaming: on Windows a rename onto
    # an existing folder retries for about a minute before it fails.
    set(config "${prefix}/lib/cmake/JUCE-${SNDS_JUCE_VERSION}/JUCEConfig.cmake")
    if(NOT EXISTS "${config}")
        file(RENAME "${work}/i" "${prefix}" RESULT renamed)
    endif()
    file(REMOVE_RECURSE "${work}")
    if(NOT EXISTS "${config}")
        message(FATAL_ERROR "Could not move the shared JUCE into ${prefix}: ${renamed}")
    endif()
endfunction()

if(SNDS_JUCE_CACHE_DIR)
    string(SUBSTRING "${SNDS_JUCE_COMMIT}" 0 12 _snds_juce_short_commit)
    set(SNDS_JUCE_PREFIX "${SNDS_JUCE_CACHE_DIR}/juce-${SNDS_JUCE_VERSION}-${_snds_juce_short_commit}")
    if(NOT EXISTS "${SNDS_JUCE_PREFIX}/lib/cmake/JUCE-${SNDS_JUCE_VERSION}/JUCEConfig.cmake")
        # A SOURCE_SUBDIR without a CMakeLists.txt makes FetchContent download (or use
        # FETCHCONTENT_SOURCE_DIR_JUCE) without adding JUCE to this build.
        FetchContent_Declare(JUCE ${_snds_juce_fetch_args} SOURCE_SUBDIR snds-source-only)
        FetchContent_MakeAvailable(JUCE)
        snds_install_shared_juce("${juce_SOURCE_DIR}" "${SNDS_JUCE_PREFIX}")
    endif()
    # find_package reuses a cached JUCE_DIR before PATHS, which would keep an existing build tree on
    # the previous pin (same version, other commit) or the previous cache folder.
    unset(JUCE_DIR CACHE)
    find_package(JUCE ${SNDS_JUCE_VERSION} EXACT CONFIG REQUIRED PATHS "${SNDS_JUCE_PREFIX}" NO_DEFAULT_PATH)
else()
    FetchContent_Declare(JUCE ${_snds_juce_fetch_args})
    FetchContent_MakeAvailable(JUCE)
endif()

# Compiles the given JUCE modules into <target>, a static library, and re-exports their
# include directories and compile definitions so that executables linking <target> can use
# the JUCE headers without compiling the module sources again.
#
# JUCE modules are INTERFACE libraries that inject their sources into every target linking
# them, so they are linked PRIVATE here and must never be linked into the executables
# directly. This mirrors how juce_add_plugin shares its "shared code" library.
function(snds_share_juce_modules target)
    target_link_libraries(${target} PRIVATE ${ARGN})
    target_include_directories(${target} INTERFACE $<TARGET_PROPERTY:${target},INCLUDE_DIRECTORIES>)
    target_compile_definitions(${target} INTERFACE $<TARGET_PROPERTY:${target},COMPILE_DEFINITIONS>)
endfunction()
