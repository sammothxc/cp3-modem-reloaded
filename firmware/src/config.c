// Settings in the last 4 KB flash sector.
//
// Saving erases flash, which stops XIP. Core 1 keeps serving the slot bus during
// that time because it runs only from RAM (see bus.c); core 0 has its interrupts
// off for the ~50 ms the erase/program takes.
#include <stddef.h>
#include <string.h>

#include "hardware/flash.h"
#include "hardware/sync.h"
#include "modem.h"
#include "pico/stdlib.h"

#define CFG_OFFSET (PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE)
#define CFG_BYTES (((sizeof(modem_cfg_t) + FLASH_PAGE_SIZE - 1) / FLASH_PAGE_SIZE) * FLASH_PAGE_SIZE)

static uint32_t crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & -(c & 1));
    }
    return ~c;
}

void config_load(modem_cfg_t *c) {
    const modem_cfg_t *f = (const modem_cfg_t *)(XIP_BASE + CFG_OFFSET);
    if (f->magic == MODEM_CFG_MAGIC && f->version == MODEM_CFG_VERSION && f->size == sizeof *f &&
        f->crc == crc32((const uint8_t *)f, offsetof(modem_cfg_t, crc))) {
        memcpy(c, f, sizeof *c);
        return;
    }
    modem_defaults(c);
}

void hal_save_config(const modem_cfg_t *c) {
    static uint8_t page[CFG_BYTES] __attribute__((aligned(4)));
    memset(page, 0xFF, sizeof page);
    memcpy(page, c, sizeof *c);
    modem_cfg_t *p = (modem_cfg_t *)page;
    p->crc = crc32(page, offsetof(modem_cfg_t, crc));
    uint32_t ints = save_and_disable_interrupts();
    flash_range_erase(CFG_OFFSET, FLASH_SECTOR_SIZE);
    flash_range_program(CFG_OFFSET, page, sizeof page);
    restore_interrupts(ints);
}
