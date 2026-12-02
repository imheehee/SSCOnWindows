// SPDX-License-Identifier: MIT
#include "btstack_link_key_db_file.h"
#include <windows.h>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>

int main() {
    char temporary[MAX_PATH]{};
    char path[MAX_PATH]{};
    if (!GetTempPathA(MAX_PATH, temporary) || !GetTempFileNameA(temporary, "ssb", 0, path) ||
        !DeleteFileA(path) || !CreateDirectoryA(path, nullptr)) return 1;
    const auto directory = std::filesystem::path(path);
    const auto expect = [&](bool result, const char *check) {
        if (!result) std::cerr << check << '\n';
        return result;
    };
    btstack_link_key_db_file_set_path(path);
    const auto *db = btstack_link_key_db_file_instance();
    bd_addr_t first{2, 0, 0, 0, 0, 1}, second{2, 0, 0, 0, 0, 2}, peer{2, 0, 0, 0, 0, 3};
    link_key_t actual{};
    link_key_type_t type{};
    const auto legacy = directory / "link_keys.txt";
    {
        std::ofstream old(legacy);
        old << "02-00-00-00-00-03 000102030405060708090a0b0c0d0e0f 4\n";
    }
    db->open();
    db->set_local_bd_addr(first);
    bool ok = expect(db->get_link_key(peer, actual, &type) && type == 4 && actual[15] == 15, "migrate legacy key");
    ok &= expect(!std::filesystem::exists(legacy), "remove duplicate plaintext after successful DPAPI write");
    db->delete_link_key(peer);
    db->close();
    db->open();
    db->set_local_bd_addr(second);
    ok &= expect(!db->get_link_key(peer, actual, &type), "isolate second controller");
    db->set_local_bd_addr(first);
    ok &= expect(db->get_link_key(peer, actual, &type) && type == 4 && actual[15] == 15, "restore first controller");
    std::array<uint8_t, 16> rotated{};
    rotated[15] = 42;
    db->put_link_key(peer, rotated.data(), type);
    db->close();

    db->open();
    db->set_local_bd_addr(first);
    ok &= expect(db->get_link_key(peer, actual, &type) && actual[15] == 42, "restore updated bond");
    db->close();
    const auto protected_file = directory / "link_keys-02-00-00-00-00-01.dpapi";
    {
        std::ofstream invalid(protected_file, std::ios::binary);
        invalid << "invalid";
    }
    db->open();
    db->set_local_bd_addr(first);
    ok &= expect(!db->get_link_key(peer, actual, &type), "reject corrupted protected store");
    db->put_link_key(peer, rotated.data(), type);
    db->close();
    ok &= expect(std::filesystem::file_size(protected_file) == 7, "preserve unreadable store");
    std::filesystem::remove_all(directory);
    return ok ? 0 : 1;
}
