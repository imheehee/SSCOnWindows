# A2DPWB unit/integration tests (doctest)
#
# Unit tests for app/src/codec_policy.h and the SSC encoder policy decisions.
# Hermetic on purpose: the test binary only compiles the pure decision helpers,
# so it does not link a2dpwb_core / wxWidgets / btstack.

include(CTest)

if(BUILD_TESTING)
    add_executable(a2dpwb_tests
        src/test_main.cpp
        unit/codec_policy_tests.cpp
        unit/audio_timing_tests.cpp
        unit/a760_payload_tests.cpp
        unit/buds_eq_tests.cpp
        unit/ldac_tests.cpp
        unit/speaker_mute_tests.cpp
        unit/multicodec_headset_tests.cpp
        unit/smart_connect_tests.cpp
        ${CMAKE_SOURCE_DIR}/app/src/aptx_encoder.cpp
        ${CMAKE_SOURCE_DIR}/app/src/lhdc_encoder.cpp
        $<TARGET_OBJECTS:lhdcv5_objects>
        ${CMAKE_SOURCE_DIR}/app/src/ldac_encoder.cpp
        $<TARGET_OBJECTS:ldac_objects>
        ${CMAKE_SOURCE_DIR}/app/src/a760_payload.cpp
        integration/negotiation_tests.cpp
    )

    target_include_directories(a2dpwb_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/app/src
        ${CMAKE_SOURCE_DIR}/extern/libldac/inc
        ${CMAKE_SOURCE_DIR}/extern/liblhdcv5/include
        ${CMAKE_CURRENT_SOURCE_DIR}/thirdparty
    )

    target_link_libraries(a2dpwb_tests PRIVATE freeaptx)
    target_compile_features(a2dpwb_tests PRIVATE cxx_std_17)

    if(MSVC)
        target_compile_options(a2dpwb_tests PRIVATE /W3 /utf-8)
    else()
        target_compile_options(a2dpwb_tests PRIVATE -Wall -Wextra)
    endif()

    if(WIN32)
        add_custom_command(TARGET a2dpwb_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:freeaptx> $<TARGET_FILE_DIR:a2dpwb_tests>)
    endif()
    add_test(NAME a2dpwb_tests COMMAND a2dpwb_tests)
endif()

if(BUILD_TESTING AND WIN32)
    # Runs only on an isolated Windows release runner. The default audio
    # endpoint is briefly muted and restored, so keep this out of regular CTest.
    add_executable(speaker_mute_windows_test integration/windows_speaker_mute.cpp
                   ${CMAKE_SOURCE_DIR}/app/src/speaker_mute.cpp)
    target_include_directories(speaker_mute_windows_test PRIVATE ${CMAKE_SOURCE_DIR}/app/src)
    target_compile_features(speaker_mute_windows_test PRIVATE cxx_std_17)
    target_link_libraries(speaker_mute_windows_test PRIVATE ole32 uuid)
endif()

if(BUILD_TESTING AND WIN32)
    add_executable(bond_store_windows_test integration/windows_bond_store.cpp)
    target_include_directories(bond_store_windows_test PRIVATE ${CMAKE_SOURCE_DIR}/app/src)
    target_link_libraries(bond_store_windows_test PRIVATE a2dpwb_core)
    add_dependencies(a2dpwb_tests bond_store_windows_test)
    add_test(NAME bond_store_windows_test COMMAND bond_store_windows_test)
    add_executable(diagnostics_bundle_test integration/diagnostics_bundle.cpp)
    target_link_libraries(diagnostics_bundle_test PRIVATE a2dpwb_core)
    add_dependencies(a2dpwb_tests diagnostics_bundle_test)
    add_test(NAME diagnostics_bundle_test COMMAND diagnostics_bundle_test "${CMAKE_CURRENT_BINARY_DIR}/diagnostics-test.zip")
endif()

if(BUILD_TESTING AND TARGET btstack)
    add_executable(vvt1_source_sdp_test integration/vvt1_source_sdp.c
                   ${CMAKE_SOURCE_DIR}/app/src/a2dp_source_sdp.c)
    target_link_libraries(vvt1_source_sdp_test PRIVATE btstack)
    add_dependencies(a2dpwb_tests vvt1_source_sdp_test)
    add_test(NAME vvt1_source_sdp_test COMMAND vvt1_source_sdp_test)
    add_executable(avdtp_codec_wire_test integration/avdtp_codec_wire.c)
    target_link_libraries(avdtp_codec_wire_test PRIVATE btstack)
    add_dependencies(a2dpwb_tests avdtp_codec_wire_test)
    add_test(NAME avdtp_codec_wire_test COMMAND avdtp_codec_wire_test)
endif()
