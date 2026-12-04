// SPDX-License-Identifier: MIT
#include "diagnostics.h"
#include <fstream>
#include <iostream>
#include <iterator>

int main(int argc, char **argv) {
    if (argc != 2) return 1;
    const std::filesystem::path zip = argv[1];
    using namespace diagnostic;
    set_level(Level::Info);
    session(9, "02:00:00:00:00:09", "Test earbuds", "automatic");
    event(Severity::Debug, "btstack", "configured", "peer=02:00:00:00:00:09 AAC 48000");
    event(Severity::Trace, "btstack", "raw", "trace-disabled-marker");
    set_level(Level::Protocol);
    event(Severity::Trace, "btstack", "raw", "trace-enabled-marker");
    state(9, 1, 2, "status.connecting_device", false);
    state(9, 2, 3, "error.avdtp_released", true);
    event(Severity::Info, "btstack", "cleanup", "channels released");
    session(10, "02:00:00:00:00:10", "Second earbuds", "manual");
    if (!save_zip(zip, Scope::Failure, false, "{}")) return 1;
    std::ifstream input(zip, std::ios::binary);
    const std::string archive{std::istreambuf_iterator<char>(input), {}};
    input.close();
    std::filesystem::remove(zip);
    const auto has = [&](std::string_view text) { return archive.find(text) != std::string::npos; };
    if (archive.rfind("PK\x03\x04", 0) || !has("events.jsonl") || !has("failure-summary.txt") ||
        !has("error.avdtp_released") || !has("channels released") || !has("trace-enabled-marker") ||
        !has("peer-1") || has("Test earbuds") || has("02:00:00:00:00:09") || has("trace-disabled-marker")) {
        std::cerr << "Diagnostic ZIP lost failure context or did not anonymize the peer\n";
        return 1;
    }
    return 0;
}
