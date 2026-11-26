#include "mbed.h"
#include "lsm6ds3.h"
#include "oled_ssd1306.h"
#include <math.h>
#include <string.h>

// Same console as Phase 2-06
FileHandle *mbed::mbed_override_console(int) {
    static BufferedSerial console(USBTX, USBRX, 115200);
    return &console;
}

// How each frame is sent to the OLED (see oled_ssd1306.h):
//   OLED_FLUSH_PER_BYTE: A, one CS window per byte, like 2-06 (baseline)
//   OLED_FLUSH_BLOCK   : B, one CS window, CPU sends every byte
//   OLED_FLUSH_DMA     : C, one CS window, DMA sends, the loop goes on at once
static const OledFlushMode FLUSH_MODE = OLED_FLUSH_DMA;

// I2C1: mbed takes the pins in (SDA, SCL) order
static I2C i2c(PB_9, PB_8);

// BUSY marker on PA8 (Arduino D7) for the LA: HIGH while the loop works on a
// frame, LOW while it waits for the next one. In mode C the SPI keeps sending
// after BUSY goes LOW.
static DigitalOut busy(PA_8, 1);

// USER button (PC13): pressing it makes the current pose the new 0 deg (same as 2-05)
static InterruptIn zero_button(BUTTON1);
static volatile bool zero_requested = false;

static void on_zero_button() {
    zero_requested = true;
}

// TTP223 I/O on PB5 (Arduino D4), direct mode, active high (same as 2-06)
static InterruptIn touch(PB_5, PullDown);
static volatile uint32_t touch_count = 0;
static osThreadId_t main_thread;
static const uint32_t TOUCH_FLAG = 1u << 0;

// Software timing: the ISR stamps the touch time and whether the loop was waiting
static Timer uptime;
static volatile uint32_t touch_us = 0;
static volatile bool loop_waiting = false;
static volatile bool touch_in_wait = false;

static uint32_t now_us() {
    return (uint32_t)chrono::duration_cast<chrono::microseconds>(uptime.elapsed_time()).count();
}

static void on_touch() {
    touch_us = now_us();
    touch_in_wait = loop_waiting;
    touch_count++;
    osThreadFlagsSet(main_thread, TOUCH_FLAG);
}

// +-2g / +-250dps sensitivity (datasheet Rev 10, Table 3): 0.061 mg/LSB, 8.75 mdps/LSB
static int32_t raw_to_mg(int16_t raw)   { return (int32_t)raw * 61 / 1000; }
static int32_t raw_to_mdps(int16_t raw) { return (int32_t)raw * 875 / 100; }

// 8MHz setting = 5.63MHz actual, the fastest one inside the SSD1306 t_cycle spec (Phase 2-01)
static const uint32_t OLED_SPI_HZ = 8000000;

static const float RAD_TO_DEG = 57.2957795f;

// ---- Pages (same as 2-06) ----
static const int PAGE_COUNT = 2;
static const int PAGE_TILT = 0;               // 2-05: angles + bubble level
static const int PAGE_IMU  = 1;               // 2-04: accel + gyro

static const int OLED_COLS = 21;              // 128 px / 6 px per char
static const int TEXT_COLS = 10;              // tilt page: text in the left 60 px

// ---- Bubble level (same as 2-05): right 64 x 64 px of the tilt page ----
static const int LEVEL_COL = 64;
static const int LEVEL_SIZE = 64;

static const int CX = 32, CY = 32;
static const int OUTER_R = 30;
static const int BUBBLE_R = 4;
static const int MAX_OFFSET = OUTER_R - BUBBLE_R;
static const float FULL_SCALE_DEG = 30.0f;
static const float PX_PER_DEG = MAX_OFFSET / FULL_SCALE_DEG;
static const int RING_R = 9;

// x, y inside the 64 x 64 level area; clipped to the area like 2-05
static void level_pixel(int x, int y) {
    if (x < 0 || x >= LEVEL_SIZE || y < 0 || y >= LEVEL_SIZE) return;
    oled_fb_set_pixel(LEVEL_COL + x, y);
}

static void level_circle(int cx, int cy, int r) {
    int x = r, y = 0, err = 1 - r;
    while (x >= y) {
        level_pixel(cx + x, cy + y); level_pixel(cx - x, cy + y);
        level_pixel(cx + x, cy - y); level_pixel(cx - x, cy - y);
        level_pixel(cx + y, cy + x); level_pixel(cx - y, cy + x);
        level_pixel(cx + y, cy - x); level_pixel(cx - y, cy - x);
        y++;
        if (err < 0) {
            err += 2 * y + 1;
        } else {
            x--;
            err += 2 * (y - x) + 1;
        }
    }
}

static void level_fill_circle(int cx, int cy, int r) {
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++)
            if (dx * dx + dy * dy <= r * r + r) level_pixel(cx + dx, cy + dy);
}

static void draw_level(float roll, float pitch) {
    level_circle(CX, CY, OUTER_R);
    level_circle(CX, CY, RING_R);
    for (int i = OUTER_R - 3; i < OUTER_R; i++) {
        level_pixel(CX + i, CY); level_pixel(CX - i, CY);
        level_pixel(CX, CY + i); level_pixel(CX, CY - i);
    }

    float bx = -roll * PX_PER_DEG;
    float by = pitch * PX_PER_DEG;
    float dist = sqrtf(bx * bx + by * by);
    if (dist > MAX_OFFSET) {
        bx *= MAX_OFFSET / dist;
        by *= MAX_OFFSET / dist;
    }
    level_fill_circle(CX + (int)lroundf(bx), CY + (int)lroundf(by), BUBBLE_R);
}

static void raw_to_tilt(const Lsm6ds3Raw &raw, float *roll, float *pitch) {
    float ax = raw.ax, ay = raw.ay, az = raw.az;
    *roll  = atan2f(ay, az) * RAD_TO_DEG;
    *pitch = atan2f(-ax, sqrtf(ay * ay + az * az)) * RAD_TO_DEG;
}

static float wrap_180(float deg) {
    if (deg > 180.0f)   deg -= 360.0f;
    if (deg <= -180.0f) deg += 360.0f;
    return deg;
}

// Integer tenths -> "-12.3". minimal-printf has no %f.
static void format_tenths(char *out, size_t size, int32_t tenths) {
    int32_t abs_tenths = tenths < 0 ? -tenths : tenths;
    snprintf(out, size, "%s%ld.%ld", tenths < 0 ? "-" : "", abs_tenths / 10, abs_tenths % 10);
}

static void format_deg(char *out, size_t size, float deg) {
    format_tenths(out, size, (int32_t)lroundf(deg * 10.0f));
}

// Copy s so that its last char lands on end_col (right-aligned); %s has no width in minimal-printf
static void put_right(char *row, int end_col, const char *s) {
    int len = strlen(s);
    memcpy(&row[end_col - len + 1], s, len);
}

static void blank_row(char *row, int cols) {
    memset(row, ' ', cols);
    row[cols] = '\0';
}

// Tilt page: one 10-char row, e.g. "R    -12.3"
static void draw_angle_row(uint8_t page, const char *label, float deg) {
    char row[TEXT_COLS + 1];
    char field[12];
    blank_row(row, TEXT_COLS);
    memcpy(row, label, strlen(label));
    format_deg(field, sizeof(field), deg);
    put_right(row, TEXT_COLS - 1, field);
    oled_fb_draw_string(row, 0, page);
}

// IMU page: one 21-char row, e.g. "X    31   X   2.2" (same columns as 2-04)
static void draw_axis_row(uint8_t page, char axis, int32_t mg, int32_t mdps) {
    char row[OLED_COLS + 1];
    char field[12];
    blank_row(row, OLED_COLS);

    row[0] = axis;
    snprintf(field, sizeof(field), "%ld", mg);
    put_right(row, 6, field);

    row[10] = axis;
    format_tenths(field, sizeof(field), mdps / 100);   // truncates toward 0, like 2-04
    put_right(row, 17, field);

    oled_fb_draw_string(row, 0, page);
}

// Title row on both pages: name at col 0, "n/2" at cols 7-9 (same as 2-06)
static void draw_title(const char *name, int page) {
    char row[TEXT_COLS + 1];
    char field[8];
    blank_row(row, TEXT_COLS);
    memcpy(row, name, strlen(name));
    snprintf(field, sizeof(field), "%d/%d", page + 1, PAGE_COUNT);
    put_right(row, TEXT_COLS - 1, field);
    oled_fb_draw_string(row, 0, 0);
}

// Everything one frame shows; the page change redraws with the last values
struct View {
    float roll, pitch;          // relative to the reference
    float roll0, pitch0;        // reference set by USER
    int32_t a_mg[3], g_mdps[3];
};

// Draw the whole page into the frame buffer. Same layout as 2-06; the difference
// is that every frame now sends all 1024 bytes instead of only the changed rows.
static void draw_frame(int page, const View &v) {
    oled_fb_clear();
    if (page == PAGE_TILT) {
        draw_title("TILT", page);
        oled_fb_draw_string("[deg]", 0, 1);
        draw_angle_row(2, "R", v.roll);
        draw_angle_row(3, "P", v.pitch);
        oled_fb_draw_string("Ref (USER)", 0, 5);
        draw_angle_row(6, "R", v.roll0);
        draw_angle_row(7, "P", v.pitch0);
        draw_level(v.roll, v.pitch);
    } else {
        draw_title("IMU", page);
        oled_fb_draw_string("ACC[mg]   GYR[dps]", 0, 1);
        draw_axis_row(2, 'X', v.a_mg[0], v.g_mdps[0]);
        draw_axis_row(3, 'Y', v.a_mg[1], v.g_mdps[1]);
        draw_axis_row(4, 'Z', v.a_mg[2], v.g_mdps[2]);
    }
}

// Per-frame CPU time, printed as an average every STAT_FRAMES frames:
//   flush = time inside oled_flush() (the CPU is blocked for this long)
//   busy  = loop wake-up -> start of the wait (what BUSY shows on the LA)
static const int STAT_FRAMES = 20;

struct Stat {
    uint32_t sum, max;
    void add(uint32_t x) { sum += x; if (x > max) max = x; }
};

int main() {
    main_thread = ThisThread::get_id();
    uptime.start();

    oled_init();                          // runs at 1MHz during reset/init
    oled_set_spi_frequency(OLED_SPI_HZ);
    oled_set_flush_mode(FLUSH_MODE);
    oled_fb_clear();
    oled_flush();

    i2c.frequency(100000);
    lsm6ds3_init(i2c);

    bool ok = lsm6ds3_configure();
    printf("\r\n[UI] config %s, flush mode %s\r\n", ok ? "OK" : "FAIL", oled_flush_mode_name(FLUSH_MODE));
    if (!ok) {
        oled_fb_draw_string("IMU config FAIL", 0, 0);
        oled_flush();
        while (true) {
            ThisThread::sleep_for(1s);
        }
    }

    View v = {};
    int page = PAGE_TILT;
    draw_frame(page, v);
    oled_flush();

    zero_button.fall(&on_zero_button);    // button pulls PC13 low when pressed
    touch.rise(&on_touch);                // one rising edge per touch, so a long touch flips once

    Stat flush_stat = {0, 0}, busy_stat = {0, 0};
    int frames = 0;

    while (true) {
        uint32_t t_wake = now_us();

        // Page change: redraw at once with the last values (like 2-06), before
        // waiting for new IMU data
        uint32_t n = touch_count;
        int want = (int)(n % PAGE_COUNT);
        if (want != page) {
            uint32_t latency = now_us() - touch_us;   // stamp of the latest touch
            bool in_wait = touch_in_wait;
            page = want;
            draw_frame(page, v);
            oled_flush();
            printf("[UI] page %d (touch %lu) latency %lu us, touched while %s\r\n",
                   page + 1, n, latency, in_wait ? "waiting" : "busy");
        }

        while (!lsm6ds3_data_ready()) {
        }

        Lsm6ds3Raw raw;
        if (!lsm6ds3_read_raw(&raw)) {
            printf("[UI] read FAIL\r\n");
            ThisThread::sleep_for(100ms);
            continue;
        }

        float roll_abs, pitch_abs;
        raw_to_tilt(raw, &roll_abs, &pitch_abs);

        if (zero_requested) {
            zero_requested = false;
            v.roll0 = roll_abs;
            v.pitch0 = pitch_abs;
            char r[12], p[12];
            format_deg(r, sizeof(r), v.roll0);
            format_deg(p, sizeof(p), v.pitch0);
            printf("[UI] zero set: roll %s pitch %s\r\n", r, p);
        }

        v.roll  = wrap_180(roll_abs - v.roll0);
        v.pitch = pitch_abs - v.pitch0;
        v.a_mg[0] = raw_to_mg(raw.ax);   v.a_mg[1] = raw_to_mg(raw.ay);   v.a_mg[2] = raw_to_mg(raw.az);
        v.g_mdps[0] = raw_to_mdps(raw.gx); v.g_mdps[1] = raw_to_mdps(raw.gy); v.g_mdps[2] = raw_to_mdps(raw.gz);

        char r[12], p[12];
        format_deg(r, sizeof(r), v.roll);
        format_deg(p, sizeof(p), v.pitch);
        printf("P%d Roll %s Pitch %s  A[mg] %ld %ld %ld  G[mdps] %ld %ld %ld\r\n",
               page + 1, r, p, v.a_mg[0], v.a_mg[1], v.a_mg[2], v.g_mdps[0], v.g_mdps[1], v.g_mdps[2]);

        draw_frame(page, v);
        uint32_t t_flush = now_us();
        oled_flush();
        uint32_t t_done = now_us();

        flush_stat.add(t_done - t_flush);
        busy_stat.add(t_done - t_wake);
        if (++frames == STAT_FRAMES) {
            printf("[T] %s: flush avg %lu max %lu us, busy avg %lu max %lu us, DMA errors %lu\r\n",
                   oled_flush_mode_name(FLUSH_MODE),
                   flush_stat.sum / STAT_FRAMES, flush_stat.max,
                   busy_stat.sum / STAT_FRAMES, busy_stat.max, oled_dma_error_count());
            flush_stat = {0, 0};
            busy_stat = {0, 0};
            frames = 0;
        }

        busy = 0;
        loop_waiting = true;
        // Returns early when the touch ISR sets the flag (2-06 WAKE_ON_TOUCH = true)
        ThisThread::flags_wait_any_for(TOUCH_FLAG, 50ms);
        loop_waiting = false;
        busy = 1;
    }
}
