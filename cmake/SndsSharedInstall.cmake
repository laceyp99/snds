# Installs into the folder shared by all SNDS build trees, and its cleanup. SndsJuce.cmake includes
# this file for the JUCE install; every build also runs it as a script (see the end) for snds_juce.

# Each install holds this file. Its modification time is the last build that used the install.
set(SNDS_LAST_USED_FILE snds-last-used.txt)
set(SNDS_UNUSED_DAYS 14)

# Configures, builds and installs the <config> configuration of the CMake project in <source_dir>
# into <prefix>, passing any further arguments to the configure step. <marker> is a file that the
# finished install contains, relative to <prefix>. It installs into a private folder first and
# renames it into place, so <prefix> only ever holds a complete install, even when two build trees
# get here at the same time.
function(snds_install_shared source_dir prefix marker config)
    string(RANDOM LENGTH 8 suffix)
    # Short names: MSBuild fails once its tracking files pass 260 characters.
    cmake_path(GET prefix PARENT_PATH cache_dir)
    set(work "${cache_dir}/tmp-${suffix}")
    # Lets a later build clean up after an interrupted install.
    file(WRITE "${work}/${SNDS_LAST_USED_FILE}" "")
    set(generator_args -G "${CMAKE_GENERATOR}")
    if(CMAKE_GENERATOR_PLATFORM)
        list(APPEND generator_args -A "${CMAKE_GENERATOR_PLATFORM}")
    endif()
    if(CMAKE_GENERATOR_TOOLSET)
        list(APPEND generator_args -T "${CMAKE_GENERATOR_TOOLSET}")
    endif()
    if(CMAKE_MAKE_PROGRAM AND NOT CMAKE_GENERATOR MATCHES "^Visual Studio")
        list(APPEND generator_args "-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}")
    endif()

    message(STATUS "Installing into ${prefix} (once per machine, about a minute)")
    set(configure -S "${source_dir}" -B "${work}/b" ${generator_args} "-DCMAKE_INSTALL_PREFIX=${work}/i" ${ARGN})
    set(build --build "${work}/b" --config "${config}" --parallel)
    set(install --install "${work}/b" --config "${config}")
    foreach(step configure build install)
        execute_process(COMMAND "${CMAKE_COMMAND}" ${${step}}
            OUTPUT_VARIABLE output ERROR_VARIABLE output RESULT_VARIABLE result)
        if(result)
            file(REMOVE_RECURSE "${work}")
            message(FATAL_ERROR "Installing into ${prefix} failed at: ${step}\n${output}")
        endif()
    endforeach()

    # Another build tree may have finished first. Check before renaming: on Windows a rename onto
    # an existing folder retries for about a minute before it fails.
    if(NOT EXISTS "${prefix}/${marker}")
        file(RENAME "${work}/i" "${prefix}" RESULT renamed)
    endif()
    file(REMOVE_RECURSE "${work}")
    if(NOT EXISTS "${prefix}/${marker}")
        message(FATAL_ERROR "Could not move the finished install into ${prefix}: ${renamed}")
    endif()
endfunction()

# Deletes the installs in <cache_dir> that no build has used for SNDS_UNUSED_DAYS, such as those left
# behind by a JUCE or compiler update. A build tree that still needs one installs it again. Folders
# without the last-used file are never touched. Runs at most once a day, because Windows retries a
# rename of a folder with an open file for about a minute before giving up.
function(snds_remove_unused_installs cache_dir)
    string(TIMESTAMP now "%s" UTC)
    set(last_cleanup_file "${cache_dir}/snds-last-cleanup.txt")
    if(EXISTS "${last_cleanup_file}")
        file(TIMESTAMP "${last_cleanup_file}" last_cleanup "%s" UTC)
        math(EXPR next_cleanup "${last_cleanup} + 24 * 60 * 60")
        if(now LESS next_cleanup)
            return()
        endif()
    endif()
    file(TOUCH "${last_cleanup_file}")
    math(EXPR oldest "${now} - ${SNDS_UNUSED_DAYS} * 24 * 60 * 60")
    file(GLOB last_used_files "${cache_dir}/*/${SNDS_LAST_USED_FILE}")
    foreach(file IN LISTS last_used_files)
        file(TIMESTAMP "${file}" last_used "%s" UTC)
        if(last_used AND last_used LESS oldest)
            cmake_path(GET file PARENT_PATH folder)
            # Renamed first, so that an interrupted delete cannot leave a partial install in use.
            string(RANDOM LENGTH 8 suffix)
            file(RENAME "${folder}" "${cache_dir}/tmp-${suffix}" RESULT renamed)
            if(renamed EQUAL 0)
                message(STATUS "Removed ${folder} (unused for ${SNDS_UNUSED_DAYS} days)")
                file(REMOVE_RECURSE "${cache_dir}/tmp-${suffix}")
            else()
                message(WARNING "Could not remove ${folder}, unused for ${SNDS_UNUSED_DAYS} days; "
                    "a file in it may be open. The next cleanup tries again tomorrow: ${renamed}")
            endif()
        endif()
    endforeach()
endfunction()

# Script mode: makes sure the snds_juce library for CONFIG exists, then cleans up.
if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
    cmake_minimum_required(VERSION 3.22...4.3)
    if(NOT EXISTS "${LIBRARY_PREFIX}/snds_juce.lib")
        snds_install_shared("${CMAKE_CURRENT_LIST_DIR}/juce-library" "${LIBRARY_PREFIX}" snds_juce.lib
            "${CONFIG}" "-DJUCE_DIR=${JUCE_DIR}")
    endif()
    file(TOUCH "${JUCE_PREFIX}/${SNDS_LAST_USED_FILE}" "${LIBRARY_PREFIX}/${SNDS_LAST_USED_FILE}")
    cmake_path(GET LIBRARY_PREFIX PARENT_PATH cache_dir)
    snds_remove_unused_installs("${cache_dir}")
endif()
