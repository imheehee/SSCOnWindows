/*
 * File-backed link key database for BTstack
 *
 * Each controller has its own Windows DPAPI-protected store.
 * A legacy unscoped text store is migrated once after a successful write.
 *
 * SPDX-License-Identifier: MIT
 */

#include "btstack_link_key_db_file.h"
#include "btstack_util.h"
#include "btstack_debug.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <wincrypt.h>
#endif

#define MAX_LINK_KEYS 32
#define ADDR_STR_LEN 18 /* "XX-XX-XX-XX-XX-XX\0" */
#define KEY_HEX_LEN 32  /* 16 bytes * 2 hex chars */
#define LINE_BUF_LEN 64 /* addr(17) + space(1) + key(32) + space(1) + type(1) + NL(1) + pad */

static char db_dir[260];
static char db_filepath[320];
static bd_addr_t local_address;
static int local_ready;
static int write_blocked;

typedef struct {
    bd_addr_t addr;
    link_key_t key;
    link_key_type_t type;
    int used;
} link_key_entry_t;

static link_key_entry_t entries[MAX_LINK_KEYS];
static int num_entries = 0;

static char *addr_to_dash_str(const bd_addr_t addr) {
    return bd_addr_to_str_with_delimiter(addr, '-');
}

static int parse_hex_byte(const char *s) {
    unsigned int val = 0;
    if (sscanf(s, "%2x", &val) != 1) return -1;
    return (int)val;
}

/* Load all entries from the file into the in-memory cache */
static void load_legacy(const char *path) {
    FILE *f = NULL;
    num_entries = 0;

#ifdef _MSC_VER
    fopen_s(&f, path, "r");
#else
    f = fopen(path, "r");
#endif
    if (!f) return;

    char line[128];
    while (fgets(line, sizeof(line), f) && num_entries < MAX_LINK_KEYS) {
        /* Skip comment lines */
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;

        /* Parse: "XX-XX-XX-XX-XX-XX XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX T" */
        bd_addr_t addr;
        if (sscanf_bd_addr(&line[0], addr) == 0) continue;

        /* Link key starts at offset 18 (17 chars for addr + 1 space) */
        if (strlen(line) < 18 + KEY_HEX_LEN + 2) continue;
        const char *key_str = &line[18];

        link_key_t key;
        int i;
        int valid = 1;
        for (i = 0; i < 16; i++) {
            int b = parse_hex_byte(&key_str[i * 2]);
            if (b < 0) {
                valid = 0;
                break;
            }
            key[i] = (uint8_t)b;
        }
        if (!valid) continue;

        /* Type digit after key + space */
        int type_val = 0;
        if (sscanf(&key_str[KEY_HEX_LEN + 1], "%d", &type_val) != 1 || type_val < 0 || type_val > 8) continue;

        memcpy(entries[num_entries].addr, addr, 6);
        memcpy(entries[num_entries].key, key, 16);
        entries[num_entries].type = (link_key_type_t)type_val;
        entries[num_entries].used = 1;
        num_entries++;
    }
    fclose(f);
}

enum { record_size = 6 + 16 + 1 };

static int save_to_file(void) {
    if (!local_ready || write_blocked) return 0;
#ifdef _WIN32
    uint8_t plain[4 + MAX_LINK_KEYS * record_size] = {'S', 'S', 'K', 1};
    for (int i = 0; i < num_entries; ++i) {
        uint8_t *row = plain + 4 + i * record_size;
        memcpy(row, entries[i].addr, 6);
        memcpy(row + 6, entries[i].key, 16);
        row[22] = (uint8_t)entries[i].type;
    }
    DATA_BLOB input = {(DWORD)(4 + num_entries * record_size), plain};
    DATA_BLOB entropy = {6, local_address};
    DATA_BLOB encrypted = {0};
    if (!CryptProtectData(&input, L"SSCOnWindows Bluetooth bonds", &entropy, NULL, NULL,
                          CRYPTPROTECT_UI_FORBIDDEN, &encrypted)) {
        SecureZeroMemory(plain, sizeof(plain));
        log_error("Bluetooth bond store: DPAPI protection failed");
        return 0;
    }
    SecureZeroMemory(plain, sizeof(plain));
    char temp[330];
    snprintf(temp, sizeof(temp), "%s.tmp", db_filepath);
    FILE *f = fopen(temp, "wb");
    int ok = 0;
    if (f) {
        ok = fwrite(encrypted.pbData, 1, encrypted.cbData, f) == encrypted.cbData;
        if (fclose(f) != 0) ok = 0;
    }
    LocalFree(encrypted.pbData);
    if (ok) ok = MoveFileExA(temp, db_filepath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) {
        DeleteFileA(temp);
        log_error("Bluetooth bond store: protected write failed");
    }
    return ok;
#else
    return 0;
#endif
}

#ifdef _WIN32
static int load_protected(void) {
    FILE *f = fopen(db_filepath, "rb");
    if (!f) return 0;
    uint8_t ciphertext[4096];
    const size_t count = fread(ciphertext, 1, sizeof(ciphertext), f);
    const int complete = feof(f);
    fclose(f);
    DATA_BLOB input = {(DWORD)count, ciphertext};
    DATA_BLOB entropy = {6, local_address};
    DATA_BLOB plain = {0};
    int ok = complete && count && CryptUnprotectData(&input, NULL, &entropy, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &plain);
    if (ok) {
        ok = plain.cbData >= 4 && memcmp(plain.pbData, "SSK\1", 4) == 0 &&
             (plain.cbData - 4) % record_size == 0 && (plain.cbData - 4) / record_size <= MAX_LINK_KEYS;
        if (ok) {
            for (DWORD offset = 4; offset < plain.cbData; offset += record_size) {
                const uint8_t *row = plain.pbData + offset;
                if (row[22] > 8) continue;
                link_key_entry_t *entry = &entries[num_entries++];
                memcpy(entry->addr, row, 6);
                memcpy(entry->key, row + 6, 16);
                entry->type = (link_key_type_t)row[22];
                entry->used = 1;
            }
        }
        SecureZeroMemory(plain.pbData, plain.cbData);
        LocalFree(plain.pbData);
    }
    return ok;
}
#endif

/* Find entry index for addr, or -1 */
static int find_entry(const bd_addr_t addr) {
    int i;
    for (i = 0; i < num_entries; i++) {
        if (entries[i].used && memcmp(entries[i].addr, addr, 6) == 0)
            return i;
    }
    return -1;
}

/* ---- btstack_link_key_db_t interface implementation ---- */

static void db_open(void) {
    memset(entries, 0, sizeof(entries));
    num_entries = 0;
    local_ready = 0;
    write_blocked = 0;
}

static void db_set_local_bd_addr(bd_addr_t bd_addr) {
    if (local_ready && memcmp(local_address, bd_addr, 6) == 0) return;
    db_open();
    memcpy(local_address, bd_addr, 6);
    static const bd_addr_t zero_address = {0};
    local_ready = db_dir[0] && memcmp(local_address, zero_address, 6) != 0;
    if (!local_ready) return;
    snprintf(db_filepath, sizeof(db_filepath), "%s\\link_keys-%s.dpapi", db_dir, addr_to_dash_str(bd_addr));
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesA(db_filepath);
    if (attributes != INVALID_FILE_ATTRIBUTES || GetLastError() != ERROR_FILE_NOT_FOUND) {
        if (!load_protected()) {
            write_blocked = 1;
            log_error("Bluetooth bond store: protected file unreadable; original preserved");
        }
    } else {
        char legacy[300];
        snprintf(legacy, sizeof(legacy), "%s\\link_keys.txt", db_dir);
        load_legacy(legacy);
        if (num_entries && save_to_file()) {
            if (!DeleteFileA(legacy))
                log_error("Bluetooth bond store: migrated, but legacy file could not be removed");
        }
    }
    log_info("Bluetooth bond store: controller=%s keys=%d", addr_to_dash_str(bd_addr), num_entries);
#endif
}

static void db_close(void) {
    db_open();
}

static int db_get_link_key(bd_addr_t bd_addr, link_key_t link_key, link_key_type_t *type) {
    int idx = find_entry(bd_addr);
    if (idx < 0) {
        log_info("Bluetooth bond store: no saved key for %s", addr_to_dash_str(bd_addr));
        return 0;
    }

    memcpy(link_key, entries[idx].key, 16);
    *type = entries[idx].type;
    log_info("btstack_link_key_db_file: found link key for %s", addr_to_dash_str(bd_addr));
    return 1;
}

static void db_put_link_key(bd_addr_t bd_addr, link_key_t link_key, link_key_type_t type) {
    int idx = find_entry(bd_addr);
    if (idx < 0) {
        /* Add new entry */
        if (num_entries >= MAX_LINK_KEYS) {
            log_error("Bluetooth bond store: capacity reached; existing bonds preserved");
            return;
        }
        idx = num_entries++;
    }

    memcpy(entries[idx].addr, bd_addr, 6);
    memcpy(entries[idx].key, link_key, 16);
    entries[idx].type = type;
    entries[idx].used = 1;

    const int saved = save_to_file();
    log_info("Bluetooth bond store: key received; persisted=%d", saved);
}

static void db_delete_link_key(bd_addr_t bd_addr) {
    (void)bd_addr;
    log_info("Bluetooth bond store: retained saved key after stack invalidation request");
}

/* ---- Iterator ---- */

typedef struct {
    int index;
} file_iterator_t;

static int db_iterator_init(btstack_link_key_iterator_t *it) {
    file_iterator_t *ctx = (file_iterator_t *)malloc(sizeof(file_iterator_t));
    if (!ctx) return 0;
    ctx->index = 0;
    it->context = ctx;
    return 1;
}

static int db_iterator_get_next(btstack_link_key_iterator_t *it, bd_addr_t bd_addr,
                                link_key_t link_key, link_key_type_t *type) {
    file_iterator_t *ctx = (file_iterator_t *)it->context;
    while (ctx->index < num_entries) {
        int i = ctx->index++;
        if (!entries[i].used) continue;
        memcpy(bd_addr, entries[i].addr, 6);
        memcpy(link_key, entries[i].key, 16);
        *type = entries[i].type;
        return 1;
    }
    return 0;
}

static void db_iterator_done(btstack_link_key_iterator_t *it) {
    free(it->context);
    it->context = NULL;
}

/* ---- Singleton ---- */

static const btstack_link_key_db_t btstack_link_key_db_file = {
    &db_open,
    &db_set_local_bd_addr,
    &db_close,
    &db_get_link_key,
    &db_put_link_key,
    &db_delete_link_key,
    &db_iterator_init,
    &db_iterator_get_next,
    &db_iterator_done,
};

void btstack_link_key_db_file_set_path(const char *dir_path) {
    strncpy(db_dir, dir_path, sizeof(db_dir) - 1);
    db_dir[sizeof(db_dir) - 1] = '\0';
}

const btstack_link_key_db_t *btstack_link_key_db_file_instance(void) {
    return &btstack_link_key_db_file;
}
