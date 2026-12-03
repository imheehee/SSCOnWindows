// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { SSC_A2DP_SOURCE_RECORD_SIZE = 256 };

// Keep the record buffer alive for the lifetime of the SDP server.
uint8_t ssc_a2dp_register_source_sdp(uint8_t record[SSC_A2DP_SOURCE_RECORD_SIZE]);
void ssc_a2dp_defer_source_discovery(uint16_t cid);

#ifdef __cplusplus
}
#endif
