#ifndef OLED_SSD1306_H
#define OLED_SSD1306_H

#include "mbed.h"

static const int OLED_WIDTH = 128;
static const int OLED_HEIGHT = 64;
static const int OLED_FB_SIZE = OLED_WIDTH * OLED_HEIGHT / 8;   // 1024 bytes

void oled_init();                          // reset + init commands at 1MHz, sets up DMA
void oled_set_spi_frequency(uint32_t hz);  // change SCLK speed without re-running init

void oled_write_command(uint8_t cmd);      // one byte, own CS window (used by init)
void oled_write_data(uint8_t data);

// Frame buffer in RAM: byte [page * 128 + col], bit n = row (page * 8 + n),
// same layout as the SSD1306 RAM. Drawing only changes RAM; oled_flush() sends it.
// Only one thread (Display) may draw and flush.
void oled_fb_clear();
void oled_fb_set_pixel(int x, int y);
void oled_fb_draw_char(char c, uint8_t col, uint8_t page);
void oled_fb_draw_string(const char *str, uint8_t col, uint8_t page);

// Send the whole frame buffer with DMA (2-07 mode C): window 21 00 7F 22 00 07,
// copy the frame buffer to the DMA buffer, start DMA and return. CS goes high in
// the DMA interrupt after the last byte has left the SPI.
void oled_flush();

// Returns when no DMA transfer is running. 2-08: the calling thread sleeps until
// the DMA interrupt wakes it (2-07 spun in a loop), so lower-priority threads run.
void oled_flush_wait();

// True while a frame is still being sent with DMA
bool oled_flush_busy();

// Stops a frame that is still being sent (the bytes already sent stay on the OLED;
// the next frame starts again from the window command). Returns true if one was stopped.
bool oled_flush_abort();

uint32_t oled_dma_error_count();           // DMA transfer error interrupts so far
uint32_t oled_dma_abort_count();           // frames stopped by oled_flush_abort()

#endif
