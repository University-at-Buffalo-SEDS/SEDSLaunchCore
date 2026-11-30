/*
 * HyperRAM configuration and memory test over the hb_port_* hooks.
 * Upstreamed from H7-Prototype Bootloader/hyperbus.c (hb_ram_configure,
 * ram_memtest); sequence and patterns are unchanged. Bootloader only.
 */
#include "launchcore/drivers/hyperbus.h"

#include <stddef.h>

hb_ram_info_t g_hb_ram;

#define WORD(x) ((uint32_t)(x) * 2u)

static const hb_ram_params_t s_default_ram_params = HB_RAM_PARAMS_IS66WVH64M8;

void hb_ram_enter_mmap(void)
{
    hb_port_ram_enter_mmap();
}

/* Offsets spread over a 64 MiB part; ones that do not fit a smaller part are
 * skipped. Every probe is written before any is read back, so an address
 * line that is stuck or unconnected (aliasing) overwrites an earlier probe. */
static const uint32_t s_probes[] = {
    0x00000000u, 0x00000400u, 0x00100000u, 0x01000000u,
    0x02000000u, 0x03FFF000u, 0x00012340u, 0x02ABCDE0u,
};

#define PATTERN 0xA5A55A5Au
#define LANE_BASE 0x200u
#define LANE_BYTES 64u

static bool probe_fits(uint32_t probe, uint32_t size)
{
    return size >= 16u && probe <= size - 16u;
}

bool hb_ram_memtest(uint32_t size_bytes)
{
    const unsigned n = (unsigned)(sizeof(s_probes) / sizeof(s_probes[0]));
    for (unsigned i = 0; i < n; ++i) {
        const uint32_t o = s_probes[i];
        if (!probe_fits(o, size_bytes)) continue;
        hb_port_ram_write32(o + 0u, PATTERN ^ o);
        hb_port_ram_write32(o + 4u, ~(PATTERN ^ o));
        hb_port_ram_write32(o + 8u, o);
        hb_port_ram_write32(o + 12u, 0x01234567u);
    }
    hb_port_ram_barrier();
    for (unsigned i = 0; i < n; ++i) {
        const uint32_t o = s_probes[i];
        if (!probe_fits(o, size_bytes)) continue;
        if (hb_port_ram_read32(o + 0u) != (PATTERN ^ o) ||
            hb_port_ram_read32(o + 4u) != ~(PATTERN ^ o) || hb_port_ram_read32(o + 8u) != o ||
            hb_port_ram_read32(o + 12u) != 0x01234567u)
            return false;
    }
    /* Byte/halfword lanes. */
    if (size_bytes < LANE_BASE + LANE_BYTES) return false;
    for (unsigned i = 0; i < LANE_BYTES; ++i)
        hb_port_ram_write8(LANE_BASE + i, (uint8_t)(i * 37u + 11u));
    for (unsigned i = 0; i < LANE_BYTES; ++i)
        if (hb_port_ram_read8(LANE_BASE + i) != (uint8_t)(i * 37u + 11u)) return false;
    return true;
}

hb_status_t hb_ram_configure(const hb_ram_params_t *params)
{
    const hb_ram_params_t *p = params != NULL ? params : &s_default_ram_params;
    g_hb_ram.ok = false;
    for (unsigned o = 0; o < 2u; ++o) {
        const uint8_t lo = (uint8_t)((p->cmd_lo_first & 1u) ^ o);
        if ((p->cmd_orders & (lo == 0u ? HB_ORDER_LO0 : HB_ORDER_LO1)) == 0u) continue;
        uint8_t bytes[2];
        hb_encode16(bytes, p->cr0_value, lo);
        /* Register writes are zero-latency on HyperRAM. */
        const uint32_t hlcr = hb_port_ram_write_register(WORD(p->cr0_word), bytes, p->tacc, p->trwr);
        hb_ram_enter_mmap();
        if (hb_ram_memtest(p->size_bytes)) {
            g_hb_ram.ok = true;
            g_hb_ram.cmd_lo_index = lo;
            g_hb_ram.cr0 = p->cr0_value;
            g_hb_ram.hlcr = hlcr;
            return HB_OK;
        }
    }
    return HB_ERR_VERIFY;
}
