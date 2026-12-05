// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
struct ssc_usb_acl_stats {
    uint32_t completed, max_us, submit_failures, completion_failures, last_error;
    uint32_t event_read_errors, event_rearm_errors;
};
// Called only on the BTstack run loop.
struct ssc_usb_acl_stats ssc_winusb_take_acl_stats(void);
#ifdef __cplusplus
}
#endif
