#include "mbed.h"
#include "lsm6ds3.h"
#include "oled_ssd1306.h"
#include <math.h>
#include <string.h>

// Same console as Phase 2-05: the UART log is kept so OLED values can be cross-checked
FileHandle *mbed::mbed_override_console(int) {
    static BufferedSerial console(USBTX, USBRX, 115200);
    return &console;
}

// How the loop waits between frames:
//   false: sleep_for(50 ms). A touch is only handled at the top of the next loop.
//   true : wait on a thread flag that the touch ISR sets. A touch during the wait ends it at once.
static const bool WAKE_ON_TOUCH = true;

// I2C1: mbed takes the pins in (SDA, SCL) order
static I2C i2c(PB_9, PB_8);

// USER button (PC13): pressing it makes the current pose the new 0 deg (same as 2-05)
static InterruptIn zero_button(BUTTON1);
static volatile bool zero_requested = false;

static void on_zero_button() {
    zero_requested = true;
}

// TTP223 I/O on PB5 (Arduino D4), direct mode, active high: HIGH while touched.
// Push-pull output; the pull-down only keeps the pin low if the module is unplugged.
static InterruptIn touch(PB_5, PullDown);
static volatile uint32_t touch_count = 0;
static osThreadId_t main_thread;
static const uint32_t TOUCH_FLAG = 1u << 0;

// Software latency measurement: the ISR stamps the time and whether the loop was
// waiting; the main loop prints (page change start - stamp) in us
static Timer uptime;
static volatile uint32_t touch_us = 0;
static volatile bool loop_waiting = false;
static volatile bool touch_in_wait = false;

static uint32_t now_us() {
    return (uint32_t)chrono::duration_cast<chrono::microseconds>(uptime.elapsed_time()).count();
}

// ISR counts the touch and wakes the main thread; the page is redrawn in the main loop.
// osThreadFlagsSet() may be called from an ISR (CMSIS-RTOS2). sleep_for() ignores the flag.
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

// ---- Pages ----
static const int PAGE_COUNT = 2;
static const int PAGE_TILT = 0;               // 2-05: angles + bubble level
static const int PAGE_IMU  = 1;               // 2-04: accel + gyro

static const int OLED_COLS = 21;              // 128 px / 6 px per char
static const int TEXT_COLS = 10;              // tilt page: text in the left 60 px

// ---- Bubble level (same as 2-05): right 64 x 64 px of the tilt page ----
static const int LEVEL_COL = 64;
static const int LEVEL_SIZE = 64;
static const int LEVEL_PAGES = LEVEL_SIZE / 8;

static const int CX = 32, CY = 32;
static const int OUTER_R = 30;
static const int BUBBLE_R = 4;
static const int MAX_OFFSET = OUTER_R - BUBBLE_R;
static const float FULL_SCALE_DEG = 30.0f;
static const float PX_PER_DEG = MAX_OFFSET / FULL_SCALE_DEG;
static const int RING_R = 9;

// byte [page * 64 + x], bit n = row (page * 8 + n), same layout as the SSD1306 RAM
static uint8_t level_fb[LEVEL_PAGES * LEVEL_SIZE];

static void fb_set_pixel(int x, int y) {
    if (x < 0 || x >= LEVEL_SIZE || y < 0 || y >= LEVEL_SIZE) return;
    level_fb[(y / 8) * LEVEL_SIZE + x] |= (uint8_t)(1 << (y % 8));
}

static void fb_draw_circle(int cx, int cy, int r) {
    int x = r, y = 0, err = 1 - r;
    while (x >= y) {
        fb_set_pixel(cx + x, cy + y); fb_set_pixel(cx - x, cy + y);
        fb_set_pixel(cx + x, cy - y); fb_set_pixel(cx - x, cy - y);
        fb_set_pixel(cx + y, cy + x); fb_set_pixel(cx - y, cy + x);
        fb_set_pixel(cx + y, cy - x); fb_set_pixel(cx - y, cy - x);
        y++;
        if (err < 0) {
            err += 2 * y + 1;
        } else {
            x--;
            err += 2 * (y - x) + 1;
        }
    }
}

static void fb_fill_circle(int cx, int cy, int r) {
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++)
            if (dx * dx + dy * dy <= r * r + r) fb_set_pixel(cx + dx, cy + dy);
}

static void draw_level(float roll, float pitch) {
    memset(level_fb, 0, sizeof(level_fb));

    fb_draw_circle(CX, CY, OUTER_R);
    fb_draw_circle(CX, CY, RING_R);
    for (int i = OUTER_R - 3; i < OUTER_R; i++) {
        fb_set_pixel(CX + i, CY); fb_set_pixel(CX - i, CY);
        fb_set_pixel(CX, CY + i); fb_set_pixel(CX, CY - i);
    }

    float bx = -roll * PX_PER_DEG;
    float by = pitch * PX_PER_DEG;
    float dist = sqrtf(bx * bx + by * by);
    if (dist > MAX_OFFSET) {
        bx *= MAX_OFFSET / dist;
        by *= MAX_OFFSET / dist;
    }
    fb_fill_circle(CX + (int)lroundf(bx), CY + (int)lroundf(by), BUBBLE_R);

    oled_draw_bitmap(level_fb, LEVEL_COL, 0, LEVEL_SIZE, LEVEL_PAGES);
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
    oled_draw_string(row, 0, page);
}

static void draw_ref(float roll0, float pitch0) {
    draw_angle_row(6, "R", roll0);
    draw_angle_row(7, "P", pitch0);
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

    oled_draw_string(row, 0, page);
}

// Title row on both pages: name at col 0, "n/2" at cols 7-9 so it stays in the
// same place when the page flips (the right half of the tilt page is the level)
static void draw_title(const char *name, int page) {
    char row[TEXT_COLS + 1];
    char field[8];
    blank_row(row, TEXT_COLS);
    memcpy(row, name, strlen(name));
    snprintf(field, sizeof(field), "%d/%d", page + 1, PAGE_COUNT);
    put_right(row, TEXT_COLS - 1, field);
    oled_draw_string(row, 0, 0);
}

// Clear and draw the parts of a page that do not change every frame.
// oled_clear() is the first SPI transfer after a page change (the LA end point).
static void draw_page_static(int page, float roll0, float pitch0) {
    oled_clear();
    if (page == PAGE_TILT) {
        draw_title("TILT", page);
        oled_draw_string("[deg]", 0, 1);
        oled_draw_string("Ref (USER)", 0, 5);
        draw_ref(roll0, pitch0);
    } else {
        draw_title("IMU", page);
        oled_draw_string("ACC[mg]   GYR[dps]", 0, 1);
    }
}

int main() {
    main_thread = ThisThread::get_id();
    uptime.start();

    oled_init();                          // runs at 1MHz during reset/init
    oled_set_spi_frequency(OLED_SPI_HZ);
    oled_clear();

    i2c.frequency(100000);
    lsm6ds3_init(i2c);

    bool ok = lsm6ds3_configure();
    printf("\r\n[UI] config %s, wake on touch %s\r\n", ok ? "OK" : "FAIL", WAKE_ON_TOUCH ? "ON" : "OFF");
    if (!ok) {
        oled_draw_string("IMU config FAIL", 0, 0);
        while (true) {
            ThisThread::sleep_for(1s);
        }
    }

    float roll0 = 0.0f, pitch0 = 0.0f;
    int page = PAGE_TILT;
    draw_page_static(page, roll0, pitch0);

    zero_button.fall(&on_zero_button);    // button pulls PC13 low when pressed
    touch.rise(&on_touch);                // one rising edge per touch, so a long touch flips once

    while (true) {
        // The page follows the touch count, so touches between two checks are not lost:
        // two quick touches return to the same page
        uint32_t n = touch_count;
        int want = (int)(n % PAGE_COUNT);
        if (want != page) {
            uint32_t latency = now_us() - touch_us;   // stamp of the latest touch
            bool in_wait = touch_in_wait;
            page = want;
            draw_page_static(page, roll0, pitch0);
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
            roll0 = roll_abs;
            pitch0 = pitch_abs;
            char r[12], p[12];
            format_deg(r, sizeof(r), roll0);
            format_deg(p, sizeof(p), pitch0);
            printf("[UI] zero set: roll %s pitch %s\r\n", r, p);
            if (page == PAGE_TILT) draw_ref(roll0, pitch0);
        }

        float roll  = wrap_180(roll_abs - roll0);
        float pitch = pitch_abs - pitch0;

        int32_t ax = raw_to_mg(raw.ax),   ay = raw_to_mg(raw.ay),   az = raw_to_mg(raw.az);
        int32_t gx = raw_to_mdps(raw.gx), gy = raw_to_mdps(raw.gy), gz = raw_to_mdps(raw.gz);

        char r[12], p[12];
        format_deg(r, sizeof(r), roll);
        format_deg(p, sizeof(p), pitch);
        printf("P%d Roll %s Pitch %s  A[mg] %ld %ld %ld  G[mdps] %ld %ld %ld\r\n",
               page + 1, r, p, ax, ay, az, gx, gy, gz);

        if (page == PAGE_TILT) {
            draw_angle_row(2, "R", roll);
            draw_angle_row(3, "P", pitch);
            draw_level(roll, pitch);
        } else {
            draw_axis_row(2, 'X', ax, gx);
            draw_axis_row(3, 'Y', ay, gy);
            draw_axis_row(4, 'Z', az, gz);
        }

        loop_waiting = true;
        if (WAKE_ON_TOUCH) {
            // Returns early when the touch ISR sets the flag. A flag set during the
            // frame above is still pending, so the wait returns at once.
            ThisThread::flags_wait_any_for(TOUCH_FLAG, 50ms);
        } else {
            ThisThread::sleep_for(50ms);
        }
        loop_waiting = false;
    }
}
