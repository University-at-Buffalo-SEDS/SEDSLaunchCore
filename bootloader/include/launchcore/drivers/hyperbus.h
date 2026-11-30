#pragma once
/*
 * Optional HyperBus driver (HyperFlash + HyperRAM), upstreamed from the
 * H7 Prototype bootloader (Bootloader/hyperbus.c).
 *
 * Layering:
 *   bootloader/drivers/hyperbus/hyperbus_flash.c  HyperFlash command set and
 *       protocol probe (S26HL-family HyperBus transaction table). Portable C.
 *   bootloader/drivers/hyperbus/hyperbus_ram.c    HyperRAM CR0 setup and
 *       memory test. Portable C.
 *   bootloader/drivers/stm32h7/hyperbus_stm32h7.c the hb_port_* hooks below
 *       on the STM32H7 OCTOSPI (register level). Any other controller (or a
 *       host test fake) implements the same hooks.
 *
 * The driver is shared by the bootloader (runs from internal flash) and an
 * application that executes in place from the HyperFlash. Any routine that
 * runs while the flash controller is out of memory-mapped mode must not fetch
 * code from the HyperFlash: the application build defines HB_FASTCODE (e.g.
 * __attribute__((section(".itcm_text"), noinline))) so every HB_FASTCODE
 * routine and every hb_port_* hook it reaches is placed in ITCM, and calls
 * them with interrupts masked. Everything reachable from an HB_FASTCODE
 * function is itself HB_FASTCODE or a static inline; no libc, no HAL, no
 * function pointers, and the device parameters live in g_hb_flash (RAM).
 *
 * Command set (S26HL512T datasheet 002-23658, HyperBus transaction table):
 *   word program  555h<-AAh 2AAh<-55h 555h<-A0h  addr<-data
 *   write buffer  555h<-AAh 2AAh<-55h  SA<-25h  SA<-(words-1)  data...  SA<-29h
 *   sector erase  555h<-AAh 2AAh<-55h 555h<-80h 555h<-AAh 2AAh<-55h SA<-30h
 *   status        555h<-70h, read any address; clear 555h<-71h
 *   suspend/resume erase: any<-B0h / any<-30h
 *   ID-CFI entry  555h<-AAh 2AAh<-55h 555h<-90h; word SA+800h = 0034h (Infineon),
 *                 SA+801h = 006Ah (HL-T), SA+802h = 001Ah (512 Mb); exit any<-F0h
 * Addresses above are 16-bit word addresses; the port takes byte addresses.
 *
 * Which byte of a 16-bit command word the controller puts on DQ[7:0] is not
 * assumed: hb_flash_probe() tries both orders (and both latency modes) and
 * accepts the combination whose ID read returns the expected ID words.
 */
#include <stdbool.h>
#include <stdint.h>

#ifndef HB_FASTCODE
#define HB_FASTCODE
#endif

/* Status register bits (HyperBus STRV). */
#define HB_SR_DRB   (1u << 7) /* device ready */
#define HB_SR_ESSB  (1u << 6) /* erase suspended */
#define HB_SR_ESB   (1u << 5) /* erase error */
#define HB_SR_PSB   (1u << 4) /* program error */
#define HB_SR_WBASB (1u << 3) /* write buffer abort */
#define HB_SR_PSSB  (1u << 2) /* program suspended */
#define HB_SR_SLSB  (1u << 1) /* sector locked */

typedef enum {
    HB_OK = 0,
    HB_ERR_TIMEOUT,
    HB_ERR_PROGRAM,
    HB_ERR_ERASE,
    HB_ERR_LOCKED,
    HB_ERR_ARG,
    HB_ERR_PROBE,
    HB_ERR_VERIFY,
    HB_BUSY, /* erase slice ended with the operation suspended */
} hb_status_t;

/* Probe option bits. */
#define HB_LATENCY_VARIABLE 0x1u
#define HB_LATENCY_FIXED    0x2u
#define HB_ORDER_LO0        0x1u /* DQ[7:0] is byte 0 of a 2-byte transfer */
#define HB_ORDER_LO1        0x2u /* DQ[7:0] is byte 1 of a 2-byte transfer */

/* HyperFlash device parameters. HB_FLASH_PARAMS_S26HL512T is the H7
 * Prototype part and the default when NULL is passed to hb_flash_probe(). */
typedef struct {
    uint16_t id[3];              /* expected ID-CFI words at id_word..id_word+2 */
    uint16_t id_word;            /* word offset of the manufacturer ID (0x800) */
    uint8_t latency_modes;       /* HB_LATENCY_* to try; variable is tried first */
    uint8_t cmd_orders;          /* HB_ORDER_* to try for command writes */
    uint8_t cmd_lo_first;        /* command byte order tried first (0 or 1) */
    uint8_t read_orders;         /* HB_ORDER_* accepted when decoding ID reads */
    uint8_t tacc;                /* initial latency in clocks (MEMLAT default 16) */
    uint8_t trwr;                /* read-write recovery in clocks */
    uint16_t reserved;
    uint32_t size_bytes;         /* device size */
    uint32_t sector_bytes;       /* uniform erase sector */
    uint32_t page_bytes;         /* write-buffer page */
    uint32_t ecc_unit_bytes;     /* program granularity covered by one ECC word */
    uint32_t program_timeout_us; /* one write-buffer page */
    uint32_t erase_timeout_us;   /* one sector */
} hb_flash_params_t;

#define HB_FLASH_PARAMS_S26HL512T                                                     \
    {                                                                                 \
        .id = {0x0034u, 0x006Au, 0x001Au}, .id_word = 0x800u,                         \
        .latency_modes = HB_LATENCY_VARIABLE | HB_LATENCY_FIXED,                      \
        .cmd_orders = HB_ORDER_LO0 | HB_ORDER_LO1, .cmd_lo_first = 1u,                \
        .read_orders = HB_ORDER_LO0 | HB_ORDER_LO1, .tacc = 16u, .trwr = 3u,          \
        .reserved = 0u, .size_bytes = 0x04000000u, .sector_bytes = 0x00040000u,       \
        .page_bytes = 512u, .ecc_unit_bytes = 16u, .program_timeout_us = 10000u,      \
        .erase_timeout_us = 6000000u,                                                 \
    }

/* HyperRAM device parameters. HB_RAM_PARAMS_IS66WVH64M8 is the H7 Prototype
 * part: CR0 0x8F1F = normal operation, default drive, 6-clock fixed (2x)
 * latency, legacy wrap, 32-byte burst. */
typedef struct {
    uint16_t cr0_value;
    uint16_t cr0_word;     /* register-space word address of CR0 (0x800) */
    uint8_t tacc;          /* latency in clocks matching cr0_value */
    uint8_t trwr;          /* read-write recovery in clocks */
    uint8_t cmd_orders;    /* HB_ORDER_* to try for the CR0 write */
    uint8_t cmd_lo_first;  /* byte order tried first (0 or 1) */
    uint32_t size_bytes;   /* bounds the memory-test probe offsets */
} hb_ram_params_t;

#define HB_RAM_PARAMS_IS66WVH64M8                                                     \
    {                                                                                 \
        .cr0_value = 0x8F1Fu, .cr0_word = 0x800u, .tacc = 6u, .trwr = 3u,             \
        .cmd_orders = HB_ORDER_LO0 | HB_ORDER_LO1, .cmd_lo_first = 0u,                \
        .size_bytes = 0x04000000u,                                                    \
    }

typedef struct {
    bool probed;
    uint8_t cmd_lo_index;   /* index (0/1) of DQ[7:0] within a 2-byte command write */
    uint8_t read_lo_index;  /* index (0/1) of the low byte in a 2-byte status/ID read */
    bool variable_latency;
    uint16_t id[3];
    uint32_t hlcr;          /* controller latency configuration that worked */
    hb_flash_params_t params;
} hb_flash_info_t;

typedef struct {
    bool ok;
    uint8_t cmd_lo_index;
    uint16_t cr0;
    uint32_t hlcr;
} hb_ram_info_t;

extern hb_flash_info_t g_hb_flash;
extern hb_ram_info_t g_hb_ram;

/* Probe HyperFlash protocol details (indirect mode); params NULL selects
 * HB_FLASH_PARAMS_S26HL512T. Leaves the flash controller indirect. */
hb_status_t hb_flash_probe(const hb_flash_params_t *params);
/* Adopt protocol facts learned by an earlier probe (e.g. handed over by the
 * bootloader) without touching the device or the controller. */
void hb_flash_adopt(const hb_flash_params_t *params, uint8_t cmd_lo_index,
                    uint8_t read_lo_index, bool variable_latency, uint32_t hlcr);
/* Configure HyperRAM CR0 and verify with a memory test; params NULL selects
 * HB_RAM_PARAMS_IS66WVH64M8. Leaves the RAM controller memory mapped. */
hb_status_t hb_ram_configure(const hb_ram_params_t *params);
/* The memory test hb_ram_configure() runs (through the hb_port_ram_* hooks):
 * address-dependent patterns at spread offsets written before any read back
 * (detects aliasing and stuck data bits), then a byte-lane test. */
bool hb_ram_memtest(uint32_t size_bytes);

/* Mode switching. */
HB_FASTCODE void hb_flash_enter_mmap(void);
HB_FASTCODE void hb_flash_exit_mmap(void);
HB_FASTCODE bool hb_flash_is_mmap(void);
void hb_ram_enter_mmap(void);

/* Indirect-mode primitives (caller guarantees the flash is not memory mapped). */
HB_FASTCODE uint16_t hb_flash_read_status(void);
HB_FASTCODE void hb_flash_clear_status(void);
HB_FASTCODE void hb_flash_reset_asm(void);
HB_FASTCODE hb_status_t hb_flash_wait_ready(uint32_t timeout_cycles, uint16_t *status_out);
HB_FASTCODE void hb_flash_erase_start(uint32_t byte_offset);
HB_FASTCODE void hb_flash_erase_suspend(void);
HB_FASTCODE void hb_flash_erase_resume(void);
/* Program up to one page. byte_offset and len are multiples of 2; the range
 * must not cross a page boundary. data must not live in the HyperFlash. */
HB_FASTCODE hb_status_t hb_flash_program_page(uint32_t byte_offset, const uint8_t *data,
                                              uint32_t len);
HB_FASTCODE void hb_flash_read_indirect(uint32_t byte_offset, uint8_t *data, uint32_t len);
/* Microseconds -> cycle-counter ticks, saturating. */
HB_FASTCODE uint32_t hb_us_to_cycles(uint32_t us);

/* Blocking helpers (bootloader; not for use while executing from HyperFlash). */
hb_status_t hb_flash_erase_sector_blocking(uint32_t byte_offset);

/* Cycle counter (DWT on Cortex-M) used for the timeouts. */
void hb_cycle_counter_init(void);

/* ------------------------------------------------------------ pure helpers */

/* Length rounded up to whole ECC units (the tail is padded with 0xFF). */
static inline uint32_t hb_ecc_padded_len(uint32_t len, uint32_t ecc_unit)
{
    return (len + ecc_unit - 1u) / ecc_unit * ecc_unit;
}

/* Bytes of [offset, offset+len) that fit before the next page boundary. */
static inline uint32_t hb_page_chunk(uint32_t offset, uint32_t len, uint32_t page_bytes)
{
    const uint32_t page_left = page_bytes - (offset % page_bytes);
    return len < page_left ? len : page_left;
}

/* A buffered program: even, non-empty, inside one page. */
static inline bool hb_page_range_ok(uint32_t offset, uint32_t len, uint32_t page_bytes)
{
    return len != 0u && (len & 1u) == 0u && (offset & 1u) == 0u &&
           offset / page_bytes == (offset + len - 1u) / page_bytes;
}

/* Decode a 2-byte read with the low byte at index lo. */
static inline uint16_t hb_decode16(const uint8_t *b, uint8_t lo)
{
    return lo == 0u ? (uint16_t)(b[0] | (b[1] << 8)) : (uint16_t)(b[1] | (b[0] << 8));
}

/* Encode a 2-byte command word with DQ[7:0] at index lo. */
static inline void hb_encode16(uint8_t *b, uint16_t value, uint8_t lo)
{
    b[lo & 1u] = (uint8_t)value;
    b[(lo & 1u) ^ 1u] = (uint8_t)(value >> 8);
}

/* ------------------------------------------------------------ port hooks
 * Implemented by the controller port (stm32h7/hyperbus_stm32h7.c) or a test
 * fake. Byte addresses are offsets inside the device. */

/* One indirect write / read transaction in memory space. */
HB_FASTCODE void hb_port_flash_write(uint32_t byte_addr, const uint8_t *data, uint32_t len);
HB_FASTCODE void hb_port_flash_read(uint32_t byte_addr, uint8_t *data, uint32_t len);
/* Leave memory-mapped mode / abort, then program the latency configuration
 * for (tacc, trwr, variable). Returns the controller value written (HLCR). */
uint32_t hb_port_flash_set_latency(uint8_t tacc, uint8_t trwr, bool variable_latency);
HB_FASTCODE void hb_port_flash_enter_mmap(void);
HB_FASTCODE void hb_port_flash_exit_mmap(void);
HB_FASTCODE bool hb_port_flash_is_mmap(void);
/* Copy from the memory-mapped window (caller has entered mmap). */
void hb_port_flash_mapped_read(uint32_t byte_offset, void *data, uint32_t len);
/* Free-running cycle counter and its rate. */
HB_FASTCODE uint32_t hb_port_cycles(void);
HB_FASTCODE uint32_t hb_port_cycles_per_us(void);
void hb_port_cycle_counter_init(void);
/* HyperRAM: write a 2-byte register in register space with zero write
 * latency, then restore the normal latency configuration (fixed latency,
 * tacc/trwr). Returns the normal configuration value (HLCR). */
uint32_t hb_port_ram_write_register(uint32_t byte_addr, const uint8_t bytes[2], uint8_t tacc,
                                    uint8_t trwr);
void hb_port_ram_enter_mmap(void);
/* Memory-mapped HyperRAM accesses for the memory test. */
void hb_port_ram_write32(uint32_t byte_offset, uint32_t value);
uint32_t hb_port_ram_read32(uint32_t byte_offset);
void hb_port_ram_write8(uint32_t byte_offset, uint8_t value);
uint8_t hb_port_ram_read8(uint32_t byte_offset);
void hb_port_ram_barrier(void);
