/*
 * HyperFlash command set and protocol probe over the hb_port_* hooks.
 * Upstreamed from H7-Prototype Bootloader/hyperbus.c; the transaction
 * sequences are unchanged. See launchcore/drivers/hyperbus.h for the
 * HB_FASTCODE rules: nothing here may call code that lives in HyperFlash.
 */
#include "launchcore/drivers/hyperbus.h"

#include <stddef.h>

hb_flash_info_t g_hb_flash;

#define WORD(x) ((uint32_t)(x) * 2u) /* HyperBus word address -> byte address */

static const hb_flash_params_t s_default_flash_params = HB_FLASH_PARAMS_S26HL512T;

HB_FASTCODE uint32_t hb_us_to_cycles(uint32_t us)
{
    const uint64_t c = (uint64_t)us * hb_port_cycles_per_us();
    return c > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)c;
}

void hb_cycle_counter_init(void)
{
    hb_port_cycle_counter_init();
}

HB_FASTCODE static void flash_cmd_word(uint32_t word_addr, uint16_t value)
{
    uint8_t bytes[2];
    hb_encode16(bytes, value, g_hb_flash.cmd_lo_index);
    hb_port_flash_write(WORD(word_addr), bytes, 2u);
}

HB_FASTCODE static void flash_unlock(void)
{
    flash_cmd_word(0x555u, 0x00AAu);
    flash_cmd_word(0x2AAu, 0x0055u);
}

HB_FASTCODE static uint16_t flash_read_word(uint32_t word_addr)
{
    uint8_t b[2];
    hb_port_flash_read(WORD(word_addr), b, 2u);
    return hb_decode16(b, g_hb_flash.read_lo_index);
}

HB_FASTCODE bool hb_flash_is_mmap(void)
{
    return hb_port_flash_is_mmap();
}

HB_FASTCODE void hb_flash_exit_mmap(void)
{
    hb_port_flash_exit_mmap();
}

HB_FASTCODE void hb_flash_enter_mmap(void)
{
    hb_port_flash_enter_mmap();
}

HB_FASTCODE uint16_t hb_flash_read_status(void)
{
    flash_cmd_word(0x555u, 0x0070u);
    return flash_read_word(0u);
}

HB_FASTCODE void hb_flash_clear_status(void)
{
    flash_cmd_word(0x555u, 0x0071u);
}

HB_FASTCODE void hb_flash_reset_asm(void)
{
    /* Exit any address-space overlay / reset a write-buffer abort. */
    flash_unlock();
    flash_cmd_word(0u, 0x00F0u);
    flash_cmd_word(0u, 0x00F0u);
}

HB_FASTCODE hb_status_t hb_flash_wait_ready(uint32_t timeout_cycles, uint16_t *status_out)
{
    const uint32_t start = hb_port_cycles();
    uint16_t sr;
    for (;;) {
        sr = hb_flash_read_status();
        if ((sr & HB_SR_DRB) != 0u) break;
        if (timeout_cycles != 0u && hb_port_cycles() - start > timeout_cycles) {
            if (status_out) *status_out = sr;
            return HB_ERR_TIMEOUT;
        }
    }
    if (status_out) *status_out = sr;
    if ((sr & HB_SR_SLSB) != 0u) return HB_ERR_LOCKED;
    if ((sr & HB_SR_ESB) != 0u) return HB_ERR_ERASE;
    if ((sr & (HB_SR_PSB | HB_SR_WBASB)) != 0u) return HB_ERR_PROGRAM;
    return HB_OK;
}

HB_FASTCODE void hb_flash_erase_start(uint32_t byte_offset)
{
    flash_unlock();
    flash_cmd_word(0x555u, 0x0080u);
    flash_unlock();
    flash_cmd_word(byte_offset / 2u, 0x0030u);
}

HB_FASTCODE void hb_flash_erase_suspend(void)
{
    flash_cmd_word(0u, 0x00B0u);
}

HB_FASTCODE void hb_flash_erase_resume(void)
{
    flash_cmd_word(0u, 0x0030u);
}

HB_FASTCODE hb_status_t hb_flash_program_page(uint32_t byte_offset, const uint8_t *data,
                                              uint32_t len)
{
    if (!hb_page_range_ok(byte_offset, len, g_hb_flash.params.page_bytes)) return HB_ERR_ARG;
    const uint32_t words = len / 2u;
    const uint32_t sector_word = byte_offset / 2u;
    flash_unlock();
    flash_cmd_word(sector_word, 0x0025u);
    flash_cmd_word(sector_word, (uint16_t)(words - 1u));
    for (uint32_t w = 0; w < words; ++w) {
        /* Array data keeps memory byte order (matches memory-mapped reads). */
        hb_port_flash_write(byte_offset + 2u * w, &data[2u * w], 2u);
    }
    flash_cmd_word(sector_word, 0x0029u);
    uint16_t sr = 0;
    /* 512 B buffer program is ~0.6 ms typical; S26HL512T default allows 10 ms. */
    hb_status_t st = hb_flash_wait_ready(hb_us_to_cycles(g_hb_flash.params.program_timeout_us), &sr);
    if (st != HB_OK) {
        if ((sr & HB_SR_WBASB) != 0u) hb_flash_reset_asm();
        hb_flash_clear_status();
    }
    return st;
}

HB_FASTCODE void hb_flash_read_indirect(uint32_t byte_offset, uint8_t *data, uint32_t len)
{
    while (len != 0u) {
        uint32_t take = len > 256u ? 256u : len;
        hb_port_flash_read(byte_offset, data, take);
        byte_offset += take;
        data += take;
        len -= take;
    }
}

hb_status_t hb_flash_erase_sector_blocking(uint32_t byte_offset)
{
    hb_flash_exit_mmap();
    hb_flash_erase_start(byte_offset);
    uint16_t sr = 0;
    /* 256 KB sector erase is ~0.8 s typical; S26HL512T default allows 6 s. */
    hb_status_t st = hb_flash_wait_ready(hb_us_to_cycles(g_hb_flash.params.erase_timeout_us), &sr);
    if (st != HB_OK) hb_flash_clear_status();
    return st;
}

static bool flash_try_id(uint8_t cmd_lo, bool variable)
{
    const hb_flash_params_t *p = &g_hb_flash.params;
    g_hb_flash.cmd_lo_index = cmd_lo;
    g_hb_flash.variable_latency = variable;
    g_hb_flash.hlcr = hb_port_flash_set_latency(p->tacc, p->trwr, variable);

    hb_flash_reset_asm();
    flash_unlock();
    flash_cmd_word(0x555u, 0x0090u);
    uint8_t raw[6];
    hb_port_flash_read(WORD(p->id_word), raw, sizeof(raw));
    hb_flash_reset_asm();

    for (uint8_t lo = 0; lo < 2u; ++lo) {
        if ((p->read_orders & (lo == 0u ? HB_ORDER_LO0 : HB_ORDER_LO1)) == 0u) continue;
        uint16_t w[3];
        for (unsigned i = 0; i < 3u; ++i) w[i] = hb_decode16(&raw[2u * i], lo);
        if (w[0] == p->id[0] && w[1] == p->id[1] && w[2] == p->id[2]) {
            g_hb_flash.read_lo_index = lo;
            g_hb_flash.id[0] = w[0];
            g_hb_flash.id[1] = w[1];
            g_hb_flash.id[2] = w[2];
            return true;
        }
    }
    return false;
}

hb_status_t hb_flash_probe(const hb_flash_params_t *params)
{
    g_hb_flash.params = params != NULL ? *params : s_default_flash_params;
    const hb_flash_params_t *p = &g_hb_flash.params;
    g_hb_flash.probed = false;
    if (p->page_bytes == 0u || p->sector_bytes == 0u || p->ecc_unit_bytes == 0u)
        return HB_ERR_ARG;
    /* H7 order: variable latency first, command byte order cmd_lo_first first. */
    for (unsigned l = 0; l < 2u; ++l) {
        const bool variable = l == 0u;
        if ((p->latency_modes & (variable ? HB_LATENCY_VARIABLE : HB_LATENCY_FIXED)) == 0u)
            continue;
        for (unsigned o = 0; o < 2u; ++o) {
            const uint8_t lo = (uint8_t)((p->cmd_lo_first & 1u) ^ o);
            if ((p->cmd_orders & (lo == 0u ? HB_ORDER_LO0 : HB_ORDER_LO1)) == 0u) continue;
            if (flash_try_id(lo, variable)) {
                g_hb_flash.probed = true;
                hb_flash_clear_status();
                return HB_OK;
            }
        }
    }
    return HB_ERR_PROBE;
}

void hb_flash_adopt(const hb_flash_params_t *params, uint8_t cmd_lo_index,
                    uint8_t read_lo_index, bool variable_latency, uint32_t hlcr)
{
    g_hb_flash.params = params != NULL ? *params : s_default_flash_params;
    g_hb_flash.cmd_lo_index = cmd_lo_index & 1u;
    g_hb_flash.read_lo_index = read_lo_index & 1u;
    g_hb_flash.variable_latency = variable_latency;
    g_hb_flash.hlcr = hlcr;
    g_hb_flash.id[0] = g_hb_flash.params.id[0];
    g_hb_flash.id[1] = g_hb_flash.params.id[1];
    g_hb_flash.id[2] = g_hb_flash.params.id[2];
    g_hb_flash.probed = true;
}
