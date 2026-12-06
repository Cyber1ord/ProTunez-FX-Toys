cmake_minimum_required(VERSION 3.22)

# Apple Silicon only (set before project()).
if(APPLE)
    set(CMAKE_OSX_ARCHITECTURES "arm64" CACHE STRING "" FORCE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "" FORCE)
endif()

project(ProTunezFXToys VERSION 0.7.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(PTFX_BUILD_PLUGIN "Build the plugin (needs JUCE)" ON)
option(PTFX_BUILD_TESTS "Build the sound-engine tests" ON)



if(PTFX_BUILD_PLUGIN)
    include(FetchContent)
    FetchContent_Declare(JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG 8.0.4
        GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(JUCE)

    if(APPLE)
        set(PTFX_FORMATS AU VST3 Standalone)
    else()
        set(PTFX_FORMATS VST3 Standalone) # for test-compiling only
    endif()

    juce_add_plugin(ProTunezFXToys
        PRODUCT_NAME "ProTunez FX Toys"
        COMPANY_NAME "The Revivalists Media"
        BUNDLE_ID "com.revivalistsmedia.protunezfxtoys"
        PLUGIN_MANUFACTURER_CODE Rvmd
        PLUGIN_CODE PzFx
        FORMATS ${PTFX_FORMATS}
        IS_SYNTH FALSE
        NEEDS_MIDI_INPUT TRUE
        NEEDS_MIDI_OUTPUT FALSE
        IS_MIDI_EFFECT FALSE
        EDITOR_WANTS_KEYBOARD_FOCUS FALSE
        AU_MAIN_TYPE kAudioUnitType_Effect
        VST3_CATEGORIES Fx
        COPY_PLUGIN_AFTER_BUILD FALSE)

    target_sources(ProTunezFXToys PRIVATE
        Source/PluginProcessor.cpp
        Source/PresetManager.cpp
        Source/IrLibrary.cpp
        Source/IrLoader.cpp
        Source/FactoryPresets.cpp
        Source/UI/Theme.cpp
        Source/UI/Widgets.cpp
        Source/UI/EffectView.cpp
        Source/UI/Header.cpp
        Source/UI/Views.cpp
        Source/UI/HeatView.cpp
        Source/UI/EchoView.cpp
        Source/UI/PlateView.cpp
        Source/UI/MorphView.cpp
        Source/UI/TuneView.cpp
        Source/UI/TuneGraphView.cpp
        Source/UI/FreezeView.cpp
        Source/UI/CrystalView.cpp
        Source/UI/SpaceView.cpp
        Source/PluginEditor.cpp)

    target_compile_definitions(ProTunezFXToys PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        JUCE_DISPLAY_SPLASH_SCREEN=0)

    target_link_libraries(ProTunezFXToys
        PRIVATE juce::juce_audio_utils juce::juce_dsp
        PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags juce::juce_recommended_warning_flags)
endif()

if(PTFX_BUILD_PLUGIN)
    # Task 20 (Ruling 16): the 8 bundled Space IRs are rendered at build time by our own Plate and FdnRoom engines and copied into every bundle.
    # They are build outputs and are not committed.
    juce_add_console_app(RenderIRs PRODUCT_NAME "RenderIRs")
    target_sources(RenderIRs PRIVATE tools/RenderIRs.cpp)
    target_compile_definitions(RenderIRs PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 PTFX_VERSION="${PROJECT_VERSION}")
    target_link_libraries(RenderIRs PRIVATE juce::juce_audio_formats juce::juce_recommended_config_flags)

    set(PTFX_IR_FILES 01-steel-plate.flac 02-gold-foil-plate.flac 03-studio-plate-a.flac 04-studio-plate-b.flac
        05-studio-plate-c.flac 06-room.flac 07-hall.flac 08-cathedral.flac PROVENANCE.txt)
    set(PTFX_IR_OUT "")
    foreach(f IN LISTS PTFX_IR_FILES)
        list(APPEND PTFX_IR_OUT "${CMAKE_BINARY_DIR}/IRs/${f}")
    endforeach()
    add_custom_command(OUTPUT ${PTFX_IR_OUT}
        COMMAND RenderIRs "${CMAKE_BINARY_DIR}/IRs"
        DEPENDS RenderIRs
        COMMENT "Rendering the bundled Space IRs (RenderIRs)"
        VERBATIM)
    add_custom_target(ptfx_irs ALL DEPENDS ${PTFX_IR_OUT})

    foreach(fmt IN LISTS PTFX_FORMATS)
        set(tgt ProTunezFXToys_${fmt})
        if(NOT TARGET ${tgt})
            continue()
        endif()
        add_dependencies(${tgt} ptfx_irs)
        if(APPLE)
            set(ptfx_ir_dest "$<TARGET_BUNDLE_CONTENT_DIR:${tgt}>/Resources/IRs")
        elseif(fmt STREQUAL "VST3")
            set(ptfx_ir_dest "$<TARGET_FILE_DIR:${tgt}>/../Resources/IRs") # .vst3/Contents/<arch>/ -> .vst3/Contents/Resources/IRs
        else()
            continue() # the Linux standalone is a bare executable: Space renders the IRs in memory
        endif()
        add_custom_command(TARGET ${tgt} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${ptfx_ir_dest}"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/IRs" "${ptfx_ir_dest}"
            VERBATIM)
    endforeach()
endif()

if(PTFX_BUILD_TESTS)
    enable_testing()
    add_subdirectory(Tests)
endif()

if(PTFX_BUILD_PLUGIN AND NOT APPLE)
    # Linux-only helper: renders each screen to PNG for checking.
    juce_add_console_app(Screenshots PRODUCT_NAME "Screenshots")
    get_target_property(PTFX_SOURCES ProTunezFXToys SOURCES)
    target_sources(Screenshots PRIVATE tools/Screenshots.cpp ${PTFX_SOURCES})
    target_compile_definitions(Screenshots PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
    target_link_libraries(Screenshots PRIVATE juce::juce_audio_utils juce::juce_dsp juce::juce_recommended_config_flags)
endif()

if(PTFX_BUILD_PLUGIN AND PTFX_BUILD_TESTS)
    # JUCE-based tests: presets and the whole processor.
    juce_add_console_app(PluginTests PRODUCT_NAME "PluginTests")
    get_target_property(PTFX_TEST_SOURCES ProTunezFXToys SOURCES)
    target_sources(PluginTests PRIVATE Tests/PluginTests.cpp tools/RenderIRs.cpp ${PTFX_TEST_SOURCES})
    target_compile_definitions(PluginTests PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 PTFX_RENDERIRS_NO_MAIN=1 PTFX_VERSION="${PROJECT_VERSION}")
    target_link_libraries(PluginTests PRIVATE juce::juce_audio_utils juce::juce_dsp Catch2::Catch2WithMain juce::juce_recommended_config_flags)
    add_test(NAME PluginTests COMMAND PluginTests)

    # Task 20: the built bundles carry the 8 bundled IRs inside the size budget (build the plug-in first: `cmake --build . && ctest`).
    if(APPLE)
        set(PTFX_IR_BUNDLES "$<TARGET_BUNDLE_DIR:ProTunezFXToys_AU>|$<TARGET_BUNDLE_DIR:ProTunezFXToys_VST3>|$<TARGET_BUNDLE_DIR:ProTunezFXToys_Standalone>")
    else()
        set(PTFX_IR_BUNDLES "$<TARGET_FILE_DIR:ProTunezFXToys_VST3>/../..")
    endif()
    add_test(NAME bundle_irs COMMAND ${CMAKE_COMMAND} "-DBUNDLES=${PTFX_IR_BUNDLES}" -P ${CMAKE_SOURCE_DIR}/tools/check-bundle-irs.cmake)
endif()
