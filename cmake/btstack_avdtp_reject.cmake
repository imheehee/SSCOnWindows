# BTstack's A2DP reject event drops the category and error from the wire PDU.
set(avdtp_reject [=[
        case AVDTP_RESPONSE_REJECT_MSG:
            switch (connection->initiator_signaling_packet.signal_identifier){]=])
string(FIND "${avdtp_source}" "${avdtp_reject}" avdtp_reject_offset)
if(avdtp_reject_offset EQUAL -1)
    message(FATAL_ERROR "Recheck BTstack AVDTP reject payload observer")
endif()
string(PREPEND avdtp_source [=[
#include <stdint.h>

typedef void (*ssc_avdtp_reject_observer_t)(uint16_t, uint8_t, uint8_t, uint8_t, uint8_t);
static ssc_avdtp_reject_observer_t ssc_avdtp_reject_observer;
typedef void (*ssc_avdtp_config_observer_t)(uint16_t, const uint8_t *, uint16_t);
static ssc_avdtp_config_observer_t ssc_avdtp_config_observer;
typedef void (*ssc_avdtp_response_observer_t)(uint16_t, uint8_t, uint8_t, uint8_t, const uint8_t *, uint16_t);
static ssc_avdtp_response_observer_t ssc_avdtp_response_observer;

void ssc_avdtp_set_config_observer(ssc_avdtp_config_observer_t observer){
    ssc_avdtp_config_observer = observer;
}
void ssc_avdtp_set_response_observer(ssc_avdtp_response_observer_t observer){
    ssc_avdtp_response_observer = observer;
}

void ssc_avdtp_set_reject_observer(ssc_avdtp_reject_observer_t observer){
    ssc_avdtp_reject_observer = observer;
}

]=])
string(REPLACE "${avdtp_reject}" [=[
        case AVDTP_RESPONSE_REJECT_MSG:
            if (ssc_avdtp_reject_observer) {
                const uint8_t signal = connection->initiator_signaling_packet.signal_identifier;
                const uint16_t count = offset >= 0 && offset < size ? size - offset : 0;
                ssc_avdtp_reject_observer(connection->avdtp_cid, connection->initiator_remote_seid, signal,
                                          count >= 2 ? packet[offset] : 0,
                                          count ? packet[offset + count - 1] : 0);
            }
            switch (connection->initiator_signaling_packet.signal_identifier){]=]
    avdtp_source "${avdtp_source}")

# Capture complete headers and exact bytes, including any continuation fragment.
set(avdtp_config_fragment "uint16_t pos = avdtp_signaling_create_fragment(connection->l2cap_signaling_cid, &connection->initiator_signaling_packet, out_buffer);")
string(FIND "${avdtp_source}" "${avdtp_config_fragment}" avdtp_config_fragment_offset)
if(avdtp_config_fragment_offset EQUAL -1)
    message(FATAL_ERROR "Recheck BTstack AVDTP SetConfiguration wire observer")
endif()
string(REPLACE "${avdtp_config_fragment}" "${avdtp_config_fragment}\n            if (ssc_avdtp_config_observer && connection->initiator_signaling_packet.signal_identifier == AVDTP_SI_SET_CONFIGURATION)\n                ssc_avdtp_config_observer(connection->avdtp_cid, out_buffer, pos);" avdtp_source "${avdtp_source}")

set(avdtp_response_header "avdtp_signaling_packet_t * signaling_header = &connection->initiator_signaling_packet;")
string(FIND "${avdtp_source}" "${avdtp_response_header}" response_offset)
if(response_offset EQUAL -1)
    message(FATAL_ERROR "Recheck BTstack AVDTP response observer")
endif()
string(REPLACE "${avdtp_response_header}" [=[avdtp_signaling_packet_t * signaling_header = &connection->initiator_signaling_packet;
    if (ssc_avdtp_response_observer) {
        switch (signaling_header->signal_identifier) {
            case AVDTP_SI_DISCOVER:
            case AVDTP_SI_GET_CAPABILITIES:
            case AVDTP_SI_GET_ALL_CAPABILITIES:
            case AVDTP_SI_SET_CONFIGURATION:
            case AVDTP_SI_OPEN:
            case AVDTP_SI_START:
                ssc_avdtp_response_observer(connection->avdtp_cid, signaling_header->signal_identifier,
                    signaling_header->transaction_label, signaling_header->message_type, packet, size);
                break;
            default:
                break;
        }
    }]=] avdtp_source "${avdtp_source}")

# CAPABILITIES_DONE can synchronously queue a second request. The original
# footer would then emit the old ACCEPT using the new request's metadata
# and advance its transaction label. Leave the new request untouched.
set(avdtp_caps_footer "                    }\n                    break;\n                \n                case AVDTP_SI_RECONFIGURE:")
string(FIND "${avdtp_source}" "${avdtp_caps_footer}" avdtp_caps_footer_offset)
if(avdtp_caps_footer_offset EQUAL -1)
    message(FATAL_ERROR "Recheck BTstack capability transaction footer")
endif()
string(REPLACE "${avdtp_caps_footer}" [=[
                    }
                    if (connection->initiator_connection_state != AVDTP_SIGNALING_CONNECTION_INITIATOR_IDLE) return;
                    break;

                case AVDTP_SI_RECONFIGURE:]=] avdtp_source "${avdtp_source}")
