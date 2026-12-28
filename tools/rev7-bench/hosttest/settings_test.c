// host test for settings.c: the record older firmware reads, and the fields
// added beside it (the management api's switch and key)
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "fake_sdk.h"
#include "flash_map.h"
#include "profiles.h"
#include "settings.h"

uint8_t fake_flash[FAKE_FLASH_SIZE];
uint64_t fake_now_us = 1000000;
static int erases;
void flash_range_erase(uint32_t off, size_t len) { assert(off % 4096 == 0 && len % 4096 == 0); memset(fake_flash + off, 0xff, len); erases++; }
void flash_range_program(uint32_t off, uint8_t const *data, size_t len)
{
    assert(off % 256 == 0 && len % 256 == 0);
    for (size_t i = 0; i < len; i++) fake_flash[off + i] &= data[i];
}
int flash_safe_execute(void (*fn)(void *), void *param, uint32_t t) { (void)t; fn(param); return PICO_OK; }
void profiles_follow_mode(settings_t *next, settings_t const *stored) { (void)next; (void)stored; }

// what firmware up to 0.11.0 wrote and reads: 16 bytes of head, 224 of
// settings, a crc32 over those 240
typedef struct { uint32_t magic, schema, length, sequence; uint8_t values[224]; uint32_t crc; } old_record_t;

static uint32_t crc32_of(uint8_t const *b, size_t n)
{
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < n; i++) {
        crc ^= b[i];
        for (unsigned bit = 0; bit < 8; bit++) crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0);
    }
    return ~crc;
}

static uint8_t *bank(unsigned n) { return fake_flash + FLASH_MAP_SETTINGS_OFFSET + n * 4096u; }

// as old firmware decides: is there a record it takes in this bank?
static bool old_reads(unsigned n, old_record_t *out)
{
    memcpy(out, bank(n), sizeof(*out));
    return out->magic == 0x53484141u && out->schema == 1 && out->length == 224
        && out->crc == crc32_of((uint8_t const *)out, 240);
}

int main(void)
{
    settings_t s;
    old_record_t old;

    assert(sizeof(old_record_t) == 244 && offsetof(settings_t, net_manage) == 224);
    memset(fake_flash, 0xff, sizeof(fake_flash));

    // nothing stored: the defaults, management off and no key
    settings_init();
    assert(!strcmp(settings_source(), "defaults"));
    assert(!settings_get()->net_manage && !settings_get()->api_key[0] && settings_get()->ota_needs_boot == 1);

    // the key's shape
    assert(settings_api_key_ok("") && settings_api_key_ok("abcdefgh23456789"));
    assert(!settings_api_key_ok("abcdefgh2345678") && !settings_api_key_ok("abcdefgh234567890"));
    assert(!settings_api_key_ok("abcdefgh2345678!") && !settings_api_key_ok("Abcdefgh23456789") && !settings_api_key_ok("abcdefgh23456781"));
    s = *settings_get();
    strcpy(s.api_key, "short");
    assert(!settings_valid(&s) && !settings_save(&s));

    // stored and read back, the added fields with the rest
    s = *settings_get();
    s.mode = SETTINGS_MODE_C64; s.net_manage = 1; s.pad_autofire = SETTINGS_PAD_AUTOFIRE_20;
    strcpy(s.api_key, "abcdefgh23456789"); strcpy(s.device_name, "ninepint"); strcpy(s.wifi_ssid, "42");
    erases = 0;
    assert(settings_save(&s) && erases == 1);
    assert(!memcmp(settings_get(), &s, sizeof(s)));
    settings_init();
    assert(!strcmp(settings_source(), "flash") && !memcmp(settings_get(), &s, sizeof(s)));
    printf("  ok stored and read back, %zu bytes of settings\n", sizeof(s));

    // the same again: no flash wear
    assert(settings_save(&s) && erases == 1);
    // only an added field changed: stored, and in the other bank
    s.net_manage = 0;
    assert(settings_save(&s) && erases == 2);
    settings_init();
    assert(!settings_get()->net_manage && !strcmp(settings_get()->api_key, "abcdefgh23456789"));
    s.net_manage = 1;
    assert(settings_save(&s) && erases == 3);

    // older firmware finds its record in what was written, and its settings in it
    assert(old_reads(0, &old) && old_reads(1, &old));
    memcpy(&old, bank(0), sizeof(old));
    {
        old_record_t other;
        memcpy(&other, bank(1), sizeof(other));
        if ((int32_t)(other.sequence - old.sequence) > 0) old = other;
    }
    assert(old.values[offsetof(settings_t, mode)] == SETTINGS_MODE_C64);
    assert(!strcmp((char *)old.values + offsetof(settings_t, device_name), "ninepint"));
    assert(!strcmp((char *)old.values + offsetof(settings_t, wifi_ssid), "42"));
    printf("  ok older firmware reads what this one wrote\n");

    // and this firmware reads what older firmware wrote: its page, the next one erased.
    // management is off and keyless then, the rest as it was
    {
        unsigned newest = (((old_record_t *)bank(0))->sequence == old.sequence) ? 0 : 1;
        unsigned target = newest ? 0 : 1;
        uint8_t page[256];

        old.sequence++;
        old.values[offsetof(settings_t, mode)] = SETTINGS_MODE_USB;
        old.crc = crc32_of((uint8_t const *)&old, 240);
        memset(page, 0xff, sizeof(page));
        memcpy(page, &old, sizeof(old));
        flash_range_erase(FLASH_MAP_SETTINGS_OFFSET + target * 4096u, 4096);
        flash_range_program(FLASH_MAP_SETTINGS_OFFSET + target * 4096u, page, 256);
    }
    settings_init();
    assert(!strcmp(settings_source(), "flash") && settings_get()->mode == SETTINGS_MODE_USB);
    assert(!strcmp(settings_get()->device_name, "ninepint") && !strcmp(settings_get()->wifi_ssid, "42"));
    assert(!settings_get()->net_manage && !settings_get()->api_key[0]);
    assert(settings_get()->pad_autofire == SETTINGS_PAD_AUTOFIRE_20);
    printf("  ok reads what older firmware wrote: management off, no key\n");

    // added fields that are damaged or stale do not take the settings with them
    s = *settings_get();
    s.net_manage = 1; strcpy(s.api_key, "abcdefgh23456789");
    assert(settings_save(&s));
    for (unsigned n = 0; n < 2; n++) {
        old_record_t r;
        memcpy(&r, bank(n), sizeof(r));
        if (r.magic == 0x53484141u && r.sequence == old.sequence + 1u)
            bank(n)[256 + 14] ^= 0x01;      // a bit of the key
    }
    settings_init();
    assert(!strcmp(settings_source(), "flash") && settings_get()->mode == SETTINGS_MODE_USB);
    assert(!settings_get()->net_manage && !settings_get()->api_key[0]);
    printf("  ok damaged added fields: defaults for them, the rest kept\n");

    printf("settings: all passed\n");
    return 0;
}
