// SPDX-License-Identifier: MIT
#include "a2dp_source_sdp.h"

// Exercise the pinned server's PDU handler and response buffer directly,
// without a controller or a parallel implementation of SDP.
#include "classic/sdp_server.c"
#include <stdio.h>
#include <string.h>

static const uint8_t empty_reply[] = {0x07, 0, 1, 0, 6, 0, 3, 0x36, 0, 0, 0};
// BTstack encodes variable-length sequences with a two-byte length.
// The captured Windows response uses one-byte lengths for the same values.
static const uint8_t source_reply[] = {
    0x07, 0, 1, 0, 0x18, 0, 0x15, 0x36, 0, 0x12, 0x36, 0, 0x0f,
    0x09, 0, 0x09, 0x36, 0, 9, 0x36, 0, 6, 0x19, 0x11, 0x0d, 0x09, 1, 3, 0};
static const uint8_t avdtp_descriptor[] = {
    0x09, 0, 4, 0x36, 0, 0x12, 0x36, 0, 6, 0x19, 1, 0, 0x09, 0, 0x19,
    0x36, 0, 6, 0x19, 0, 0x19, 0x09, 1, 3};

static int expect(int pass, const char *message) {
    if (!pass) fprintf(stderr, "VVT-1 SDP: %s\n", message);
    return pass;
}

int main(void) {
    // Public protocol fields only. No capture header, addresses or link keys.
    uint8_t request[] = {0x06, 0, 1, 0, 0x0d, 0x35, 3, 0x19, 0x11, 0x0a,
                         0, 0x20, 0x35, 3, 0x09, 0, 9, 0, 0, 0, 0, 0};
    uint8_t record[SSC_A2DP_SOURCE_RECORD_SIZE] = {0};
    btstack_memory_init();
    sdp_server_next_service_record_handle = 0x10001;
    int length = sdp_handle_service_search_attribute_request(request, 48);
    int ok = expect(length == sizeof(empty_reply) && !memcmp(sdp_response_buffer, empty_reply, sizeof(empty_reply)),
                    "unregistered response differs from the failed capture");
    ok &= expect(ssc_a2dp_register_source_sdp(record) == 0, "could not register the production record");
    length = sdp_handle_service_search_attribute_request(request, 48);
    ok &= expect(length == sizeof(source_reply) && !memcmp(sdp_response_buffer, source_reply, sizeof(source_reply)),
                 "Audio Source attribute 0x0009 has incorrect response bytes");
    length = sdp_handle_service_search_attribute_request(request, 24);
    const uint16_t first = big_endian_read_16(sdp_response_buffer, 5);
    if (expect(length >= 12 && 7 + first + 5 == length && first > 0 && first < 21 && sdp_response_buffer[7 + first] == 4,
               "missing continuation state")) {
        ok &= expect(!memcmp(sdp_response_buffer + 7, source_reply + 7, first), "first fragment differs");
        memcpy(request + 17, sdp_response_buffer + 7 + first, 5);
        request[4] = 0x11;
        length = sdp_handle_service_search_attribute_request(request, 48);
        ok &= expect(length == 8 + 21 - first && !memcmp(sdp_response_buffer + 7, source_reply + 7 + first, 21 - first) &&
                         sdp_response_buffer[length - 1] == 0,
                     "continuation did not return the remaining bytes");
    } else {
        ok = 0;
    }
    request[4] = 0x0d;
    request[16] = 4;
    request[17] = 0;
    length = sdp_handle_service_search_attribute_request(request, 48);
    ok &= expect(length == 14 + sizeof(avdtp_descriptor) && !memcmp(sdp_response_buffer + 13, avdtp_descriptor, sizeof(avdtp_descriptor)),
                 "Audio Source protocol descriptor must return L2CAP PSM 0x0019 and AVDTP 1.3");
    request[9] = 0x0b;
    request[16] = 9;
    length = sdp_handle_service_search_attribute_request(request, 48);
    ok &= expect(length == sizeof(empty_reply) && !memcmp(sdp_response_buffer, empty_reply, sizeof(empty_reply)),
                 "source unexpectedly advertised a sink service");
    sdp_unregister_service(sdp_get_service_record_handle(record));
    sdp_deinit();
    btstack_memory_deinit();
    if (ok) puts("VVT-1 SDP request, protocol attributes, and continuation passed");
    return !ok;
}
