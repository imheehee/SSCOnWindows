# Extend the pinned BTstack's source enumeration without changing signaling direction or SEP order.
string(REPLACE "#define AVDTP_MAX_SEP_NUM 10" "#define AVDTP_MAX_SEP_NUM 62" a2dp_source "${a2dp_source}")

set(discovery_accept "        case AVDTP_SUBEVENT_SIGNALING_CAPABILITIES_DONE:")
set(discovery_match "                if ((sep.type == matching_type) && (sep.in_use == false)) {")
set(discovery_reject "            switch (config_process->state) {\n                case A2DP_W2_RECONFIGURE_WITH_SEID:")
set(discovery_general "            config_process->state = A2DP_CONNECTED;\n            a2dp_replace_subevent_id_and_emit_for_role(role, packet, size, A2DP_SUBEVENT_COMMAND_REJECTED);")
foreach(anchor IN ITEMS discovery_accept discovery_match discovery_reject discovery_general)
    string(FIND "${a2dp_source}" "${${anchor}}" anchor_offset)
    if(anchor_offset EQUAL -1)
        message(FATAL_ERROR "Recheck BTstack discovery overlay: ${anchor}")
    endif()
endforeach()

string(PREPEND a2dp_source [=[
#include <stdint.h>
typedef void (*ssc_sep_observer_t)(uint16_t, uint8_t, uint8_t, uint8_t, uint8_t);
static ssc_sep_observer_t ssc_sep_observer;
static uint16_t ssc_legacy_probe_cid;
static uint16_t ssc_retried_capability_cid;
static uint8_t ssc_retried_capability_seid;
static uint8_t ssc_legacy_read_completed;

void ssc_a2dp_set_legacy_probe(uint16_t cid){
    ssc_legacy_probe_cid = cid;
}

void ssc_a2dp_set_sep_observer(ssc_sep_observer_t observer){
    ssc_sep_observer = observer;
}

]=])
string(REPLACE "${discovery_match}" [=[
                if (role == AVDTP_ROLE_SOURCE && ssc_sep_observer)
                    ssc_sep_observer(cid, sep.seid, sep.type, sep.media_type, sep.in_use);
                bool available_to_query = !sep.in_use || (role == AVDTP_ROLE_SOURCE && sep.media_type == AVDTP_AUDIO);
                bool seen = false;
                for (uint16_t i = 0; i < a2dp_config_process_sep_discovery_count; ++i)
                    seen |= a2dp_config_process_sep_discovery_seps[i].seid == sep.seid;
                if (sep.type == matching_type && available_to_query && !seen &&
                    a2dp_config_process_sep_discovery_count < AVDTP_MAX_SEP_NUM) {]=] a2dp_source "${a2dp_source}")
string(REPLACE "if (remote_sep == NULL){" "if (remote_sep == NULL || remote_sep->in_use){" a2dp_source "${a2dp_source}")

set(event_handler "void a2dp_config_process_avdtp_event_handler(avdtp_role_t role, uint8_t *packet, uint16_t size) {")
string(REPLACE "${event_handler}" [=[
static uint8_t ssc_a2dp_query_capabilities(avdtp_role_t role, uint16_t cid, uint8_t seid){
    if (role == AVDTP_ROLE_SOURCE){
        ssc_retried_capability_cid = 0;
        ssc_retried_capability_seid = 0;
        ssc_legacy_read_completed = 0;
    }
    if (role == AVDTP_ROLE_SOURCE && cid == ssc_legacy_probe_cid) return avdtp_get_capabilities(cid, seid);
    return avdtp_get_all_capabilities(cid, seid, role);
}

void a2dp_config_process_avdtp_event_handler(avdtp_role_t role, uint8_t *packet, uint16_t size) {]=] a2dp_source "${a2dp_source}")
string(REPLACE "                    avdtp_get_all_capabilities(cid, remote_seid, role);"
    "                    ssc_a2dp_query_capabilities(role, cid, remote_seid);" a2dp_source "${a2dp_source}")

# A successful legacy response can still differ from the modern response.
# Reprobe both forms on the same SEP before advancing on an explicit probe.
string(REPLACE "${discovery_accept}" [=[
        case AVDTP_SUBEVENT_SIGNALING_CAPABILITIES_DONE:
            cid = avdtp_subevent_signaling_capabilities_done_get_avdtp_cid(packet);
            if (role == AVDTP_ROLE_SOURCE && cid == ssc_legacy_probe_cid){
                connection = avdtp_get_connection_for_avdtp_cid(cid);
                if (connection && connection->a2dp_source_config_process.state == A2DP_W4_GET_ALL_CAPABILITIES){
                    const uint8_t seid = avdtp_subevent_signaling_capabilities_done_get_remote_seid(packet);
                    if (ssc_sep_observer) ssc_sep_observer(cid, seid, 0xff, 2, connection->initiator_signaling_packet.signal_identifier);
                    if ((ssc_retried_capability_cid != cid || ssc_retried_capability_seid != seid) &&
                        connection->initiator_signaling_packet.signal_identifier == AVDTP_SI_GET_CAPABILITIES &&
                        (!connection->avdtp_version || connection->avdtp_version >= 0x0103)) {
                        ssc_retried_capability_cid = cid;
                        ssc_retried_capability_seid = seid;
                        ssc_legacy_read_completed = 1;
                        if (avdtp_get_all_capabilities(cid, seid, role) == ERROR_CODE_SUCCESS){
                            if (ssc_sep_observer) ssc_sep_observer(cid, seid, 0xff, 3, AVDTP_SI_GET_ALL_CAPABILITIES);
                            break;
                        }
                    }
                }
            }]=] a2dp_source "${a2dp_source}")

# These responses put the initiator back in IDLE before emitting REJECT.
# Try the alternate capability request once; another reject advances to the next SEP.
set(discovery_reject_handler [=[
            if (role == AVDTP_ROLE_SOURCE && config_process->state == A2DP_W4_GET_ALL_CAPABILITIES) {
                uint8_t rejected = REJECT_SIGNAL;
                uint8_t seid = a2dp_config_process_sep_discovery_seps[a2dp_config_process_sep_discovery_index].seid;
                const bool legacy_first = cid == ssc_legacy_probe_cid;
                bool retried = false;
                if (ssc_retried_capability_cid != cid || ssc_retried_capability_seid != seid) {
                    if (!legacy_first && rejected == AVDTP_SI_GET_ALL_CAPABILITIES)
                        retried = avdtp_get_capabilities(cid, seid) == ERROR_CODE_SUCCESS;
                    if (legacy_first && rejected == AVDTP_SI_GET_CAPABILITIES)
                        retried = avdtp_get_all_capabilities(cid, seid, role) == ERROR_CODE_SUCCESS;
                    if (retried) {
                        ssc_retried_capability_cid = cid;
                        ssc_retried_capability_seid = seid;
                    }
                }
                if (retried) {
                    if (ssc_sep_observer) ssc_sep_observer(cid, seid, 0xff, 0, legacy_first);
                    break;
                }
                if (rejected == AVDTP_SI_GET_CAPABILITIES || rejected == AVDTP_SI_GET_ALL_CAPABILITIES) {
                    if (ssc_sep_observer) ssc_sep_observer(cid, seid, 0xff, ssc_legacy_read_completed ? 4 : 1, rejected);
                    uint8_t done[] = { HCI_EVENT_AVDTP_META, 4, AVDTP_SUBEVENT_SIGNALING_CAPABILITIES_DONE, 0, 0, seid };
                    little_endian_store_16(done, 3, cid);
                    a2dp_config_process_avdtp_event_handler(role, done, sizeof(done));
                    if (config_process->state == A2DP_W2_GET_ALL_CAPABILITIES) {
                        config_process->state = A2DP_W4_GET_ALL_CAPABILITIES;
                        ssc_a2dp_query_capabilities(role, cid, a2dp_config_process_sep_discovery_seps[a2dp_config_process_sep_discovery_index].seid);
                    }
                    break;
                }
            }
]=])
string(REPLACE "REJECT_SIGNAL" "avdtp_subevent_signaling_reject_get_signal_identifier(packet)" reject_handler "${discovery_reject_handler}")
string(REPLACE "${discovery_reject}" "${reject_handler}${discovery_reject}" a2dp_source "${a2dp_source}")
string(REPLACE "REJECT_SIGNAL" "avdtp_subevent_signaling_general_reject_get_signal_identifier(packet)" reject_handler "${discovery_reject_handler}")
string(REPLACE "${discovery_general}" "${reject_handler}${discovery_general}" a2dp_source "${a2dp_source}")
