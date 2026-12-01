#include "stm32_crc_mock.h"

#include <string.h>

fake_rcc_t fake_rcc;
fake_crc_t fake_crc;

void fake_crc_power_on_reset(void)
{
    memset(&fake_crc, 0, sizeof(fake_crc));
    memset((void *)&fake_rcc, 0, sizeof(fake_rcc));
    fake_crc.reg = 0xFFFFFFFFu;
    fake_crc.init = 0xFFFFFFFFu;
    fake_crc.pol = 0x04C11DB7u;
}

uint32_t fake_crc_rbit(uint32_t value)
{
    uint32_t out = 0u;
    for (unsigned i = 0; i < 32u; ++i) {
        out = (out << 1u) | (value & 1u);
        value >>= 1u;
    }
    return out;
}

static unsigned poly_bits(void)
{
    switch ((fake_crc.cr & CRC_CR_POLYSIZE) >> 3u) {
    case 0u: return 32u;
    case 1u: return 16u;
    case 2u: return 8u;
    default: return 7u;
    }
}

static uint32_t poly_mask(unsigned bits)
{
    return bits == 32u ? 0xFFFFFFFFu : ((1u << bits) - 1u);
}

static void access(void)
{
    if (!FAKE_CRC_CLOCK_ON()) fake_crc.errors_no_clock++;
    if (fake_crc.require_lock && fake_crc.lock_depth == 0u) fake_crc.errors_unlocked++;
}

static uint32_t reverse_bits(uint32_t value, unsigned bits)
{
    return fake_crc_rbit(value) >> (32u - bits);
}

/* REV_IN applied to a write of `width` bits. */
static uint32_t reverse_input(uint32_t value, unsigned width)
{
    unsigned mode = (fake_crc.cr & CRC_CR_REV_IN) >> 5u;
    unsigned unit = mode == 0u ? 0u : (mode == 1u ? 8u : (mode == 2u ? 16u : 32u));
    if (unit == 0u) return value;
    if (unit > width) {
        fake_crc.errors_undocumented++;
        unit = width;
    }
    uint32_t out = 0u;
    for (unsigned shift = 0; shift < width; shift += unit) {
        uint32_t part = (value >> shift) & poly_mask(unit);
        out |= reverse_bits(part, unit) << shift;
    }
    return out;
}

void fake_crc_dr_write(uint32_t value, unsigned width)
{
    access();
    if (width == 8u) fake_crc.writes8++;
    else if (width == 16u) fake_crc.writes16++;
    else fake_crc.writes32++;
    value &= poly_mask(width);
    value = reverse_input(value, width);
    unsigned bits = poly_bits();
    uint32_t mask = poly_mask(bits);
    uint32_t top = 1u << (bits - 1u);
    uint32_t reg = fake_crc.reg & mask;
    for (unsigned i = width; i-- > 0u;) {
        uint32_t in = (value >> i) & 1u;
        uint32_t feedback = ((reg & top) != 0u) ^ in;
        reg = (reg << 1u) & mask;
        if (feedback) reg ^= fake_crc.pol & mask;
    }
    fake_crc.reg = reg;
}

uint32_t fake_crc_dr_read(void)
{
    access();
    unsigned bits = poly_bits();
    uint32_t reg = fake_crc.reg & poly_mask(bits);
    if ((fake_crc.cr & CRC_CR_REV_OUT) != 0u) reg = reverse_bits(reg, bits);
    return reg ^ fake_crc.fault_xor;
}

uint32_t fake_crc_cr_read(void)
{
    access();
    return fake_crc.cr;
}

void fake_crc_cr_write(uint32_t value)
{
    access();
    fake_crc.cr = value & (CRC_CR_POLYSIZE | CRC_CR_REV_IN | CRC_CR_REV_OUT);
    if ((value & CRC_CR_RESET) != 0u) {
        fake_crc.resets++;
        fake_crc.reg = fake_crc.init & poly_mask(poly_bits());
    }
}

uint32_t fake_crc_init_read(void)
{
    access();
    return fake_crc.init;
}

void fake_crc_init_write(uint32_t value)
{
    access();
    fake_crc.init = value;
}

uint32_t fake_crc_pol_read(void)
{
    access();
    return fake_crc.pol;
}

void fake_crc_pol_write(uint32_t value)
{
    access();
    fake_crc.pol = value;
}

uint32_t __get_PRIMASK(void)
{
    return fake_crc.primask ? 1u : 0u;
}

void __set_PRIMASK(uint32_t value)
{
    fake_crc.primask = (value & 1u) != 0u;
    if (fake_crc.lock_depth != 0u) fake_crc.lock_depth--;
}

void __disable_irq(void)
{
    fake_crc.primask = true;
    fake_crc.lock_depth++;
    fake_crc.locks++;
}
