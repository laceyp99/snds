# Pinned JUCE acquisition and the snds_juce library that snds_core links.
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
# of every fresh configure, and compiling its modules took most of every fresh build. Instead, the
# first configure on a machine installs the pinned JUCE into a shared folder, the first build of each
# configuration adds its compiled modules there, and every build tree (each clone or worktree)
# reuses them. An empty SNDS_JUCE_CACHE_DIR
# keeps JUCE inside the build tree.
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

include("${CMAKE_CURRENT_LIST_DIR}/SndsSharedInstall.cmake")

if(SNDS_JUCE_CACHE_DIR)
    string(SUBSTRING "${SNDS_JUCE_COMMIT}" 0 12 _snds_juce_short_commit)
    set(SNDS_JUCE_PREFIX "${SNDS_JUCE_CACHE_DIR}/juce-${SNDS_JUCE_VERSION}-${_snds_juce_short_commit}")
    set(_snds_juce_marker "lib/cmake/JUCE-${SNDS_JUCE_VERSION}/JUCEConfig.cmake")
    if(NOT EXISTS "${SNDS_JUCE_PREFIX}/${_snds_juce_marker}")
        # A SOURCE_SUBDIR without a CMakeLists.txt makes FetchContent download (or use
        # FETCHCONTENT_SOURCE_DIR_JUCE) without adding JUCE to this build.
        FetchContent_Declare(JUCE ${_snds_juce_fetch_args} SOURCE_SUBDIR snds-source-only)
        FetchContent_MakeAvailable(JUCE)
        # JUCE builds its small juceaide helper with full optimization, which adds about 30 s and gains
        # nothing here. MSVC appends the _CL_ variable to every compiler command.
        set(ENV{_CL_} "-Od")
        snds_install_shared("${juce_SOURCE_DIR}" "${SNDS_JUCE_PREFIX}" "${_snds_juce_marker}" Release)
        unset(ENV{_CL_})
    endif()
    # find_package reuses a cached JUCE_DIR before PATHS, which would keep an existing build tree on
    # the previous pin (same version, other commit) or the previous cache folder.
    unset(JUCE_DIR CACHE)
    find_package(JUCE ${SNDS_JUCE_VERSION} EXACT CONFIG REQUIRED PATHS "${SNDS_JUCE_PREFIX}" NO_DEFAULT_PATH)
else()
    FetchContent_Declare(JUCE ${_snds_juce_fetch_args})
    FetchContent_MakeAvailable(JUCE)
endif()

# snds_juce: the JUCE modules as one static library. With Visual Studio it comes from the shared
# folder, where the first build of each configuration compiles it. The folder name covers everything
# that changes the compiled result, so a new JUCE pin, module setting or compiler gets its own copy.
# Other generators and an empty SNDS_JUCE_CACHE_DIR compile it in the build tree.
include("${CMAKE_CURRENT_LIST_DIR}/SndsJuceLibrary.cmake")
if(SNDS_JUCE_CACHE_DIR AND CMAKE_GENERATOR MATCHES "^Visual Studio")
    set(_snds_library_files
        "${CMAKE_CURRENT_LIST_DIR}/SndsJuceLibrary.cmake"
        "${CMAKE_CURRENT_LIST_DIR}/juce-library/CMakeLists.txt")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_snds_library_files})
    set(_snds_library_key "${SNDS_JUCE_COMMIT};${CMAKE_CXX_COMPILER_ID};${CMAKE_CXX_COMPILER_VERSION}")
    foreach(_snds_file IN LISTS _snds_library_files)
        file(STRINGS "${_snds_file}" _snds_lines) # Ignores the checkout's line endings.
        list(APPEND _snds_library_key "${_snds_lines}")
    endforeach()
    string(SHA256 _snds_library_key "${_snds_library_key}")
    string(SUBSTRING "${_snds_library_key}" 0 12 _snds_library_key)
    set(_snds_library_prefix "${SNDS_JUCE_CACHE_DIR}/juce-library-${_snds_library_key}")

    # Runs on every build and returns at once when the library is there.
    set(_snds_library_config "$<IF:$<CONFIG:Debug>,Debug,Release>")
    add_custom_target(snds_juce_library
        COMMAND "${CMAKE_COMMAND}"
            "-DCMAKE_GENERATOR=${CMAKE_GENERATOR}"
            "-DCMAKE_GENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}"
            "-DCMAKE_GENERATOR_TOOLSET=${CMAKE_GENERATOR_TOOLSET}"
            "-DJUCE_PREFIX=${SNDS_JUCE_PREFIX}"
            "-DJUCE_DIR=${JUCE_DIR}"
            "-DLIBRARY_PREFIX=${_snds_library_prefix}-${_snds_library_config}"
            "-DCONFIG=${_snds_library_config}"
            -P "${CMAKE_CURRENT_LIST_DIR}/SndsSharedInstall.cmake"
        COMMENT "Checking the shared JUCE library"
        VERBATIM)
    add_library(snds_juce STATIC IMPORTED)
    add_dependencies(snds_juce snds_juce_library)
    set_target_properties(snds_juce PROPERTIES
        IMPORTED_CONFIGURATIONS "RELEASE;DEBUG"
        IMPORTED_LOCATION_DEBUG "${_snds_library_prefix}-Debug/snds_juce.lib"
        IMPORTED_LOCATION_RELEASE "${_snds_library_prefix}-Release/snds_juce.lib"
        MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release
        MAP_IMPORTED_CONFIG_MINSIZEREL Release)
    snds_set_juce_interface(snds_juce)
else()
    snds_add_juce_library()
endif()
