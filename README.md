# ST7789 SPI Display Driver for ESP32: Regsiter-Level vs esp_lcd

A bare-metal SPI + DMA driver for the ST7789 135x240 LCD on a TTGO T-Display (classic ESP32),
written straight against the SPI2 registers and benchrmarked against ESP-IDF's `esp_lcd` driver.

**Result:** with DMA and double buffering, a 13-bar frame takes 20.8 ms. That is within 4% of the 20.0 ms the bytes need on the wire at 20 MHz, 22% faster than `esp_lcd`, and leaves 81% of the CPU free during transfers.

## Background

This is Part 4 of a four-part project. Parts 1-3 counted Wi-Fi devices per channel (scan + promiscuous-mode sniffing) and drew them as a bar graph with `esp_lcd`. That code is in the git history up to commit `07f0a54`. This repo now keeps only the display driver and its benchmark.

## Hardware

| Signal | GPIO | Routing |
|---|---|---|
| SCLK | 18 | SPI2 (HSPI) through the GPIO matrix |
| MOSI | 19 | SPI2 (HSPI) through the GPIO matrix |
| CS | 5 | Plain GPIO (software chip select) |
| DC | 16 | plain gpio (low=command, high=data) |
| RST | 23 | plain GPIO |
| Backlight | 4 | plain gpio |

The panel's visible 135x240 area sits at a (+52, +40) offset in the ST7789's 240x320 RAM.

## Files

| File | Purpose |
|--|--|
| `main/myspi.c`, `main/myspi.h` | The register-level driver: init, polled command/data writes, DMA pixel writes, completion interrupt |
| `main/display.c` | ST7789 init, fill and bar drawing, the `esp_lcd` comparison path and the benchmark |
| `ExternalDocsreffed/` | ST7789V datasheet and ESP32 Technical Reference Manual |

# Build and run

ESP-IDF v6.1, target `esp32`.

```
idf.py set-target esp32
idf.py build flash monitor
```

Two switches at the top of `display.c` control what runs

| Define | Values |
|---|---|
| `MODE` | `0` esp_lcd · `1` my driver, polled 64 B · `2` my driver, DMA · `3` DMA + double buffer |
| `BENCH` | `1` run the benchmark and log results · `0` draw the bar graph |

## How the driver works

### 1. SPI2 setup (`myspi_init`)
 - Enables the HSPI per clock with `periph_module_enable(PERIPH_HSPI_MODULE)`.
 - Routes SCLK and MOSI to SPI2 with `esp_rom_gpio_connect_out_signal`. CS, DC, RST and backlight.
 - Puts SPI2 in mode 0, half-duplex, write-only master. The command, address and dummy phases are off, and hardware CS is disabled.
 - Sets the clock to 20 MHz:
  `f_sclk = f_apb / ((clkdiv_pre+1) * (clkcnt_n+1)) = 80MHz / (1 x 4) = 20 MHz`.


### 2. Polled writes (`myspi_cmd`, `myspi_data`)
SPI2 has a 64-byte buffer made of sixteen 32-bit-words (`data_buf`). 
`send_polled` packs 4 bytes per word with `memcpy` and zero-pads a partial last word, the same as ESP-IDF's
`spi_ll_write_buffer`. It then sets `usr_mosi_dbitlen`, clears `trans_done`, starts the transfer with `cmd.usr = 1` and polls `trans_done`. The CPU is busy for the whole transfer.


### 3. ST7789 bring-up and drawing
 - Init sequence: hardware reset -> `SLPOUT` (0x11) + 100 ms -> `MADCTL` (0x36) = 0x00 ->
 `COLMOD` (0x3A) = 0x55 (16-bit color) -> `RAMCTRL` (0xB0) -> `INVON` (0x21) -> `DISPON` (0x29).
- Every draw sets a window with `CASET` (0x2A) and `RASET` (0x2B), then streams pixels after
  `RAMWR` (0x2C).
- Pixels are RGB565: 5 bits red, 6 bits green, 5 bits blue, sent high byte first.

### 4. DMA (`myspi_pixels`)
- Connects SPI DMA channel 1 to SPI2 (`DPORT_SPI_DMA_CHAN_SEL_REG`).
- Describes the buffer with one `lldesc_t` linked-list descriptor (`eof = 1`, `owner = 1`).
- Resets the AHB and FIFO logic, points `dma_out_link` at the descriptor and starts the transfer.

One descriptor holds at most 4,092 bytes, so draws are split into strips: 10 rows (2,700 B) for a
full-screen fill and one column (3,840 B) for each bar. Buffers must be in DMA-capable internal
RAM.

### 5. Completion interrupt
An `IRAM_ATTR` handler, allocated with `esp_intr_alloc(ETS_SPI2_INTR_SOURCE, …)`, gives a
semaphore when the transfer finishes. `myspi_pixels` returns as soon as DMA starts, and
`myspi_wait` blocks on the semaphore and then raises CS. The CPU is free while pixels are sent.

### 6. Double buffering (MODE 3)
`draw_bar` alternates between two column buffers. The CPU fills one while DMA sends the other,
which overlaps the pixel-fill loop with transfer time.

## Benchmark

**Conditions**
- Wi-Fi off, so no packet callbacks take CPU time during timing.
- All four drivers run at a 20 MHz SPI clock.
- All four draw the same test patterns.
- Each timing is averaged over 20 runs; the spread is the min–max over those runs.

**Tests**
- **Fill:** full screen (135×240, 64,800 B).
- **Column:** one 8×240 bar (3,840 B).
- **Frame:** 13 bars (49,920 B).
- **CPU free:** a low-priority task on the same core increments a counter. Its rate while frames
  are drawing is compared with its rate when idle (11.42 M/s).

**Wire-time floor:** `N × 8 / 20,000,000` s, the time the bytes alone need at 20 MHz.

### Results (µs, average with min–max)

| Test | Wire floor | esp_lcd | My driver, polled 64 B | My driver, DMA | DMA + double buffer |
|---|---|---|---|---|---|
| Full-screen fill | 25,920 | 30,273 (30,231–30,991) | 34,977 (34,963–35,208) | 27,087 (27,068–27,419) | 27,088 (27,067–27,426) |
| One bar column | 1,536 | 2,043 (2,041–2,074) | 2,385 (2,382–2,414) | 1,912 (1,908–1,976) | 1,828 (1,824–1,899) |
| Bar-graph frame | 19,968 | 26,525 (26,520–26,548) | 30,973 (30,968–30,984) | 24,804 (24,799–24,844) | 20,766 (20,762–20,815) |
| Frames per second | 50.1 max | 37.7 | 32.3 | 40.3 | 48.2 |
| CPU free while drawing | — | 8.62 M/s (75%) | 0 (0%) | 9.14 M/s (79%) | 9.29 M/s (81%) |

### Overhead above the wire floor

| Test | esp_lcd | Polled | DMA | DMA + double buffer |
|---|---|---|---|---|
| Fill | +17% | +35% | +4.5% | +4.5% |
| Column | +33% | +55% | +24% | +19% |
| Frame | +33% | +55% | +24% | +4% |

### Findings
1. **Polled is the slowest and uses all of the CPU.** Each 64-byte chunk is a separate transfer
   with its own CS toggle, and the CPU spins on `trans_done` throughout. That is why CPU free is 0.
2. **Plain DMA beats esp_lcd.**
   - The fill is 10.5% faster and the frame 6.5% faster.
   - More CPU is free (79% vs 75%), because there is no transaction queue or per-call driver layer.
3. **Double buffering removes almost all frame overhead.**
   - The frame drops 4,038 µs below single-buffer DMA. That is about 12 column-fill loops, now
     hidden behind transfers.
   - At 20,766 µs it is 4% above the wire floor, and 48.2 fps against a 50.1 fps limit.
4. **The fill doesn't improve with double buffering,** because there is no CPU work to overlap.
   The remaining 4.5% is the 24 window-set command sequences, which are sent polled.

### Limitations
- **Polled commands:** `CASET`/`RASET`/`RAMWR` are still sent polled, and this is most of the
  per-strip overhead.
- **Descriptor size:** one descriptor per transfer caps a transfer at 4,092 B. Larger draws would
  need chained descriptors.
- **Chip-specific:** register names follow the classic ESP32 (`SPI2.slave.trans_done`, DPORT DMA
  select). Other ESP32 variants need changes.
- **Single clock:** all results are at 20 MHz. Higher clocks (26.7 or 40 MHz) are untested.

## References
- Sitronix ST7789V datasheet (`ExternalDocsreffed/ST7789V_SPEC_V0.1.pdf`): CASET p.195, RASET
  p.197, RAMWR p.199.
- ESP32 Technical Reference Manual (`ExternalDocsreffed/esp32_technical_reference_manual_en.pdf`):
  the SPI and DMA chapters, including the linked-list descriptor format.
- ESP-IDF v6.1 sources: `hal/spi_ll.h` (`spi_ll_write_buffer`, `trans_done` handling),
  `esp_rom_lldesc.h`, `soc/spi_struct.h`, `soc/spi_reg.h`, `soc/dport_reg.h`.
- ESP-IDF interrupt allocation:
  https://documentation.espressif.com/esp-idf/en/v5.2.5/esp32/index.html?q=Interrupt%20Allocation

