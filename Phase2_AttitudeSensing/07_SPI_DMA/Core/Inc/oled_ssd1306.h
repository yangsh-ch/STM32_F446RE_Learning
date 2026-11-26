#ifndef OLED_SSD1306_H
#define OLED_SSD1306_H

#include "mbed.h"

static const int OLED_WIDTH = 128;
static const int OLED_HEIGHT = 64;
static const int OLED_FB_SIZE = OLED_WIDTH * OLED_HEIGHT / 8;   // 1024 bytes

// How oled_flush() sends the frame buffer
enum OledFlushMode {
    OLED_FLUSH_PER_BYTE = 0,   // A: one CS window per byte with wait_us(1), like 2-06 (baseline)
    OLED_FLUSH_BLOCK    = 1,   // B: one CS window, CPU writes every byte (polling)
    OLED_FLUSH_DMA      = 2,   // C: one CS window, DMA2 sends the bytes, CPU returns at once
};

void oled_init();                          // reset + init commands at 1MHz, sets up DMA
void oled_set_spi_frequency(uint32_t hz);  // change SCLK speed without re-running init
void oled_set_flush_mode(OledFlushMode mode);
const char *oled_flush_mode_name(OledFlushMode mode);

void oled_write_command(uint8_t cmd);      // one byte, own CS window
void oled_write_data(uint8_t data);

// Frame buffer in RAM: byte [page * 128 + col], bit n = row (page * 8 + n),
// same layout as the SSD1306 RAM. Drawing only changes RAM; oled_flush() sends it.
void oled_fb_clear();
void oled_fb_set_pixel(int x, int y);
void oled_fb_draw_char(char c, uint8_t col, uint8_t page);
void oled_fb_draw_string(const char *str, uint8_t col, uint8_t page);

// Send the whole frame buffer (window 21 00 7F 22 00 07, then 1024 data bytes).
// DMA mode: copies the frame buffer to the DMA buffer, starts DMA and returns;
// CS goes high in the DMA interrupt after the last byte has left the SPI.
void oled_flush();
void oled_flush_wait();                    // returns when no DMA transfer is running
uint32_t oled_dma_error_count();           // DMA transfer error interrupts so far

#endif
