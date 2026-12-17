# Fast functions

An application that executes in place reads its code from the slot, over the
external flash bus. The caches hide that most of the time, but not always: the
first call after something else used the cache waits for the bus. A filter, a
control loop or an interrupt handler can avoid this by living inside the chip.

Put a macro from `launchcore/fast.h` in front of the function:

```c
#include "launchcore/fast.h"

LAUNCHCORE_FAST void control_step(float error)
{
    ...
}
```

That is all. The function is stored in the image like the rest of it, so
updates, signatures and rollback cover it, and start-up code copies it before
`main()`.

## Which macro

| In front of | Macro | Runs from / lives in | Ready |
| --- | --- | --- | --- |
| a function | `LAUNCHCORE_FAST` | instruction RAM (ITCM) | before `main()` |
| a function | `LAUNCHCORE_FLASH_FAST` | internal flash | after `launchcore_fast_flash_install()` |
| a small helper | `LAUNCHCORE_FAST_INLINE` | inside each function that calls it | - |
| a constant | `LAUNCHCORE_FAST_CONST` | data RAM (DTCM) | before `main()` |
| a variable with a start value | `LAUNCHCORE_FAST_DATA` | data RAM (DTCM) | before `main()` |
| a variable that starts at zero | `LAUNCHCORE_FAST_BSS` | data RAM (DTCM) | before `main()` |
| a constant for internal-flash functions | `LAUNCHCORE_FLASH_CONST` | internal flash | after the install |

Start with `LAUNCHCORE_FAST`. It is the fastest and needs no flash to be
erased. Use `LAUNCHCORE_FLASH_FAST` when the linker reports that the ITCM
region overflowed.

## Example: a Kalman filter

```c
#include "launchcore/fast.h"

/* Height and speed from a barometer, 1 kHz. */
typedef struct { float x[2]; float p[2][2]; } kalman_t;

LAUNCHCORE_FAST_BSS kalman_t s_filter;
LAUNCHCORE_FAST_CONST float k_q[2] = {1e-4f, 1e-2f};
LAUNCHCORE_FAST_CONST float k_r = 0.25f;

LAUNCHCORE_FAST_INLINE float divide(float a, float b) { return b > 0.0f ? a / b : 0.0f; }

LAUNCHCORE_FAST void kalman_step(kalman_t *f, float acceleration, float height, float dt)
{
    /* Predict */
    f->x[0] += dt * (f->x[1] + 0.5f * dt * acceleration);
    f->x[1] += dt * acceleration;
    f->p[0][0] += dt * (f->p[1][0] + f->p[0][1] + dt * f->p[1][1]) + k_q[0];
    f->p[0][1] += dt * f->p[1][1];
    f->p[1][0] += dt * f->p[1][1];
    f->p[1][1] += k_q[1];

    /* Correct */
    const float s = f->p[0][0] + k_r;
    const float k0 = divide(f->p[0][0], s), k1 = divide(f->p[1][0], s);
    const float residual = height - f->x[0];
    const float p00 = f->p[0][0], p01 = f->p[0][1];
    f->x[0] += k0 * residual;
    f->x[1] += k1 * residual;
    f->p[0][0] -= k0 * p00;
    f->p[0][1] -= k0 * p01;
    f->p[1][0] -= k1 * p00;
    f->p[1][1] -= k1 * p01;
}
```

The H7 Prototype uses the macros in its own firmware: `process_half()` in
`App/Src/capture.c` packs every ADC sample in an interrupt, and `link_crc32()`
in `App/Src/link_framing.c` checks every frame from the USB host.

## Interrupt handlers and DMA callbacks

`LAUNCHCORE_FAST` works on an interrupt handler like on any other function. The
vector table then points at the copy in ITCM:

```c
LAUNCHCORE_FAST void TIM3_IRQHandler(void)
{
    TIM3->SR = 0u;
    control_step(read_error());
}
```

Usually more than one function runs before yours. A DMA transfer that ends goes
through the generated handler, `HAL_DMA_IRQHandler()` and the peripheral's HAL
callback, and all of those stay in the slot. You do not have to edit them. List
them by name in `launchcore_generate_slot_linker_scripts()`:

```cmake
FAST_FUNCTIONS
  DMA1_Stream0_IRQHandler HAL_DMA_IRQHandler    # interrupt entry
  ADC_DMAHalfConvCplt ADC_DMAConvCplt           # HAL, static functions too
  HAL_ADC_ConvHalfCpltCallback HAL_ADC_ConvCpltCallback
```

- The code must be compiled with `-ffunction-sections`, as CubeMX projects are.
  It also works with link time optimisation.
- The link stops if a listed function did not move. That also catches a handler
  that nobody wrote. It cannot see a misspelt name, or a `static` function that
  did not move: look for those in the map file.
- The DMA controller itself cannot use ITCM or DTCM on the H7's DMA1 and DMA2.
  Its buffers stay in `.dma_buffer`, and a `LAUNCHCORE_FAST_BSS` variable is for
  what the handler keeps between calls.
- The vector table stays in the slot. The processor reads one word of it at each
  interrupt.

## What to keep in mind

- **Only the marked function moves.** What it calls stays in the slot. Mark
  those functions too, or make small ones `LAUNCHCORE_FAST_INLINE`. Library
  functions move with `FAST_OBJECTS` (below).
- **Constants stay in the slot** unless they are marked. Short ones the
  compiler puts in the code move with it.
- **DMA cannot reach DTCM** on most STM32 parts (the H7's MDMA can). Keep DMA
  buffers in `.dma_buffer`.
- **Instruction RAM is small**: 64 KiB on the STM32H735, less the flash writer.
  The linker stops with `region 'ITCM' overflowed` when it is full. Mark what
  runs often or must be on time, not everything.
- **Optimisation.** The macros do not change the compiler's options. For a
  file of fast functions in a size-optimised build:
  `set_source_files_properties(filter.c PROPERTIES COMPILE_OPTIONS "-O2")`.
- **Measure it.** `DWT->CYCCNT` before and after, for the worst call and not
  only the average.
- **This is for speed, not for running while the flash is busy.** A
  `LAUNCHCORE_FAST` function may still call into the slot. Code that must run
  while the external flash is unreadable belongs in `.itcm_text`
  (`LAUNCHCORE_XIP_FASTCODE`), where the isolation check looks at every branch
  (`docs/xip_applications.md`).
- **No C++ exceptions or Rust panics through them.** Moved functions lose their
  unwind tables, which cannot reach from the slot to the chip's own memory.
- **Library functions** may come from another library than you expect. The map
  file shows which: look for `memcpy` there before you write the pattern. Link
  time optimisation hides the object names of your own files; use the macros
  for those.
- **Host builds** ignore the sections, so unit tests compile the same source.

## Setting up a board

1. Generate the linker scripts with `launchcore_generate_slot_linker_scripts()`
   and name the regions:

   ```cmake
   launchcore_generate_slot_linker_scripts(
     ...
     REGIONS "ITCM:rwx:0x00000000:64K" "DTCM:rw:0x20000000:128K"
             "AXI:rw:0x24000000:320K" "IFLASH:rx:0x080E0000:128K"
     DATA_REGION AXI
     ITCM_REGION ITCM ITCM_RESERVE 0x100 DTCM_REGION DTCM
     FLASH_CODE_REGION IFLASH                # optional
     FAST_OBJECTS "*libm*.a:*sf_sin*"        # optional: whole object files
     FAST_FUNCTIONS HAL_DMA_IRQHandler       # optional: functions by name
     ...)
   ```

   `ITCM_RESERVE` keeps code off address 0, so a NULL function pointer still
   faults. Without one of the regions its macros do nothing and the code stays
   in the slot.
2. Call `launchcore_add_system_xip(<target>)`. Its `SystemInit()` does the
   copying.
3. Leave the instruction cache on. ITCM does not need it, internal flash does.

A board with its own linker script adds the two sections and their symbols
(`__fast_text_start`, `__fast_text_end`, `__fast_text_load` and the same for
`__dtcm_data_*`, all 4-byte aligned). `cmake/linker_application_slot.ld.in` and
its generator show them.

### Internal flash

Reserve whole erase sectors that nothing else uses, and allow the
application's storage driver to write them. Then, before the first such
function can run:

```c
switch (launchcore_fast_flash_install(launchcore_storage_driver())) {
case LAUNCHCORE_FAST_FLASH_FAILED:
    Error_Handler();   /* do not call them; an unconfirmed image rolls back */
    break;
default:
    break;
}
```

The call compares the region with the running image and writes it only if they
differ. So the sector is erased once after an update, and once after a
rollback, because the two slots take turns. A power loss in between is put
right at the next start. Erasing a 128 KiB sector of an STM32H7 takes one to
two seconds: make the call before the watchdog starts, or feed it in the
storage driver.

## Why this is not in the bootloader

The functions belong to one application image. The bootloader would have to know
which version is in place for each slot and could not be changed without a
bootloader update. As part of the image they are always the right version, and
every bootloader can start them.
