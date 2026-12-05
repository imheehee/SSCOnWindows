# WinUSB issues one ACL write at a time. The return from WritePipe and its
# overlapped completion describe different failure cases.
set(acl_out "static void usb_process_acl_out(btstack_data_source_t *ds, btstack_data_source_callback_type_t callback_type){")
set(acl_send "static int usb_send_acl_packet(uint8_t *packet, int size){")
string(FIND "${winusb_source}" "${acl_send}" acl_send_offset)
string(FIND "${winusb_source}" "${acl_out}" acl_out_offset)
if(acl_send_offset EQUAL -1 OR acl_out_offset EQUAL -1)
    message(FATAL_ERROR "Recheck pinned BTstack WinUSB ACL handlers")
endif()
string(SUBSTRING "${winusb_source}" 0 ${acl_send_offset} winusb_before_acl_send)
string(SUBSTRING "${winusb_source}" ${acl_send_offset} -1 winusb_after_acl_send)
string(REPLACE "${acl_send}" [=[
static int usb_send_acl_packet(uint8_t *packet, int size){
    ssc_usb_acl_size = (DWORD) size;
    if (!ssc_usb_acl_qpc_frequency.QuadPart) QueryPerformanceFrequency(&ssc_usb_acl_qpc_frequency);
    QueryPerformanceCounter(&ssc_usb_acl_submit_tick);
    ResetEvent(usb_overlapped_acl_out.hEvent);
]=] winusb_after_acl_send "${winusb_after_acl_send}")
string(REPLACE "exit_on_error:\n\tlog_error(\"winusb: last error %lu\", GetLastError());\n\treturn -1;" [=[
exit_on_error:
    ssc_usb_acl_stats.submit_failures++;
    ssc_usb_acl_stats.last_error = GetLastError();
    usb_acl_out_active = 0;
    log_error("WinUSB ACL submit error %lu", ssc_usb_acl_stats.last_error);
    return -1;]=] winusb_after_acl_send "${winusb_after_acl_send}")
set(winusb_source "${winusb_before_acl_send}${winusb_after_acl_send}")
# Credits arrive on interrupt IN, independently of successful bulk OUT. The
# pinned transport used to leave its read callback disabled after a terminal
# overlapped error, or if submission failed synchronously.
set(event_submit "\tlog_error(\"usb_submit_event_in_transfer: winusb last error %lu\", GetLastError());")
set(event_read "            log_error(\"usb_process_event_in: error reading\");")
foreach(anchor IN ITEMS event_submit event_read)
    string(FIND "${winusb_source}" "${${anchor}}" event_offset)
    if(event_offset EQUAL -1)
        message(FATAL_ERROR "Recheck WinUSB HCI interrupt-IN recovery: ${anchor}")
    endif()
endforeach()
string(REPLACE "static void usb_submit_event_in_transfer(void){" [=[
static unsigned ssc_event_read_errors, ssc_event_rearm_errors;
static void usb_submit_event_in_transfer(void){
]=] winusb_source "${winusb_source}")
string(REPLACE "${event_submit}" [=[
    DWORD error = GetLastError();
    log_error("WinUSB HCI event read submission failed: %lu", error);
    ResetEvent(usb_overlapped_event_in.hEvent);
    if (WinUsb_ResetPipe(usb_interface_0_handle, event_in_addr)) {
        BOOL retried = WinUsb_ReadPipe(usb_interface_0_handle, event_in_addr, hci_event_in_buffer,
                                        sizeof(hci_event_in_buffer), NULL, &usb_overlapped_event_in);
        if (retried || GetLastError() == ERROR_IO_PENDING) {
            btstack_run_loop_enable_data_source_callbacks(&usb_data_source_event_in, DATA_SOURCE_CALLBACK_READ);
            return;
        }
    }
    ssc_event_rearm_errors++;
    log_error("WinUSB HCI event read could not be rearmed");]=] winusb_source "${winusb_source}")
string(REPLACE "${event_read}" [=[
            ssc_event_read_errors++;
            log_error("WinUSB HCI event read completion failed: %lu", err);
            ResetEvent(usb_overlapped_event_in.hEvent);
            usb_submit_event_in_transfer();]=] winusb_source "${winusb_source}")
string(REPLACE "${acl_out}" [=[
#include "winusb_acl_status.h"
static struct ssc_usb_acl_stats ssc_usb_acl_stats;
static DWORD ssc_usb_acl_size;
static LARGE_INTEGER ssc_usb_acl_submit_tick, ssc_usb_acl_qpc_frequency;

struct ssc_usb_acl_stats ssc_winusb_take_acl_stats(void){
    struct ssc_usb_acl_stats result = ssc_usb_acl_stats;
    result.event_read_errors = ssc_event_read_errors;
    result.event_rearm_errors = ssc_event_rearm_errors;
    ssc_event_read_errors = ssc_event_rearm_errors = 0;
    memset(&ssc_usb_acl_stats, 0, sizeof(ssc_usb_acl_stats));
    return result;
}

static void usb_process_acl_out(btstack_data_source_t *ds, btstack_data_source_callback_type_t callback_type){
    DWORD transferred = 0;
    BOOL ok = WinUsb_GetOverlappedResult(usb_interface_0_handle, &usb_overlapped_acl_out, &transferred, FALSE);
    DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    if (!ok && error == ERROR_IO_INCOMPLETE) return;
    if (!ok || transferred != ssc_usb_acl_size){
        // Delivery of a failed/short overlapped write is ambiguous. Reset
        // through BTstack's hardware error handling instead of minting credits.
        btstack_run_loop_disable_data_source_callbacks(ds, DATA_SOURCE_CALLBACK_WRITE);
        usb_acl_out_active = 0;
        ssc_usb_acl_stats.completion_failures++;
        ssc_usb_acl_stats.last_error = ok ? ERROR_WRITE_FAULT : error;
        uint8_t event[] = { HCI_EVENT_HARDWARE_ERROR, 1, 0xff };
        packet_handler(HCI_EVENT_PACKET, event, sizeof(event));
        return;
    }
    ssc_usb_acl_stats.completed++;
    LARGE_INTEGER completion_tick;
    if (ssc_usb_acl_qpc_frequency.QuadPart && QueryPerformanceCounter(&completion_tick)) {
        DWORD elapsed = (DWORD) ((completion_tick.QuadPart - ssc_usb_acl_submit_tick.QuadPart) *
                                  1000000 / ssc_usb_acl_qpc_frequency.QuadPart);
        if (elapsed > ssc_usb_acl_stats.max_us) ssc_usb_acl_stats.max_us = elapsed;
    }
]=] winusb_source "${winusb_source}")

# An immediate failure never submitted this HCI fragment. Restore the credit
# and release the host buffer. Never restore credits for asynchronous errors.
set(pinned_hci "${BTSTACK_ROOT}/src/hci.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${pinned_hci}")
file(READ "${pinned_hci}" hci_source)
set(acl_failure "            // no error from HCI Transport expected\n            status = ERROR_CODE_HARDWARE_FAILURE;\n            break;")
string(FIND "${hci_source}" "${acl_failure}" acl_failure_offset)
if(acl_failure_offset EQUAL -1 OR NOT winusb_source MATCHES "WinUSB ACL submit error")
    message(FATAL_ERROR "Recheck BTstack HCI/WinUSB ACL failure path")
endif()
# Patch this block in the ACL function only; ISO/SCO use different accounting.
string(FIND "${hci_source}" "static uint8_t hci_send_acl_packet_fragments(hci_connection_t *connection){" acl_function_offset)
string(FIND "${hci_source}" "// pre: caller has reserved the packet buffer" acl_function_end)
math(EXPR acl_function_length "${acl_function_end} - ${acl_function_offset}")
string(SUBSTRING "${hci_source}" ${acl_function_offset} ${acl_function_length} acl_function)
string(REPLACE "${acl_failure}" [=[
            connection->num_packets_sent--;
            hci_stack->acl_fragmentation_tx_active = 0;
            hci_stack->acl_fragmentation_pos = 0;
            hci_stack->acl_fragmentation_total_size = 0;
            hci_stack->hci_packet_buffer_reserved = false;
            return ERROR_CODE_HARDWARE_FAILURE;]=] updated_acl_function "${acl_function}")
if(acl_function STREQUAL updated_acl_function)
    message(FATAL_ERROR "BTstack ACL error rollback was not applied")
endif()
string(REPLACE "${acl_function}" "${updated_acl_function}" hci_source "${hci_source}")
# The HCI scheduler can otherwise dispatch Accept Connection Request before
# the app's Create Connection Cancel has reached its terminal HCI event.
set(acl_accept "                    log_info(\"sending hci_accept_connection_request\");")
string(FIND "${hci_source}" "${acl_accept}" acl_accept_offset)
if(acl_accept_offset EQUAL -1)
    message(FATAL_ERROR "Recheck BTstack serialized incoming ACL command")
endif()
string(PREPEND hci_source [=[
static int (*ssc_acl_accept_ready)(void);

void ssc_hci_set_acl_accept_ready(int (*ready)(void)){
    ssc_acl_accept_ready = ready;
}

]=])
string(REPLACE "${acl_accept}"
    "                    if (ssc_acl_accept_ready && !ssc_acl_accept_ready()) break;\n${acl_accept}"
    hci_source "${hci_source}")
set(generated_hci "${CMAKE_CURRENT_BINARY_DIR}/hci.c")
file(WRITE "${generated_hci}" "${hci_source}")
list(REMOVE_ITEM BTSTACK_CORE_SRC "${pinned_hci}")
list(APPEND BTSTACK_CORE_SRC "${generated_hci}")

# WaitForMultipleObjects chooses the lowest ready index. Rotate the scan so
# media timers, bulk completion, and the interrupt pipe can all make progress.
set(pinned_run_loop "${BTSTACK_ROOT}/platform/windows/btstack_run_loop_windows.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${pinned_run_loop}")
file(READ "${pinned_run_loop}" run_loop_source)
set(wait_any "            res = WaitForMultipleObjects(num_handles, &handles[0], 0, timeout_ms);")
string(FIND "${run_loop_source}" "${wait_any}" wait_offset)
if(wait_offset EQUAL -1)
    message(FATAL_ERROR "Recheck BTstack Windows run-loop wait call")
endif()
string(REPLACE "    while (run_loop_exit_requested == false)" "    HANDLE last_ready = NULL;\n    while (run_loop_exit_requested == false)" run_loop_source "${run_loop_source}")
string(REPLACE "${wait_any}" [=[
            HANDLE ordered[100];
            int start = 0;
            for (int i = 0; i < num_handles; ++i){
                if (handles[i] == last_ready){
                    start = (i + 1) % num_handles;
                    break;
                }
            }
            for (int i = 0; i < num_handles; ++i) ordered[i] = handles[(start + i) % num_handles];
            res = WaitForMultipleObjects(num_handles, ordered, FALSE, timeout_ms);
            if (res >= WAIT_OBJECT_0 && res < WAIT_OBJECT_0 + (DWORD) num_handles)
                res = WAIT_OBJECT_0 + ((res - WAIT_OBJECT_0 + start) % num_handles);
]=] run_loop_source "${run_loop_source}")
string(REPLACE "            void * triggered_handle = handles[res - WAIT_OBJECT_0];"
    "            void * triggered_handle = handles[res - WAIT_OBJECT_0];\n            last_ready = triggered_handle;"
    run_loop_source "${run_loop_source}")
set(generated_run_loop "${CMAKE_CURRENT_BINARY_DIR}/btstack_run_loop_windows.c")
file(WRITE "${generated_run_loop}" "${run_loop_source}")
list(REMOVE_ITEM BTSTACK_WINDOWS_SRC "${pinned_run_loop}")
list(APPEND BTSTACK_WINDOWS_SRC "${generated_run_loop}")
