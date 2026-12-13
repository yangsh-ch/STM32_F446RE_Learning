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

// Phase 2-08: the 2-07 main loop split into three threads (mbed OS 6 RTOS = Keil RTX5,
// CMSIS-RTOS2 API):
//   Display (above normal): page change on touch, and one frame per new sample (DMA)
//   Sensor  (normal)      : every 50 ms, read the IMU and work out the angles
//   Logger  (below normal): the only thread that uses printf
// Sensor -> Display and Sensor/Display -> Logger go through Mail queues; no thread
// writes a variable that another thread reads, except the volatile counters below.

// What a page change does when the previous frame is still being sent by DMA:
//   false: wait until it ends (up to about 1.45 ms), like 2-07
//   true : stop it at once (oled_flush_abort()), the old page is not needed any more
static const bool ABORT_OLD_FRAME = true;

// What a new sample does when a frame is still being sent by DMA (right after a page change):
//   false: Display sleeps until it ends (up to about 1.45 ms); a touch in that time waits too
//   true : skip this sample and keep its values; the next one comes 50 ms later
static const bool SKIP_SAMPLE_WHEN_BUSY = true;

// I2C1: mbed takes the pins in (SDA, SCL) order
static I2C i2c(PB_9, PB_8);

// LA markers (HIGH while the thread works on one pass; a pass can be pre-empted):
static DigitalOut sensor_mark(PA_8, 0);    // Arduino D7, LA D7 (was BUSY in 2-07)
static DigitalOut display_mark(PA_10, 0);  // Arduino D2, LA D1 (the SDA probe moves here)

static Thread display_thread(osPriorityAboveNormal, 4096, nullptr, "display");
static Thread sensor_thread(osPriorityNormal, 4096, nullptr, "sensor");
static Thread logger_thread(osPriorityBelowNormal, 4096, nullptr, "logger");

static const uint32_t TOUCH_FLAG = 1u << 0;   // Display thread flags
static const uint32_t DATA_FLAG  = 1u << 1;

static const auto SENSOR_PERIOD = 50ms;       // 20 Hz, about the 2-07 rate (52 ms)

// USER button (PC13): pressing it makes the current pose the new 0 deg (same as 2-05)
static InterruptIn zero_button(BUTTON1);
static volatile bool zero_requested = false;

static void on_zero_button() {
    zero_requested = true;
}

// Software timing (printed by the Logger)
static Timer uptime;

static uint32_t now_us() {
    return (uint32_t)chrono::duration_cast<chrono::microseconds>(uptime.elapsed_time()).count();
}

// TTP223 I/O on PB5 (Arduino D4), direct mode, active high (same as 2-06).
// The ISR stamps the time and which threads were working, then wakes Display.
static InterruptIn touch(PB_5, PullDown);
static volatile uint32_t touch_count = 0;
static volatile uint32_t touch_us = 0;
static volatile uint8_t touch_state = 0;      // bit 0: Sensor working, bit 1: Display working

static void on_touch() {
    touch_us = now_us();
    touch_state = (sensor_mark.read() ? 1 : 0) | (display_mark.read() ? 2 : 0);
    touch_count++;
    display_thread.flags_set(TOUCH_FLAG);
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

// ---- Messages between threads ----
static Mail<View, 4> view_mail;               // Sensor -> Display, one sample each

enum LogKind { LOG_VALUES, LOG_PAGE, LOG_ZERO, LOG_READ_FAIL, LOG_DISPLAY_STATS, LOG_SENSOR_STATS };

struct LogMsg {
    LogKind kind;
    int page;
    View v;
    uint32_t n[7];
};
static Mail<LogMsg, 16> log_mail;             // Sensor / Display -> Logger

static volatile uint32_t view_dropped = 0;    // Display did not take the samples in time
static volatile uint32_t log_dropped = 0;     // Logger could not keep up
static volatile int current_page = PAGE_TILT; // written by Display, read by Sensor for the log

static void post_log(const LogMsg &msg) {
    LogMsg *m = log_mail.try_alloc();
    if (m == nullptr) {
        log_dropped++;
        return;
    }
    *m = msg;
    log_mail.put(m);
}

// Average and max over STAT_FRAMES passes
static const int STAT_FRAMES = 20;

struct Stat {
    uint32_t sum, max;
    void add(uint32_t x) { sum += x; if (x > max) max = x; }
};

// ---- Display thread ----
// Wakes on a touch or a new sample. A page change is drawn first with the last values,
// then the new sample (if any) is drawn and sent, unless SKIP_SAMPLE_WHEN_BUSY skips it.
static void display_main() {
    View v = {};
    int page = PAGE_TILT;
    Stat flush_stat = {0, 0}, busy_stat = {0, 0};
    int frames = 0;
    uint32_t skipped = 0;   // samples not drawn because a frame was still being sent

    while (true) {
        uint32_t flags = ThisThread::flags_wait_any(TOUCH_FLAG | DATA_FLAG);
        display_mark = 1;
        uint32_t t_wake = now_us();

        if (flags & TOUCH_FLAG) {
            uint32_t n = touch_count;
            int want = (int)(n % PAGE_COUNT);
            if (want != page) {
                uint32_t t_touch = touch_us;
                uint8_t state = touch_state;
                page = want;
                current_page = page;
                bool stopped = ABORT_OLD_FRAME && oled_flush_abort();
                draw_frame(page, v);
                oled_flush();
                LogMsg m = {};
                m.kind = LOG_PAGE;
                m.page = page;
                m.n[0] = n;
                m.n[1] = now_us() - t_touch;   // touch -> new page handed to DMA
                m.n[2] = state;
                m.n[3] = stopped;
                post_log(m);
            }
        }

        bool got = false;
        View *s;
        while ((s = view_mail.try_get()) != nullptr) {   // keep only the newest sample
            v = *s;
            view_mail.free(s);
            got = true;
        }
        if (got && SKIP_SAMPLE_WHEN_BUSY && oled_flush_busy()) {
            // The page-change frame is still being sent. Waiting for it here would hold
            // up a touch that comes in the meantime, so this sample is not drawn; v keeps
            // its values and the next sample is drawn as usual.
            skipped++;
            got = false;
        }
        if (got) {
            draw_frame(page, v);
            uint32_t t_flush = now_us();
            oled_flush();
            uint32_t t_done = now_us();
            flush_stat.add(t_done - t_flush);
            busy_stat.add(t_done - t_wake);
            if (++frames == STAT_FRAMES) {
                LogMsg m = {};
                m.kind = LOG_DISPLAY_STATS;
                m.n[0] = flush_stat.sum / STAT_FRAMES;
                m.n[1] = flush_stat.max;
                m.n[2] = busy_stat.sum / STAT_FRAMES;
                m.n[3] = busy_stat.max;
                m.n[4] = oled_dma_error_count();
                m.n[5] = oled_dma_abort_count();
                m.n[6] = skipped;
                post_log(m);
                flush_stat = {0, 0};
                busy_stat = {0, 0};
                frames = 0;
            }
        }
        display_mark = 0;
    }
}

// ---- Sensor thread ----
static void sensor_main() {
    View v = {};
    Stat busy_stat = {0, 0};
    int passes = 0;
    auto next = Kernel::Clock::now();

    while (true) {
        next += SENSOR_PERIOD;
        sensor_mark = 1;
        uint32_t t_wake = now_us();

        while (!lsm6ds3_data_ready()) {
        }
        Lsm6ds3Raw raw;
        if (!lsm6ds3_read_raw(&raw)) {
            LogMsg m = {};
            m.kind = LOG_READ_FAIL;
            post_log(m);
            sensor_mark = 0;
            ThisThread::sleep_until(next);
            continue;
        }

        float roll_abs, pitch_abs;
        raw_to_tilt(raw, &roll_abs, &pitch_abs);

        if (zero_requested) {
            zero_requested = false;
            v.roll0 = roll_abs;
            v.pitch0 = pitch_abs;
            LogMsg m = {};
            m.kind = LOG_ZERO;
            m.v = v;
            post_log(m);
        }

        v.roll  = wrap_180(roll_abs - v.roll0);
        v.pitch = pitch_abs - v.pitch0;
        v.a_mg[0] = raw_to_mg(raw.ax);   v.a_mg[1] = raw_to_mg(raw.ay);   v.a_mg[2] = raw_to_mg(raw.az);
        v.g_mdps[0] = raw_to_mdps(raw.gx); v.g_mdps[1] = raw_to_mdps(raw.gy); v.g_mdps[2] = raw_to_mdps(raw.gz);

        View *s = view_mail.try_alloc();
        if (s != nullptr) {
            *s = v;
            view_mail.put(s);
        } else {
            view_dropped++;
        }

        LogMsg m = {};
        m.kind = LOG_VALUES;
        m.page = current_page;
        m.v = v;
        post_log(m);

        busy_stat.add(now_us() - t_wake);
        if (++passes == STAT_FRAMES) {
            LogMsg t = {};
            t.kind = LOG_SENSOR_STATS;
            t.n[0] = busy_stat.sum / STAT_FRAMES;
            t.n[1] = busy_stat.max;
            t.n[2] = view_dropped;
            t.n[3] = log_dropped;
            post_log(t);
            busy_stat = {0, 0};
            passes = 0;
        }

        // Display has a higher priority and runs as soon as the flag is set, so the flag is
        // set after the marker goes LOW: DISP inside SENSOR on the LA then always means
        // that a touch pre-empted this pass
        sensor_mark = 0;
        display_thread.flags_set(DATA_FLAG);
        ThisThread::sleep_until(next);
    }
}

// ---- Logger thread: the only printf after start-up ----
static const char *state_name(uint32_t state) {
    switch (state) {
        case 0: return "idle";
        case 1: return "sensor";
        case 2: return "display";
        default: return "sensor+display";
    }
}

static void logger_main() {
    while (true) {
        LogMsg *m = log_mail.try_get_for(Kernel::wait_for_u32_forever);
        if (m == nullptr) continue;
        char r[12], p[12];
        switch (m->kind) {
            case LOG_VALUES:
                format_deg(r, sizeof(r), m->v.roll);
                format_deg(p, sizeof(p), m->v.pitch);
                printf("P%d Roll %s Pitch %s  A[mg] %ld %ld %ld  G[mdps] %ld %ld %ld\r\n",
                       m->page + 1, r, p, m->v.a_mg[0], m->v.a_mg[1], m->v.a_mg[2],
                       m->v.g_mdps[0], m->v.g_mdps[1], m->v.g_mdps[2]);
                break;
            case LOG_PAGE:
                printf("[UI] page %d (touch %lu) latency %lu us, touched while %s%s\r\n",
                       m->page + 1, m->n[0], m->n[1], state_name(m->n[2]),
                       m->n[3] ? ", old frame stopped" : "");
                break;
            case LOG_ZERO:
                format_deg(r, sizeof(r), m->v.roll0);
                format_deg(p, sizeof(p), m->v.pitch0);
                printf("[UI] zero set: roll %s pitch %s\r\n", r, p);
                break;
            case LOG_READ_FAIL:
                printf("[UI] read FAIL\r\n");
                break;
            case LOG_DISPLAY_STATS:
                printf("[T] display: flush avg %lu max %lu us, busy avg %lu max %lu us, DMA errors %lu, stopped %lu, skipped %lu\r\n",
                       m->n[0], m->n[1], m->n[2], m->n[3], m->n[4], m->n[5], m->n[6]);
                break;
            case LOG_SENSOR_STATS:
                printf("[T] sensor: busy avg %lu max %lu us, dropped samples %lu, dropped logs %lu\r\n",
                       m->n[0], m->n[1], m->n[2], m->n[3]);
                break;
        }
        log_mail.free(m);
    }
}

int main() {
    uptime.start();

    oled_init();                          // runs at 1MHz during reset/init
    oled_set_spi_frequency(OLED_SPI_HZ);

    i2c.frequency(100000);
    lsm6ds3_init(i2c);

    bool ok = lsm6ds3_configure();
    printf("\r\n[UI] config %s, 3 threads, page change: %s, busy sample: %s\r\n", ok ? "OK" : "FAIL",
           ABORT_OLD_FRAME ? "stop old frame" : "wait for old frame",
           SKIP_SAMPLE_WHEN_BUSY ? "skip" : "wait");
    if (!ok) {
        oled_fb_clear();
        oled_fb_draw_string("IMU config FAIL", 0, 0);
        oled_flush();
        while (true) {
            ThisThread::sleep_for(1s);
        }
    }

    View v = {};
    draw_frame(PAGE_TILT, v);
    oled_flush();

    logger_thread.start(logger_main);
    display_thread.start(display_main);
    sensor_thread.start(sensor_main);

    zero_button.fall(&on_zero_button);    // button pulls PC13 low when pressed
    touch.rise(&on_touch);                // one rising edge per touch, so a long touch flips once

    // Nothing left for main: sleep until a thread that never ends has ended
    sensor_thread.join();
}
