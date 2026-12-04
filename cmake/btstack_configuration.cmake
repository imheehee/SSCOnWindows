# The explicit configuration wrappers otherwise return the encoder's packing
# status even when avdtp_set_configuration refused to queue the command.
set(configure_start "void a2dp_config_process_set_config(avdtp_role_t role, avdtp_connection_t *connection) {")
set(configure_send "        default:\n            return;\n    }\n    config_process->state = A2DP_W4_SET_CONFIGURATION;\n    avdtp_set_configuration(")
set(configure_end "config_process->local_stream_endpoint->remote_configuration);\n}\n\nstatic void\na2dp_config_process_handle_media_capability")
foreach(anchor IN ITEMS configure_start configure_send configure_end)
    string(FIND "${a2dp_source}" "${${anchor}}" anchor_offset)
    if(anchor_offset EQUAL -1)
        message(FATAL_ERROR "Recheck pinned BTstack A2DP configuration hook: ${anchor}")
    endif()
endforeach()
string(REPLACE "${configure_start}" "static uint8_t ssc_a2dp_try_set_config(avdtp_role_t role, avdtp_connection_t *connection) {" a2dp_source "${a2dp_source}")
string(REPLACE "${configure_send}" [=[        default:
            return ERROR_CODE_COMMAND_DISALLOWED;
    }
    config_process->state = A2DP_W4_SET_CONFIGURATION;
    uint8_t status = avdtp_set_configuration(]=] a2dp_source "${a2dp_source}")
string(REPLACE "${configure_end}" [=[config_process->local_stream_endpoint->remote_configuration);
    if (status != ERROR_CODE_SUCCESS) config_process->state = A2DP_DISCOVERY_DONE;
    return status;
}

void a2dp_config_process_set_config(avdtp_role_t role, avdtp_connection_t *connection) {
    (void) ssc_a2dp_try_set_config(role, connection);
}

static void
a2dp_config_process_handle_media_capability]=] a2dp_source "${a2dp_source}")
string(REGEX REPLACE "(#ifdef ENABLE_A2DP_EXPLICIT_CONFIG\n)[ ]+a2dp_config_process_set_config\\(role, connection\\);\n#endif"
    "\\1    status = ssc_a2dp_try_set_config(role, connection);\n    if (status != ERROR_CODE_SUCCESS) return status;\n#endif" a2dp_source "${a2dp_source}")
