// SPDX-License-Identifier: MIT
#include "btstack_memory.h"
#include "classic/avdtp_util.h"
#include <stdio.h>
#include <string.h>

int main(void) {
    /* Include every optional codec so the final endpoint cannot starve. */
    btstack_memory_init();
    for (unsigned i = 0; i < 9; ++i) {
        if (!btstack_memory_avdtp_stream_endpoint_get()) {
            fprintf(stderr, "AVDTP pool cannot register source SEP %u\n", i + 1);
            return 1;
        }
    }

    /* Parameters from the AirPods Pro 2 and Tinbuds1 diagnostic. */
    const avdtp_configuration_mpeg_aac_t aac = {
        .object_type = AVDTP_AAC_MPEG4_LC, .sampling_frequency = 48000,
        .channels = 2, .bit_rate = 256000,
    };
    const avdtp_configuration_sbc_t sbc = {
        .sampling_frequency = 48000, .channel_mode = AVDTP_CHANNEL_MODE_DUAL_CHANNEL,
        .block_length = AVDTP_SBC_BLOCK_LENGTH_16, .subbands = AVDTP_SBC_SUBBANDS_8,
        .allocation_method = AVDTP_SBC_ALLOCATION_METHOD_LOUDNESS, .min_bitpool_value = 2, .max_bitpool_value = 35,
    };
    const uint8_t expected_aac[] = {0x40, 0, 0x84, 0x03, 0xe8, 0};
    const uint8_t expected_sbc[] = {0x14, 0x15, 2, 35};
    uint8_t wire[sizeof(expected_aac)] = {0};
    if (avdtp_config_mpeg_aac_store(wire, &aac) || memcmp(wire, expected_aac, sizeof(expected_aac))) {
        fputs("Unexpected AAC-LC 48 kHz stereo 256 kbps configuration\n", stderr);
        return 1;
    }
    if (avdtp_config_sbc_store(wire, &sbc) || memcmp(wire, expected_sbc, sizeof(expected_sbc))) {
        fputs("Unexpected SBC XQ 48 kHz dual-channel configuration\n", stderr);
        return 1;
    }
    return 0;
}
