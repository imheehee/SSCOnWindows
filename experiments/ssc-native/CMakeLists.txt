cmake_minimum_required(VERSION 3.16)
project(ssc_native_experiment LANGUAGES C)

include(FetchContent)
set(BUILD_SHARED_LIBS ON)
set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)
set(SSC_ENCODER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SSC_ENCODER_BUILD_TESTS ON CACHE BOOL "" FORCE)
enable_testing()
FetchContent_Declare(ssc_reference
    GIT_REPOSITORY https://github.com/WillyBilly06/samsung-ssc-encoder.git
    GIT_TAG 94f1896f1b80830554b0cc8deec47ab04130e19f
)
FetchContent_MakeAvailable(ssc_reference)
set_target_properties(ssc_encoder PROPERTIES OUTPUT_NAME ssc_native_experimental)
install(TARGETS ssc_encoder RUNTIME DESTINATION . LIBRARY DESTINATION .)
install(FILES "${ssc_reference_SOURCE_DIR}/LICENSE"
    DESTINATION licenses RENAME samsung-ssc-encoder.txt)

add_executable(ssc_native_roundtrip roundtrip.c)
target_link_libraries(ssc_native_roundtrip PRIVATE ssc_encoder ssc_decoder_test)
if(WIN32)
    add_custom_command(TARGET ssc_native_roundtrip POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:ssc_encoder>"
            "$<TARGET_FILE_DIR:ssc_native_roundtrip>")
endif()
add_test(NAME stereo_roundtrip COMMAND ssc_native_roundtrip)
