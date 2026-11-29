cmake_minimum_required(VERSION 3.16)
project(ssc_native_experiment LANGUAGES C)

include(FetchContent)
set(BUILD_SHARED_LIBS ON)
set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)
set(SSC_ENCODER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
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
