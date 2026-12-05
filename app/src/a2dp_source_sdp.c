// SPDX-License-Identifier: MIT
#include "a2dp_source_sdp.h"
#include "bluetooth_sdp.h"
#include "btstack_util.h"
#include "classic/a2dp_source.h"
#include "classic/sdp_server.h"
#include "classic/sdp_util.h"

uint8_t ssc_a2dp_register_source_sdp(uint8_t record[SSC_A2DP_SOURCE_RECORD_SIZE]) {
    a2dp_source_create_sdp_record(record, sdp_create_service_record_handle(),
                                  AVDTP_SOURCE_FEATURE_MASK_PLAYER, "SSC On Windows", "");
    if (de_get_len(record) > SSC_A2DP_SOURCE_RECORD_SIZE) return SDP_HANDLE_INVALID;

    // The pinned builder advertises A2DP 1.4. Match the A2DP 1.3 and AVDTP
    // 1.3 descriptors of the working path without claiming additional features.
    uint8_t *profiles = sdp_get_attribute_value_for_attribute_id(record, BLUETOOTH_ATTRIBUTE_BLUETOOTH_PROFILE_DESCRIPTOR_LIST);
    des_iterator_t list, profile;
    if (!profiles || !des_iterator_init(&list, profiles) || !des_iterator_has_more(&list) ||
        !des_iterator_init(&profile, des_iterator_get_element(&list)) || !des_iterator_has_more(&profile) ||
        des_iterator_get_type(&profile) != DE_UUID || des_iterator_get_size(&profile) != 2 ||
        big_endian_read_16(des_iterator_get_element(&profile), 1) != BLUETOOTH_SERVICE_CLASS_ADVANCED_AUDIO_DISTRIBUTION)
        return SDP_HANDLE_INVALID;
    des_iterator_next(&profile);
    if (!des_iterator_has_more(&profile) || des_iterator_get_type(&profile) != DE_UINT ||
        des_iterator_get_size(&profile) != 2)
        return SDP_HANDLE_INVALID;
    big_endian_store_16(des_iterator_get_element(&profile), 1, 0x0103);
    return sdp_register_service(record);
}
