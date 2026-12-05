cmake_minimum_required(VERSION 3.16)
project(a2dpwb VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

# --- BTstack Bluetooth stack (user-mode HCI/L2CAP/AVDTP via WinUSB) ---
set(BTSTACK_ROOT ${CMAKE_SOURCE_DIR}/extern/btstack)

if(EXISTS ${BTSTACK_ROOT}/src/hci.c)
    # Core sources
    file(GLOB BTSTACK_CORE_SRC ${BTSTACK_ROOT}/src/*.c)
    # Remove optional codec/audio sources that require external dependencies
    file(GLOB BTSTACK_EXCLUDE_SRC
        ${BTSTACK_ROOT}/src/btstack_lc3*.c
        ${BTSTACK_ROOT}/src/btstack_audio_generator.c
        ${BTSTACK_ROOT}/src/btstack_audio_player.c
        ${BTSTACK_ROOT}/src/btstack_audio_song.c
    )
    if(BTSTACK_EXCLUDE_SRC)
        list(REMOVE_ITEM BTSTACK_CORE_SRC ${BTSTACK_EXCLUDE_SRC})
    endif()
    # Classic BT sources (A2DP, AVDTP, SDP, etc.)
    file(GLOB BTSTACK_CLASSIC_SRC ${BTSTACK_ROOT}/src/classic/*.c)
    # A peer can reject SetAbsoluteVolume without a volume parameter. Still
    # forward its response code so the UI can distinguish rejection from silence.
    set(avrcp_controller "${BTSTACK_ROOT}/src/classic/avrcp_controller.c")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${avrcp_controller}")
    file(READ "${avrcp_controller}" avrcp_controller_source)
    set(volume_response "case AVRCP_PDU_ID_SET_ABSOLUTE_VOLUME:{\n                    if (!avrcp_controller_have_bytes(pos, payload_end, 1u)) return;")
    string(FIND "${avrcp_controller_source}" "${volume_response}" volume_response_offset)
    if(volume_response_offset EQUAL -1)
        message(FATAL_ERROR "Recheck AVRCP absolute volume response handling")
    endif()
    string(REPLACE "${volume_response}" [=[case AVRCP_PDU_ID_SET_ABSOLUTE_VOLUME:{
                    const bool has_parameter = avrcp_controller_have_bytes(pos, payload_end, 1u);
                    if (!has_parameter && ctype != AVRCP_CTYPE_RESPONSE_REJECTED && ctype != AVRCP_CTYPE_RESPONSE_NOT_IMPLEMENTED) return;]=]
        avrcp_controller_source "${avrcp_controller_source}")
    string(REPLACE "event[offset++] = ctype;\n                    event[offset++] = packet[pos++];\n                    (*avrcp_controller_context.avrcp_callback)(HCI_EVENT_PACKET, 0, event, sizeof(event));"
        "event[offset++] = ctype;\n                    event[offset++] = has_parameter ? packet[pos] : 0xff;\n                    (*avrcp_controller_context.avrcp_callback)(HCI_EVENT_PACKET, 0, event, sizeof(event));"
        avrcp_controller_source "${avrcp_controller_source}")
    # Keep BTstack's default notification policy except where the host needs
    # to defer a volume re-registration on a busy media link.
    set(volume_rearm "                avrcp_controller_register_notification(connection, event_id);")
    string(FIND "${avrcp_controller_source}" "${volume_rearm}" volume_rearm_offset)
    if(volume_rearm_offset EQUAL -1)
        message(FATAL_ERROR "Recheck BTstack AVRCP notification re-arm hook")
    endif()
    string(PREPEND avrcp_controller_source [=[
#include <stdint.h>
static int (*ssc_volume_rearm)(uint16_t);
void ssc_avrcp_set_volume_rearm(int (*rearm)(uint16_t)) { ssc_volume_rearm = rearm; }
static void (*ssc_volume_trace)(uint16_t, const char *, uint8_t);
void ssc_avrcp_set_volume_trace(void (*trace)(uint16_t, const char *, uint8_t)) { ssc_volume_trace = trace; }

]=])
    string(REPLACE "${volume_rearm}" [=[
                if (event_id != AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED || !ssc_volume_rearm ||
                    ssc_volume_rearm(connection->avrcp_cid)) {
                    avrcp_controller_register_notification(connection, event_id);
                }]=] avrcp_controller_source "${avrcp_controller_source}")
    string(REPLACE [=[    return l2cap_send(connection->l2cap_signaling_cid, command, pos);
}

static void avrcp_press_and_hold_timeout_handler]=] [=[
    const uint8_t status = l2cap_send(connection->l2cap_signaling_cid, command, pos);
    if (ssc_volume_trace && event_id == AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED)
        ssc_volume_trace(connection->avrcp_cid, "register-tx-status", status);
    return status;
}

static void avrcp_press_and_hold_timeout_handler]=] avrcp_controller_source "${avrcp_controller_source}")
    string(REPLACE "connection->remote_capabilities_state = AVRCP_REMOTE_CAPABILITIES_KNOWN;" [=[
connection->remote_capabilities_state = AVRCP_REMOTE_CAPABILITIES_KNOWN;
                            if (ssc_volume_trace)
                                ssc_volume_trace(connection->avrcp_cid, "capability-volume-changed",
                                    (connection->notifications_supported_by_target >> AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED) & 1);
]=] avrcp_controller_source "${avrcp_controller_source}")
    string(REPLACE "case AVRCP_CTYPE_RESPONSE_INTERIM:
            // register as enabled" [=[
case AVRCP_CTYPE_RESPONSE_INTERIM:
            if (ssc_volume_trace && event_id == AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED)
                ssc_volume_trace(connection->avrcp_cid, "register-rx-interim", ctype);
            // register as enabled]=] avrcp_controller_source "${avrcp_controller_source}")
    if(NOT avrcp_controller_source MATCHES "register-tx-status" OR
       NOT avrcp_controller_source MATCHES "capability-volume-changed" OR
       NOT avrcp_controller_source MATCHES "register-rx-interim")
        message(FATAL_ERROR "Recheck BTstack AVRCP volume trace hooks")
    endif()
    set(generated_avrcp_controller "${CMAKE_CURRENT_BINARY_DIR}/avrcp_controller.c")
    file(WRITE "${generated_avrcp_controller}" "${avrcp_controller_source}")
    list(REMOVE_ITEM BTSTACK_CLASSIC_SRC "${avrcp_controller}")
    list(APPEND BTSTACK_CLASSIC_SRC "${generated_avrcp_controller}")
    # Preserve the entire Media Codec value that the AVDTP parser can accept.
    set(AVDTP_UTIL "${BTSTACK_ROOT}/src/classic/avdtp_util")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${AVDTP_UTIL}.c" "${AVDTP_UTIL}.h")
    file(READ "${AVDTP_UTIL}.h" avdtp_header)
    string(REPLACE "AVDTP_MAX_MEDIA_CODEC_INFORMATION_LENGTH 30"
                   "AVDTP_MAX_MEDIA_CODEC_INFORMATION_LENGTH 196" avdtp_header "${avdtp_header}")
    if(NOT avdtp_header MATCHES "AVDTP_MAX_MEDIA_CODEC_INFORMATION_LENGTH 196")
        message(FATAL_ERROR "Recheck BTstack AVDTP vendor codec event sizing")
    endif()
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/avdtp_util.h" "${avdtp_header}")
    foreach(source IN ITEMS avdtp_util avdtp avdtp_initiator)
        set(original "${BTSTACK_ROOT}/src/classic/${source}.c")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${original}")
        file(READ "${original}" avdtp_source)
        string(REPLACE "\"classic/avdtp_util.h\"" "\"avdtp_util.h\"" avdtp_source "${avdtp_source}")
        if(source STREQUAL "avdtp_initiator")
            include(cmake/btstack_avdtp_reject.cmake)
        endif()
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/${source}.c" "${avdtp_source}")
        list(REMOVE_ITEM BTSTACK_CLASSIC_SRC "${original}")
        list(APPEND BTSTACK_CLASSIC_SRC "${CMAKE_CURRENT_BINARY_DIR}/${source}.c")
    endforeach()
    # Let the app defer Discover on one accepted VVT-1 signaling CID. Keep
    # normal incoming and outgoing timers for all other peers and roles.
    set(BTSTACK_A2DP "${BTSTACK_ROOT}/src/classic/a2dp.c")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BTSTACK_A2DP}")
    file(READ "${BTSTACK_A2DP}" a2dp_source)
    string(REPLACE "#include \"a2dp.h\"
" "" a2dp_source "${a2dp_source}")
    set(timer_start "static void a2dp_config_process_timer_start(uint16_t avdtp_cid){")
    set(discover_now "    if (config_process->outgoing_active){\n        log_info(\"discover seps\");")
    set(discover_later "a2dp_config_process_timer_start(connection->avdtp_cid);")
    foreach(anchor IN ITEMS timer_start discover_now discover_later)
        string(FIND "${a2dp_source}" "${${anchor}}" anchor_offset)
        if(anchor_offset EQUAL -1)
            message(FATAL_ERROR "Recheck pinned BTstack A2DP discovery hook: ${anchor}")
        endif()
    endforeach()
    string(REPLACE "${timer_start}" [=[
static uint16_t ssc_delayed_source_cid, ssc_immediate_source_cid;

void ssc_a2dp_discover_incoming_now(uint16_t cid){
    ssc_immediate_source_cid = cid;
}
static uint32_t ssc_discovery_timer_delay_ms;

void ssc_a2dp_defer_source_discovery(uint16_t cid){
    ssc_delayed_source_cid = cid;
}

static void a2dp_config_process_timer_start(uint16_t avdtp_cid, uint32_t delay_ms){
    ssc_discovery_timer_delay_ms = delay_ms;]=] a2dp_source "${a2dp_source}")
    string(REPLACE "&a2dp_config_process_set_config_timer, A2DP_SET_CONFIG_DELAY_MS);"
                   "&a2dp_config_process_set_config_timer, ssc_discovery_timer_delay_ms);"
                   a2dp_source "${a2dp_source}")
    string(REPLACE "${discover_now}" [=[
    const bool peer_needs_time = role == AVDTP_ROLE_SOURCE && ssc_delayed_source_cid == connection->avdtp_cid;
    if (peer_needs_time) ssc_delayed_source_cid = 0;
    const bool incoming_ready = role == AVDTP_ROLE_SOURCE && ssc_immediate_source_cid == connection->avdtp_cid;
    if (incoming_ready) ssc_immediate_source_cid = 0;
    if ((config_process->outgoing_active || incoming_ready) && !peer_needs_time){
        log_info("discover seps");]=] a2dp_source "${a2dp_source}")
    string(REPLACE "${discover_later}"
                   "a2dp_config_process_timer_start(connection->avdtp_cid, peer_needs_time ? 500 : A2DP_SET_CONFIG_DELAY_MS);"
                   a2dp_source "${a2dp_source}")
    include(cmake/btstack_discovery.cmake)
    include(cmake/btstack_configuration.cmake)
    set(generated_a2dp "${CMAKE_CURRENT_BINARY_DIR}/a2dp.c")
    file(WRITE "${generated_a2dp}" "${a2dp_source}")
    list(REMOVE_ITEM BTSTACK_CLASSIC_SRC "${BTSTACK_A2DP}")
    list(APPEND BTSTACK_CLASSIC_SRC "${generated_a2dp}")
    # Windows platform sources (run loop, WinUSB HCI transport, TLV storage)
    file(GLOB BTSTACK_WINDOWS_SRC ${BTSTACK_ROOT}/platform/windows/*.c)
    # Bind an experimental session to one interface; generic probing always skips A760.
    set(BTSTACK_WINUSB ${BTSTACK_ROOT}/platform/windows/hci_transport_h2_winusb.c)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BTSTACK_WINUSB}")
    file(READ "${BTSTACK_WINUSB}" winusb_source)
    set(open_function "static int usb_try_open_device(const char * device_path){")
    set(setup_async "memset(&usb_overlapped_event_in,")
    foreach(anchor IN ITEMS open_function setup_async)
        string(FIND "${winusb_source}" "${${anchor}}" anchor_offset)
        if(anchor_offset EQUAL -1)
            message(FATAL_ERROR "Cannot enforce the A760 exact-device WinUSB policy")
        endif()
    endforeach()
    set(selector [=[
#include "winusb_a760_target.h"

static const char *ssc_a760_path;
static a760_winusb_prepare_fn ssc_a760_prepare;
static void *ssc_a760_context;

void ssc_winusb_select_a760(const char *path, a760_winusb_prepare_fn prepare, void *context) {
    ssc_a760_path = path;
    ssc_a760_prepare = prepare;
    ssc_a760_context = context;
}

static int usb_try_open_device(const char * device_path){
    if (ssc_a760_path) {
        if (!ssc_a760_prepare || _stricmp(device_path, ssc_a760_path) != 0) return 0;
    } else if (strlen(device_path) >= 8 && _strnicmp(device_path + 8, "vid_0bda&pid_a760", 17) == 0) {
        return 0;
    }
]=])
    string(REPLACE "${open_function}" "${selector}" winusb_source "${winusb_source}")
    string(REPLACE "FILE_SHARE_WRITE | FILE_SHARE_READ,"
        "ssc_a760_path ? 0 : (FILE_SHARE_WRITE | FILE_SHARE_READ),"
        winusb_source "${winusb_source}")
    string(REPLACE "if (!usb_device_handle) goto exit_on_error;"
        "if (usb_device_handle == INVALID_HANDLE_VALUE) { usb_device_handle = NULL; goto exit_on_error; }"
        winusb_source "${winusb_source}")
    string(REPLACE "${setup_async}"
        "if (ssc_a760_path && !ssc_a760_prepare(ssc_a760_context, usb_device_handle, usb_interface_0_handle, (uint8_t)event_in_addr)) goto exit_on_error;\n    ${setup_async}"
        winusb_source "${winusb_source}")
    include(cmake/btstack_acl.cmake)
    list(REMOVE_ITEM BTSTACK_WINDOWS_SRC "${BTSTACK_WINUSB}")
    set(generated_winusb "${CMAKE_CURRENT_BINARY_DIR}/hci_transport_h2_winusb.c")
    file(GENERATE OUTPUT "${generated_winusb}" CONTENT "${winusb_source}")
    list(APPEND BTSTACK_WINDOWS_SRC "${generated_winusb}")
    # 3rd-party dependencies
    set(BTSTACK_3RDPARTY_SRC
        ${BTSTACK_ROOT}/3rd-party/rijndael/rijndael.c
        ${BTSTACK_ROOT}/3rd-party/micro-ecc/uECC.c
        ${BTSTACK_ROOT}/3rd-party/md5/md5.c
        ${BTSTACK_ROOT}/3rd-party/yxml/yxml.c
    )

    # Chipset drivers (Realtek for TP-Link UB500 etc.)
    set(BTSTACK_CHIPSET_SRC
        ${BTSTACK_ROOT}/chipset/realtek/btstack_chipset_realtek.c
    )

    add_library(btstack STATIC
        ${BTSTACK_CORE_SRC}
        ${BTSTACK_CLASSIC_SRC}
        ${BTSTACK_WINDOWS_SRC}
        ${BTSTACK_3RDPARTY_SRC}
        ${BTSTACK_CHIPSET_SRC}
    )
    target_include_directories(btstack PUBLIC
        ${BTSTACK_ROOT}/src
        ${BTSTACK_ROOT}/platform/windows
        ${BTSTACK_ROOT}/platform/posix
        ${BTSTACK_ROOT}/chipset/realtek
        ${BTSTACK_ROOT}/3rd-party/rijndael
        ${BTSTACK_ROOT}/3rd-party/micro-ecc
        ${BTSTACK_ROOT}/3rd-party/md5
        ${BTSTACK_ROOT}/3rd-party/yxml
        ${BTSTACK_ROOT}/3rd-party/bluedroid/encoder/include
        ${BTSTACK_ROOT}/3rd-party/bluedroid/decoder/include
    )
    # btstack_config.h is in app/src/ — included via the app target
    target_include_directories(btstack PUBLIC
        ${CMAKE_SOURCE_DIR}/app/src
    )
    target_compile_definitions(btstack PRIVATE
        _WIN32_WINNT=0x0A00
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )
    if(MSVC)
        # Suppress warnings in third-party code
        target_compile_options(btstack PRIVATE /W1 /utf-8)
    else()
        target_compile_options(btstack PRIVATE -w)
    endif()
    target_link_libraries(btstack PUBLIC setupapi winusb ws2_32)
    message(STATUS "BTstack: Found and configured (WinUSB transport)")
else()
    message(WARNING "BTstack not found at ${BTSTACK_ROOT}. "
        "Run: git submodule update --init --recursive")
endif()

# --- SBC codec (encoder + decoder from BTstack's bundled Bluedroid) ---
set(SBC_ENCODER_DIR ${BTSTACK_ROOT}/3rd-party/bluedroid/encoder)
set(SBC_DECODER_DIR ${BTSTACK_ROOT}/3rd-party/bluedroid/decoder)
if(EXISTS ${SBC_ENCODER_DIR}/srce/sbc_encoder.c)
    add_library(sbc_codec STATIC
        ${SBC_ENCODER_DIR}/srce/sbc_analysis.c
        ${SBC_ENCODER_DIR}/srce/sbc_dct.c
        ${SBC_ENCODER_DIR}/srce/sbc_dct_coeffs.c
        ${SBC_ENCODER_DIR}/srce/sbc_enc_bit_alloc_mono.c
        ${SBC_ENCODER_DIR}/srce/sbc_enc_bit_alloc_ste.c
        ${SBC_ENCODER_DIR}/srce/sbc_enc_coeffs.c
        ${SBC_ENCODER_DIR}/srce/sbc_encoder.c
        ${SBC_ENCODER_DIR}/srce/sbc_packing.c
        ${BTSTACK_ROOT}/src/classic/btstack_sbc_encoder_bluedroid.c
        # Decoder (required by btstack_sbc_bluedroid.c in btstack lib)
        ${SBC_DECODER_DIR}/srce/alloc.c
        ${SBC_DECODER_DIR}/srce/bitalloc.c
        ${SBC_DECODER_DIR}/srce/bitalloc-sbc.c
        ${SBC_DECODER_DIR}/srce/bitstream-decode.c
        ${SBC_DECODER_DIR}/srce/decoder-oina.c
        ${SBC_DECODER_DIR}/srce/decoder-private.c
        ${SBC_DECODER_DIR}/srce/decoder-sbc.c
        ${SBC_DECODER_DIR}/srce/dequant.c
        ${SBC_DECODER_DIR}/srce/framing.c
        ${SBC_DECODER_DIR}/srce/framing-sbc.c
        ${SBC_DECODER_DIR}/srce/oi_codec_version.c
        ${SBC_DECODER_DIR}/srce/synthesis-8-generated.c
        ${SBC_DECODER_DIR}/srce/synthesis-dct8.c
        ${SBC_DECODER_DIR}/srce/synthesis-sbc.c
    )
    target_include_directories(sbc_codec PUBLIC
        ${SBC_ENCODER_DIR}/include
        ${SBC_DECODER_DIR}/include
        ${BTSTACK_ROOT}/src
        ${BTSTACK_ROOT}/src/classic
        ${CMAKE_SOURCE_DIR}/app/src
    )
    if(MSVC)
        target_compile_options(sbc_codec PRIVATE /W1 /utf-8)
    else()
        target_compile_options(sbc_codec PRIVATE -w)
    endif()
    message(STATUS "SBC encoder: Found and configured (Bluedroid)")
else()
    message(WARNING "SBC encoder sources not found at ${SBC_ENCODER_DIR}")
endif()

# --- fdk-aac (AAC-LC encoder for A2DP) ---
set(FDK_AAC_DIR ${CMAKE_SOURCE_DIR}/extern/fdk-aac)
if(EXISTS ${FDK_AAC_DIR}/CMakeLists.txt)
    set(BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    add_subdirectory(${FDK_AAC_DIR} ${CMAKE_BINARY_DIR}/fdk-aac EXCLUDE_FROM_ALL)
    message(STATUS "fdk-aac: Found and configured")
else()
    message(STATUS "fdk-aac not found at ${FDK_AAC_DIR}. AAC codec will be disabled. "
        "To enable: git submodule add https://github.com/mstorsjo/fdk-aac.git extern/fdk-aac")
endif()

# Sony AOSP LDAC encoder. Include its objects in the core archive, which the
# WinUI MSBuild project consumes directly rather than through CMake.
add_library(ldac_objects OBJECT
    extern/libldac/src/ldacBT.c
    extern/libldac/src/ldaclib.c
)
target_include_directories(ldac_objects PRIVATE extern/libldac/inc)
if(MSVC)
    target_include_directories(ldac_objects PRIVATE extern/libldac/msvc)
    target_compile_options(ldac_objects PRIVATE "/FI${CMAKE_CURRENT_SOURCE_DIR}/extern/libldac/msvc/compat.h")
endif()

file(GLOB LHDCV5_ENCODER_SOURCES CONFIGURE_DEPENDS extern/liblhdcv5/src/*.c)
add_library(lhdcv5_objects OBJECT ${LHDCV5_ENCODER_SOURCES})
target_include_directories(lhdcv5_objects PRIVATE extern/liblhdcv5/include)
target_compile_definitions(lhdcv5_objects PRIVATE LHDCV5_MAX_SAMPLE_RATE=48000)
set_property(TARGET lhdcv5_objects PROPERTY C_STANDARD 99)

# Replaceable LGPL aptX engine. Keep it separate from the application archive.
add_library(freeaptx SHARED extern/libfreeaptx/freeaptx.c)
target_include_directories(freeaptx PUBLIC extern/libfreeaptx)
set_target_properties(freeaptx PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)

# --- User-mode application ---
add_subdirectory(app)

# --- Tests (doctest; unit + negotiation policy) ---
enable_testing()
add_subdirectory(tests)
