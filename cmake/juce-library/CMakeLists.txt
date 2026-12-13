# Standalone project that compiles snds_juce for the shared folder. SndsSharedInstall.cmake runs it once
# per machine and configuration; it is not part of the main build.
cmake_minimum_required(VERSION 3.22...4.3)

project(snds_juce_library LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

find_package(JUCE CONFIG REQUIRED)
include("${CMAKE_CURRENT_LIST_DIR}/../SndsJuceLibrary.cmake")
snds_add_juce_library()

# The linker looks for a library's debug symbols next to it, so the two are installed together.
# JUCE's recommended flags produce symbols for Debug only.
set_target_properties(snds_juce PROPERTIES
    COMPILE_PDB_NAME snds_juce
    COMPILE_PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/pdb/$<CONFIG>")
install(TARGETS snds_juce ARCHIVE DESTINATION .)
install(FILES "${CMAKE_BINARY_DIR}/pdb/Debug/snds_juce.pdb" DESTINATION . CONFIGURATIONS Debug)
