#pragma once

#include <stddef.h>
#include <stdint.h>

void myspi_init(void); //clocks, pins, registers
void myspi_cmd(uint8_t cmd); //DC low, 1 byte
void myspi_data(const uint8_t *d, size_t n); //DC high, n <= 64 bytes (polled)
void myspi_pixels(const void *buf, size_t bytes); //DC high, any size up to 4092 (DMA later)
void myspi_wait(void); //block until the last transfer is finished


