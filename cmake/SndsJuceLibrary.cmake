# The snds_juce static library: the JUCE modules SNDS uses, compiled once with its JUCE settings.
# Included by the main build and by the standalone project in juce-library/.
include_guard(GLOBAL)

set(SNDS_JUCE_MODULES
    juce::juce_core
    juce::juce_events
    juce::juce_data_structures
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_utils
    juce::juce_dsp
    juce::juce_opengl)

set(SNDS_JUCE_DEFINITIONS
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_USE_MP3AUDIOFORMAT=1
    JUCE_STRICT_REFCOUNTEDPOINTER=1)

# Lets targets that link <target> use the JUCE headers. JUCE modules are INTERFACE libraries that
# inject their sources into every target linking them, so only their include directories and
# definitions are passed on, and nothing else may link them directly.
function(snds_set_juce_interface target)
    target_compile_definitions(${target} INTERFACE ${SNDS_JUCE_DEFINITIONS})
    foreach(module IN LISTS SNDS_JUCE_MODULES)
        target_include_directories(${target} INTERFACE $<TARGET_PROPERTY:${module},INTERFACE_INCLUDE_DIRECTORIES>)
        target_compile_definitions(${target} INTERFACE $<TARGET_PROPERTY:${module},INTERFACE_COMPILE_DEFINITIONS>)
        target_link_libraries(${target} INTERFACE $<LINK_ONLY:${module}>)
    endforeach()
endfunction()

# Built without juce_recommended_lto_flags, which snds_core and the executables do use. With them, every
# Release link optimized all of JUCE again, which took about 45 s for each executable and did not
# change the CPU time of the DSP, resampler, artwork or CPU renderer tests.
function(snds_add_juce_library)
    add_library(snds_juce STATIC)
    target_compile_definitions(snds_juce PRIVATE ${SNDS_JUCE_DEFINITIONS})
    target_compile_options(snds_juce PRIVATE $<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/utf-8>)
    target_link_libraries(snds_juce PRIVATE
        ${SNDS_JUCE_MODULES}
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)
    snds_set_juce_interface(snds_juce)
endfunction()
