#include "oled_ssd1306.h"
#include <string.h>

// SPI(MOSI, MISO, SCLK) = SPI1. MISO = PA_6 (D12, not wired): with NC, mbed uses
// 1-line SPI and the OLED stays blank unless LA probes are attached.
static SPI spi(PA_7, PA_6, PA_5);
static DigitalOut oled_cs(PB_10);
static DigitalOut oled_dc(PB_1);
static DigitalOut oled_res(PB_0);

// 5x7 ASCII font table, starting from 0x20 (space)
static const uint8_t font5x7[][5] = {
    {0x00,0x00,0x00,0x00,0x00}, // ' '
    {0x00,0x00,0x5F,0x00,0x00}, // '!'
    {0x00,0x07,0x00,0x07,0x00}, // '"'
    {0x14,0x7F,0x14,0x7F,0x14}, // '#'
    {0x24,0x2A,0x7F,0x2A,0x12}, // '$'
    {0x23,0x13,0x08,0x64,0x62}, // '%'
    {0x36,0x49,0x55,0x22,0x50}, // '&'
    {0x00,0x05,0x03,0x00,0x00}, // '''
    {0x00,0x1C,0x22,0x41,0x00}, // '('
    {0x00,0x41,0x22,0x1C,0x00}, // ')'
    {0x14,0x08,0x3E,0x08,0x14}, // '*'
    {0x08,0x08,0x3E,0x08,0x08}, // '+'
    {0x00,0x50,0x30,0x00,0x00}, // ','
    {0x08,0x08,0x08,0x08,0x08}, // '-'
    {0x00,0x60,0x60,0x00,0x00}, // '.'
    {0x20,0x10,0x08,0x04,0x02}, // '/'
    {0x3E,0x51,0x49,0x45,0x3E}, // '0'
    {0x00,0x42,0x7F,0x40,0x00}, // '1'
    {0x42,0x61,0x51,0x49,0x46}, // '2'
    {0x21,0x41,0x45,0x4B,0x31}, // '3'
    {0x18,0x14,0x12,0x7F,0x10}, // '4'
    {0x27,0x45,0x45,0x45,0x39}, // '5'
    {0x3C,0x4A,0x49,0x49,0x30}, // '6'
    {0x01,0x71,0x09,0x05,0x03}, // '7'
    {0x36,0x49,0x49,0x49,0x36}, // '8'
    {0x06,0x49,0x49,0x29,0x1E}, // '9'
    {0x00,0x36,0x36,0x00,0x00}, // ':'
    {0x00,0x56,0x36,0x00,0x00}, // ';'
    {0x08,0x14,0x22,0x41,0x00}, // '<'
    {0x14,0x14,0x14,0x14,0x14}, // '='
    {0x00,0x41,0x22,0x14,0x08}, // '>'
    {0x02,0x01,0x51,0x09,0x06}, // '?'
    {0x32,0x49,0x79,0x41,0x3E}, // '@'
    {0x7E,0x11,0x11,0x11,0x7E}, // 'A'
    {0x7F,0x49,0x49,0x49,0x36}, // 'B'
    {0x3E,0x41,0x41,0x41,0x22}, // 'C'
    {0x7F,0x41,0x41,0x22,0x1C}, // 'D'
    {0x7F,0x49,0x49,0x49,0x41}, // 'E'
    {0x7F,0x09,0x09,0x09,0x01}, // 'F'
    {0x3E,0x41,0x49,0x49,0x7A}, // 'G'
    {0x7F,0x08,0x08,0x08,0x7F}, // 'H'
    {0x00,0x41,0x7F,0x41,0x00}, // 'I'
    {0x20,0x40,0x41,0x3F,0x01}, // 'J'
    {0x7F,0x08,0x14,0x22,0x41}, // 'K'
    {0x7F,0x40,0x40,0x40,0x40}, // 'L'
    {0x7F,0x02,0x0C,0x02,0x7F}, // 'M'
    {0x7F,0x04,0x08,0x10,0x7F}, // 'N'
    {0x3E,0x41,0x41,0x41,0x3E}, // 'O'
    {0x7F,0x09,0x09,0x09,0x06}, // 'P'
    {0x3E,0x41,0x51,0x21,0x5E}, // 'Q'
    {0x7F,0x09,0x19,0x29,0x46}, // 'R'
    {0x46,0x49,0x49,0x49,0x31}, // 'S'
    {0x01,0x01,0x7F,0x01,0x01}, // 'T'
    {0x3F,0x40,0x40,0x40,0x3F}, // 'U'
    {0x1F,0x20,0x40,0x20,0x1F}, // 'V'
    {0x3F,0x40,0x38,0x40,0x3F}, // 'W'
    {0x63,0x14,0x08,0x14,0x63}, // 'X'
    {0x07,0x08,0x70,0x08,0x07}, // 'Y'
    {0x61,0x51,0x49,0x45,0x43}, // 'Z'
    {0x00,0x7F,0x41,0x41,0x00}, // '['
    {0x02,0x04,0x08,0x10,0x20}, // '\'
    {0x00,0x41,0x41,0x7F,0x00}, // ']'
    {0x04,0x02,0x01,0x02,0x04}, // '^'
    {0x40,0x40,0x40,0x40,0x40}, // '_'
    {0x00,0x01,0x02,0x04,0x00}, // '`'
    {0x20,0x54,0x54,0x54,0x78}, // 'a'
    {0x7F,0x48,0x44,0x44,0x38}, // 'b'
    {0x38,0x44,0x44,0x44,0x20}, // 'c'
    {0x38,0x44,0x44,0x48,0x7F}, // 'd'
    {0x38,0x54,0x54,0x54,0x18}, // 'e'
    {0x08,0x7E,0x09,0x01,0x02}, // 'f'
    {0x0C,0x52,0x52,0x52,0x3E}, // 'g'
    {0x7F,0x08,0x04,0x04,0x78}, // 'h'
    {0x00,0x44,0x7D,0x40,0x00}, // 'i'
    {0x20,0x40,0x44,0x3D,0x00}, // 'j'
    {0x7F,0x10,0x28,0x44,0x00}, // 'k'
    {0x00,0x41,0x7F,0x40,0x00}, // 'l'
    {0x7C,0x04,0x18,0x04,0x78}, // 'm'
    {0x7C,0x08,0x04,0x04,0x78}, // 'n'
    {0x38,0x44,0x44,0x44,0x38}, // 'o'
    {0x7C,0x14,0x14,0x14,0x08}, // 'p'
    {0x08,0x14,0x14,0x18,0x7C}, // 'q'
    {0x7C,0x08,0x04,0x04,0x08}, // 'r'
    {0x48,0x54,0x54,0x54,0x20}, // 's'
    {0x04,0x3F,0x44,0x40,0x20}, // 't'
    {0x3C,0x40,0x40,0x20,0x7C}, // 'u'
    {0x1C,0x20,0x40,0x20,0x1C}, // 'v'
    {0x3C,0x40,0x30,0x40,0x3C}, // 'w'
    {0x44,0x28,0x10,0x28,0x44}, // 'x'
    {0x0C,0x50,0x50,0x50,0x3C}, // 'y'
    {0x44,0x64,0x54,0x4C,0x44}, // 'z'
};

// ---- Frame buffer ----
static uint8_t fb[OLED_FB_SIZE];       // drawn by the Display thread
static uint8_t dma_buf[OLED_FB_SIZE];  // copy of fb that DMA reads, so drawing the next
                                       // frame cannot change bytes that are still being sent

// Full-screen window: col 0-127, page 0-7. In horizontal mode the pointer then
// walks the 1024 data bytes in the same order as fb.
static const uint8_t FULL_WINDOW[6] = {0x21, 0x00, 0x7F, 0x22, 0x00, 0x07};

// ---- DMA (register level) ----
// mbed 6.13 does not use DMA for SPI on STM32 (stm_spi_api.c: "DMA usage is
// currently ignored"; SPI::transfer() runs on HAL_SPI_*_IT, one interrupt per byte),
// so DMA2 is set up here directly.
// SPI1_TX request = DMA2 Stream 3, Channel 3 (DMA2 request mapping; ST's STM32CubeF4
// SPI1 DMA examples use the same stream and channel).
static volatile bool dma_busy = false;
static volatile uint32_t dma_errors = 0;
static uint32_t dma_aborts = 0;

// 2-08: the DMA interrupt sets DMA_DONE; oled_flush_wait() sleeps on it instead of
// spinning, so the Sensor and Logger threads can run while a frame is being sent
static EventFlags dma_flags;
static const uint32_t DMA_DONE = 1u << 0;

static const uint32_t STREAM3_FLAGS = DMA_LIFCR_CTCIF3 | DMA_LIFCR_CHTIF3 | DMA_LIFCR_CTEIF3 |
                                      DMA_LIFCR_CDMEIF3 | DMA_LIFCR_CFEIF3;

static void dma2_stream3_isr() {
    uint32_t status = DMA2->LISR;
    DMA2->LIFCR = STREAM3_FLAGS;
    if (!(status & (DMA_LISR_TCIF3 | DMA_LISR_TEIF3))) return;
    if (status & DMA_LISR_TEIF3) dma_errors++;

    SPI1->CR2 &= ~SPI_CR2_TXDMAEN;
    // Transfer complete = DMA has written the last byte into DR; it may still be
    // in DR or the shift register. Wait TXE = 1, then BSY = 0, before ending the frame.
    while (!(SPI1->SR & SPI_SR_TXE)) {
    }
    while (SPI1->SR & SPI_SR_BSY) {
    }
    // RX was not read during the transfer, so OVR is set; reading DR then SR clears
    // it, and the next spi.write() starts with an empty receive buffer
    (void)SPI1->DR;
    (void)SPI1->SR;

    oled_cs = 1;
    dma_busy = false;
    dma_flags.set(DMA_DONE);
}

static void spi1_tx_dma_init() {
    RCC->AHB1ENR |= RCC_AHB1ENR_DMA2EN;
    (void)RCC->AHB1ENR;                    // read back so the clock is on before DMA2 is written

    DMA2_Stream3->CR = 0;
    while (DMA2_Stream3->CR & DMA_SxCR_EN) {
    }
    DMA2->LIFCR = STREAM3_FLAGS;
    DMA2_Stream3->PAR = (uint32_t)&SPI1->DR;
    DMA2_Stream3->FCR = 0;                 // direct mode (FIFO off)
    DMA2_Stream3->CR = (3u << DMA_SxCR_CHSEL_Pos)   // channel 3 = SPI1_TX
                     | DMA_SxCR_DIR_0               // memory -> peripheral
                     | DMA_SxCR_MINC                // next byte each time; DR address stays fixed
                     | DMA_SxCR_TCIE | DMA_SxCR_TEIE;
                                                    // PSIZE = MSIZE = 00: 8-bit

    NVIC_SetVector(DMA2_Stream3_IRQn, (uint32_t)&dma2_stream3_isr);
    NVIC_EnableIRQ(DMA2_Stream3_IRQn);
}

static void spi1_tx_dma_start(const uint8_t *buf, uint16_t len) {
    dma_flags.clear(DMA_DONE);             // cleared before the start, so a fast ISR cannot be missed
    dma_busy = true;
    DMA2->LIFCR = STREAM3_FLAGS;
    DMA2_Stream3->M0AR = (uint32_t)buf;
    DMA2_Stream3->NDTR = len;
    DMA2_Stream3->CR |= DMA_SxCR_EN;
    SPI1->CR2 |= SPI_CR2_TXDMAEN;          // TXE is already 1, so the first request goes out now
}

// ---- Low-level writes ----
void oled_write_command(uint8_t cmd) {
    oled_dc = 0;    // DC LOW = this byte is a command, not pixel data
    oled_cs = 0;    // CS LOW = start communication
    wait_us(1);     // wait for DC/CS signal to settle before clock starts
    spi.write(cmd);
    wait_us(1);     // hold before releasing CS
    oled_cs = 1;    // CS HIGH = end communication
}

void oled_write_data(uint8_t data) {
    oled_dc = 1;    // DC HIGH = this byte is pixel data, not a command
    oled_cs = 0;
    wait_us(1);
    spi.write(data);
    wait_us(1);
    oled_cs = 1;
}

// Commands in one CS window (modes B and C)
static void write_commands(const uint8_t *cmds, int len) {
    oled_dc = 0;
    oled_cs = 0;
    spi.write((const char *)cmds, len, NULL, 0);
    oled_cs = 1;
}

void oled_init() {
    oled_set_spi_frequency(1000000); // 1MHz: baseline known-good speed from Day06

    // Hardware reset: clears all internal registers to default state
    oled_res = 0;
    thread_sleep_for(100);
    oled_res = 1;
    thread_sleep_for(100);

    oled_write_command(0xAE); // display off: configure everything before turning on
    oled_write_command(0x20); // set memory addressing mode
    oled_write_command(0x00); // horizontal mode: pointer auto-wraps to next page after col 127

    // Full screen range (128 cols x 8 pages)
    oled_write_command(0x21); oled_write_command(0x00); oled_write_command(0x7F);   // col 0 to 127
    oled_write_command(0x22); oled_write_command(0x00); oled_write_command(0x07);   // page 0 to 7

    oled_write_command(0x8D); // Charge pump: internal boost circuit needed for pixels to light up
    oled_write_command(0x14); // Enable (0x10 = disable)

    oled_write_command(0x81); oled_write_command(0xFF); // Max contrast : 0xFF = max brightness
    oled_write_command(0xA1); // Segment remap: column 127 -> SEG0 (mirror left-right)
    oled_write_command(0xC8); // COM scan: remapped (bottom to top); with 0xA1 = rotate 180°
    oled_write_command(0xA6); // Normal display: bit 1 = pixel on, bit 0 = pixel off
    oled_write_command(0xAF); // Display on

    spi1_tx_dma_init();
}

void oled_set_spi_frequency(uint32_t hz) {
    // Only changes the SCLK rate; the OLED keeps its settings, no re-init needed
    oled_flush_wait();
    spi.frequency(hz);
    oled_cs = 1;    // CS starts low (DigitalOut default), so deselect the OLED
}

// ---- Drawing into the frame buffer ----
void oled_fb_clear() {
    memset(fb, 0, sizeof(fb));   // 0x00 = all 8 pixels off
}

void oled_fb_set_pixel(int x, int y) {
    if (x < 0 || x >= OLED_WIDTH || y < 0 || y >= OLED_HEIGHT) return;
    fb[(y / 8) * OLED_WIDTH + x] |= (uint8_t)(1 << (y % 8));
}

void oled_fb_draw_char(char c, uint8_t col, uint8_t page) {
    if (col > OLED_WIDTH - 6 || page >= OLED_HEIGHT / 8) return;   // glyph + spacing must fit
    if (c < 0x20 || c > 0x7A) c = ' ';  // font5x7 only defined up to 'z' = 0x7A; clamp out-of-range chars to space
    uint8_t *dst = &fb[page * OLED_WIDTH + col];
    memcpy(dst, font5x7[c - 0x20], 5);  // font table starts at 0x20 (space)
    dst[5] = 0x00;                      // 1px character spacing
}

void oled_fb_draw_string(const char *str, uint8_t col, uint8_t page) {
    while (*str && col <= 122) {    // stop at 122: last char ends at col 127 (122+5=127)
        oled_fb_draw_char(*str++, col, page);
        col += 6; // 5px glyph + 1px spacing
    }
}

// ---- Sending the frame buffer ----
void oled_flush_wait() {
    if (dma_busy) {
        dma_flags.wait_any(DMA_DONE);      // sleeps; clears the flag when it returns
    }
}

bool oled_flush_busy() {
    return dma_busy;
}

bool oled_flush_abort() {
    // Keep the DMA interrupt out while the stream is stopped by hand
    NVIC_DisableIRQ(DMA2_Stream3_IRQn);
    if (!dma_busy) {                       // finished just before we got here
        NVIC_EnableIRQ(DMA2_Stream3_IRQn);
        return false;
    }
    DMA2_Stream3->CR &= ~DMA_SxCR_EN;      // stop after the byte that is being moved now
    while (DMA2_Stream3->CR & DMA_SxCR_EN) {
    }
    DMA2->LIFCR = STREAM3_FLAGS;           // disabling sets TCIF3; clear it so the ISR does not run
    NVIC_ClearPendingIRQ(DMA2_Stream3_IRQn);

    // Same ending as the ISR: let the last byte leave the SPI, clear OVR, then raise CS
    SPI1->CR2 &= ~SPI_CR2_TXDMAEN;
    while (!(SPI1->SR & SPI_SR_TXE)) {
    }
    while (SPI1->SR & SPI_SR_BSY) {
    }
    (void)SPI1->DR;
    (void)SPI1->SR;
    oled_cs = 1;

    dma_busy = false;
    dma_flags.set(DMA_DONE);
    dma_aborts++;
    NVIC_EnableIRQ(DMA2_Stream3_IRQn);
    return true;
}

uint32_t oled_dma_error_count() {
    return dma_errors;
}

uint32_t oled_dma_abort_count() {
    return dma_aborts;
}

void oled_flush() {
    oled_flush_wait();   // the SPI must not be used while a DMA transfer is running

    write_commands(FULL_WINDOW, sizeof(FULL_WINDOW));
    memcpy(dma_buf, fb, sizeof(fb));
    oled_dc = 1;
    oled_cs = 0;
    spi1_tx_dma_start(dma_buf, OLED_FB_SIZE);   // CS goes high in dma2_stream3_isr()
}
