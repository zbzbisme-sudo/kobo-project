// Kobo N905B Semi-Smart E-Ink Terminal UI
// Features:
// - FBInk direct mxc_epdc_fb partial non-flashing refresh + OpenType Chinese typography
// - Pixel-exact horizontal/vertical centering via FBInk compute_only bbox metrics
// - Minimalist Clock + Date + Calendar desktop with Right-side Weather (Today large / Tomorrow small)
// - Auto 3-hour HTTPS weather updates + 24-hour time sync via kobo-sync.sh
// - WiFi Cast, Local Gallery, System Info, Deep Power-Save Lockscreen
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <math.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "fbink.h"

#define W 600
#define H 800
#define BYTES (W * H * 2)

#define BASE_DIR "/mnt/onboard/.adds/kobo-dashboard-web"
#define GALLERY_DIR "/mnt/onboard/gallery"
#define FONT_PATH BASE_DIR "/fonts/wqy-microhei.ttc"
#define WALLPAPER_PATH_FILE BASE_DIR "/lockscreen.path"
#define WIFI_SCRIPT BASE_DIR "/kobo-wifi.sh"
#define SYNC_SCRIPT BASE_DIR "/kobo-sync.sh"
#define PRESENCE_SCRIPT BASE_DIR "/kobo-presence.sh"
#define AUTOMATION_CONF BASE_DIR "/automation.conf"
#define SCHEDULE_FILE BASE_DIR "/schedule.tsv"
#define STUDY_LOG_FILE BASE_DIR "/study_log.tsv"
#define IPHONE_CAL_FILE BASE_DIR "/iphone_calendar.txt"
#define TASKS_FILE BASE_DIR "/tasks.tsv"
#define SUBTASKS_FILE BASE_DIR "/subtasks.tsv"
#define LOCK_FLAG_FILE "/tmp/kobo-locked"
#define REQ_LOCK_FLAG_FILE "/tmp/kobo-req-lock"
#define WEATHER_TMP_FILE "/tmp/kobo-weather.cache"
#define WEATHER_PERSIST_FILE BASE_DIR "/weather.cache"
#define QUOTA_TMP_FILE "/tmp/kobo-quota.cache"
#define QUOTA_PERSIST_FILE BASE_DIR "/quota.cache"
#define CAST_TMP_FILE "/tmp/kobo-web-upload.raw"
#define CAST_SAVED_FLAG "/tmp/kobo-cast-saved.flag"
#define PID_FILE "/tmp/kobo-gallery.pid"
#define OUT_RAW "/tmp/kobo-gallery-frame.raw"
#define PICKEL_BIN "/usr/local/Kobo/pickel"

#define WEATHER_REFRESH_SEC 10800   // 3 hours
#define TIME_REFRESH_SEC    86400   // 24 hours

#ifndef ABS_MT_POSITION_X
#define ABS_MT_POSITION_X 0x35
#endif
#ifndef ABS_MT_POSITION_Y
#define ABS_MT_POSITION_Y 0x36
#endif
#ifndef ABS_MT_TRACKING_ID
#define ABS_MT_TRACKING_ID 0x39
#endif

#define COL_WHITE      0xFFFF
#define COL_BLACK      0x0000
#define COL_GRAY_DARK  0x4208
#define COL_GRAY_MID   0x9CF3
#define COL_GRAY_LIGHT 0xDF1B

enum {
    STATE_CLOCK        = 0,
    STATE_MENU         = 1,
    STATE_SYSINFO      = 2,
    STATE_CAST         = 3,
    STATE_GALLERY      = 4,
    STATE_LOCK         = 5,
    STATE_WEATHER      = 6,
    STATE_STUDY_PROMPT = 7,
    STATE_DAY_AGENDA   = 8,
    STATE_TRACKER      = 9
};

enum {
    REFRESH_PARTIAL_DU   = 0,
    REFRESH_PARTIAL_AUTO = 1,
    REFRESH_FULL_GC16    = 2,
    REFRESH_FULL_WAIT    = 3
};

enum {
    ALIGN_LEFT   = 0,
    ALIGN_CENTER = 1,
    ALIGN_RIGHT  = 2
};

// Deferred OpenType text queue with exact bbox centering
#define MAX_TEXT_CMDS 144
typedef struct {
    int x, y, w, h;
    unsigned short px;
    uint8_t align;
    uint8_t vcenter;
    uint8_t bold;
    uint8_t fg_gray;
    uint8_t bg_gray;
    char text[160];
} TextCmd;

static TextCmd text_cmds[MAX_TEXT_CMDS];
static int text_cmd_count = 0;

// Cached weather data (updated every 3h by kobo-sync.sh, includes 48h hourly forecast)
typedef struct {
    int valid;
    int hourly_valid;
    long updated_ts;
    char city[48];
    char updated_hm[16];
    int cur_temp;
    int cur_code;
    int cur_hum;
    int today_code;
    int today_min;
    int today_max;
    int today_pop;
    int tom_code;
    int tom_min;
    int tom_max;
    int tom_pop;
    int h_temp[48];
    int h_pop[48];
    int h_code[48];
} WeatherData;

static WeatherData weather;

// Cached Antigravity quota data (synced every 10 min via kobo-sync.sh from Sony Xperia bridge)
typedef struct {
    int valid;
    long updated_ts;
    int h5_pct;
    int wk_pct;
    long h5_reset_ts;
    long wk_reset_ts;
    char label[64];
} QuotaData;

static QuotaData agy_quota;

// Recurring weekly/monthly schedule rules (managed via Web UI /cgi-bin/schedule.cgi)
// Uses 32-bit bitmask: bit d = (1u << d) for d in 1..7 (W: Mon..Sun) or 1..31 (M: day of month)
#define MAX_SCHED_RULES 64
typedef struct {
    char type; // 'W' or 'M'
    uint32_t mask;
    char title[96];
} SchedRule;

static SchedRule sched_rules[MAX_SCHED_RULES];
static int sched_count = 0;

// iPhone / iCloud ICS calendar events (up to 256 events across [-31d .. +90d])
#define MAX_IPHONE_EVENTS 256
typedef struct {
    int has_date;
    int year, mon, mday;
    long jdn;
    int hour, min;
    char title[96];
} IPhoneEvent;

static char iphone_cal_date[16] = "";
static IPhoneEvent iphone_cal_events[MAX_IPHONE_EVENTS];
static int iphone_cal_count = 0;
static int iphone_cal_sorted = 0;

// Interactive calendar view month & tapped day agenda popup
static int cal_view_year = 0;
static int cal_view_mon = 0;
static int agenda_year = 0, agenda_mon = 0, agenda_mday = 0;

// Study hours tracker (stored in integer half-hours: 0..20 => 0.0..10.0h)
#define MAX_STUDY_ENTRIES 64
typedef struct {
    int year, mon, mday;
    long jdn;
    int half_hours;
} StudyEntry;

static StudyEntry study_entries[MAX_STUDY_ENTRIES];
static int study_entry_count = 0;
static int study_draft_hh = 12;      // default 6.0h
static int study_prompt_forced = 0;  // 1 = mandatory 20:00+ check-in, 0 = manual edit

// Progress Tracker (swipe-switchable screen, managed via Web UI /cgi-bin/tracker.cgi)
#define MAX_TRACKER_TASKS 32
#define MAX_TRACKER_SUBS 512
#define TRACKER_VISIBLE_ROWS 8
#define TRACKER_LIST_Y 222
#define TRACKER_ROW_H 68
typedef struct {
    char id[48];
    char name[96];
} TrackerTask;

typedef struct {
    char id[48];
    char task_id[48];
    int done;
    int weight; // 1, 2, or 3
    char title[128];
} TrackerSub;

static TrackerTask tracker_tasks[MAX_TRACKER_TASKS];
static int tracker_task_count = 0;
static TrackerSub tracker_subs[MAX_TRACKER_SUBS];
static int tracker_sub_count = 0;
static int tracker_task_idx = 0;
static int tracker_scroll = 0;
static int tracker_du_count = 0;

// Automation settings (iPhone LAN presence unlock + Scheduled lock/unlock)
typedef struct {
    int iphone_enabled;
    char iphone_ip[32];
    int iphone_interval_min;
    int sched_lock_enabled;
    int lock_hm;   // minutes since 00:00 (default 00:00 -> 0)
    int unlock_hm; // minutes since 00:00 (default 06:30 -> 390)
} AutomationConfig;

static AutomationConfig auto_cfg = {
    .iphone_enabled = 1,
    .iphone_ip = "192.168.0.209",
    .iphone_interval_min = 30,
    .sched_lock_enabled = 1,
    .lock_hm = 0,
    .unlock_hm = 6 * 60 + 30
};
static time_t last_presence_probe = 0;
static long last_presence_slot = -1;
static time_t last_manual_wake = 0;

// FBInk state
static int fbfd = -1;
static unsigned short *fb16 = NULL;
static size_t fb_stride_px = W;
static int fbink_ready = 0;
static int ot_font_ready = 0;
static int partial_count = 0;
static FBInkConfig fb_base_cfg;

// App state
static int ui_state = STATE_CLOCK;
static char **files = NULL;
static int count = 0, selected = 0, grid = 1, page = 0;
static int cast_overlay = 0;
static int cast_saved = 0;
static char status_toast[96] = "";
static unsigned short *frame = NULL;

static volatile sig_atomic_t running = 1;
static volatile sig_atomic_t got_cast_signal = 0;
static volatile sig_atomic_t got_time_signal = 0;
static volatile sig_atomic_t got_data_signal = 0;

// Fallback 5x7 bitmap font (only used if TrueType font file is absent)
static const unsigned char glyph[][7] = {
    {14,17,17,31,17,17,17},{30,17,17,30,17,17,30},{14,17,16,16,16,17,14},{30,17,17,17,17,17,30},
    {31,16,16,30,16,16,31},{31,16,16,30,16,16,16},{14,17,16,23,17,17,15},{17,17,17,31,17,17,17},
    {14,4,4,4,4,4,14},{1,1,1,1,17,17,14},{17,18,20,24,20,18,17},{16,16,16,16,16,16,31},
    {17,27,21,21,17,17,17},{17,25,21,19,17,17,17},{14,17,17,17,17,17,14},{30,17,17,30,16,16,16},
    {14,17,17,17,21,18,13},{30,17,17,30,20,18,17},{15,16,16,14,1,1,30},{31,4,4,4,4,4,4},
    {17,17,17,17,17,17,14},{17,17,17,17,17,10,4},{17,17,17,21,21,21,10},{17,17,10,4,10,17,17},
    {17,17,10,4,4,4,4},{31,1,2,4,8,16,31},
    {14,17,19,21,25,17,14},{4,12,4,4,4,4,14},{14,17,1,2,4,8,31},{30,1,1,14,1,1,30},
    {2,6,10,18,31,2,2},{31,16,30,1,1,17,14},{6,8,16,30,17,17,14},{31,1,2,4,8,8,8},
    {14,17,17,14,17,17,14},{14,17,17,15,1,2,12},
    {0,0,0,0,0,0,0},{1,2,4,8,16,0,0},{0,12,12,0,12,12,0},{0,0,0,31,0,0,0},
    {0,0,0,0,0,12,12},{25,26,4,8,19,19,0},{14,8,8,8,8,8,14},{14,2,2,2,2,2,14},
    {2,4,8,16,8,4,2},{8,4,2,1,2,4,8},{0,4,4,31,4,4,0},{4,4,4,4,4,0,4},
    {2,4,8,8,8,4,2},{8,4,2,2,2,4,8}
};

static int glyph_index(char c) {
    unsigned char uc = (unsigned char)c;
    if (uc >= 'a' && uc <= 'z') uc = (unsigned char)(uc - 'a' + 'A');
    if (uc >= 'A' && uc <= 'Z') return uc - 'A';
    if (uc >= '0' && uc <= '9') return 26 + (uc - '0');
    switch (uc) {
        case '/': return 37;
        case ':': return 38;
        case '-': case '_': return 39;
        case '.': case ',': return 40;
        case '%': return 41;
        case '[': return 42;
        case ']': return 43;
        case '<': return 44;
        case '>': return 45;
        case '+': return 46;
        case '!': return 47;
        case '(': return 48;
        case ')': return 49;
        default: return 36;
    }
}

// --- Framebuffer drawing primitives ---
static void pixel(int x, int y, unsigned short c) {
    if (x >= 0 && x < W && y >= 0 && y < H)
        frame[y * W + x] = c;
}

static void fill_rect(int x, int y, int w, int h, unsigned short c) {
    int x2 = x + w, y2 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x2 > W) x2 = W;
    if (y2 > H) y2 = H;
    for (int py = y; py < y2; py++) {
        for (int px = x; px < x2; px++) {
            frame[py * W + px] = c;
        }
    }
}

static void draw_rect(int x, int y, int w, int h, int t, unsigned short c) {
    fill_rect(x, y, w, t, c);
    fill_rect(x, y + h - t, w, t, c);
    fill_rect(x, y, t, h, c);
    fill_rect(x + w - t, y, t, h, c);
}

static void fill_circle(int cx, int cy, int r, unsigned short c) {
    int r2 = r * r;
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r2) {
                pixel(cx + dx, cy + dy, c);
            }
        }
    }
}

static void draw_circle_ring(int cx, int cy, int r, int thick, unsigned short c) {
    int ro2 = r * r;
    int ri = r - thick;
    if (ri < 0) ri = 0;
    int ri2 = ri * ri;
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            int d2 = dx * dx + dy * dy;
            if (d2 <= ro2 && d2 >= ri2) {
                pixel(cx + dx, cy + dy, c);
            }
        }
    }
}

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// Minimalist clockwise circular progress ring starting at 12 o'clock
static void draw_progress_ring(int cx, int cy, int r, int thick, int pct) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int ro2 = r * r;
    int ri = r - thick;
    if (ri < 0) ri = 0;
    int ri2 = ri * ri;
    double sweep = (double)pct * (2.0 * M_PI / 100.0);
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            int d2 = dx * dx + dy * dy;
            if (d2 <= ro2 && d2 >= ri2) {
                double ang = atan2((double)dx, (double)(-dy));
                if (ang < 0.0) ang += 2.0 * M_PI;
                unsigned short col = (pct >= 100 || (pct > 0 && ang <= sweep)) ? COL_BLACK : COL_GRAY_LIGHT;
                pixel(cx + dx, cy + dy, col);
            }
        }
    }
}

// Rotating countdown marker: inward-pointing triangle outside ring + contrasting tick across ring
static void draw_ring_marker(int cx, int cy, int r, int thick, int ring_pct, double mark_pct) {
    if (mark_pct < 0.0) mark_pct = 0.0;
    if (mark_pct > 100.0) mark_pct = 100.0;
    double ang = mark_pct * (2.0 * M_PI / 100.0);
    double ux = sin(ang), uy = -cos(ang); // outward radial unit vector
    double tx = cos(ang), ty = sin(ang);  // clockwise tangent unit vector

    // Inward-pointing filled triangle on outer rim (tip at r+1, base at r+6)
    for (int d = 0; d <= 5; d++) {
        double dist = (double)(r + 1 + d);
        double hw = (double)d * 0.8;
        for (double s = -hw; s <= hw + 0.01; s += 0.5) {
            int px = (int)lround((double)cx + ux * dist + tx * s);
            int py = (int)lround((double)cy + uy * dist + ty * s);
            pixel(px, py, COL_BLACK);
        }
    }

    // Crisp 2px contrasting radial tick inside the ring band
    unsigned short tick_col = (mark_pct <= (double)ring_pct) ? COL_WHITE : COL_BLACK;
    for (int dist = r - thick + 1; dist <= r - 1; dist++) {
        for (double s = -0.6; s <= 0.61; s += 0.6) {
            int px = (int)lround((double)cx + ux * (double)dist + tx * s);
            int py = (int)lround((double)cy + uy * (double)dist + ty * s);
            pixel(px, py, tick_col);
        }
    }
}

static void draw_line_thick(int x0, int y0, int x1, int y1, int thick, unsigned short c) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    int r = thick / 2;
    for (;;) {
        if (r <= 0) {
            pixel(x0, y0, c);
        } else {
            fill_circle(x0, y0, r, c);
        }
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void fill_round_rect(int x, int y, int w, int h, int r, unsigned short c) {
    if (r <= 0) { fill_rect(x, y, w, h, c); return; }
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    fill_rect(x + r, y, w - 2 * r, h, c);
    fill_rect(x, y + r, w, h - 2 * r, c);
    fill_circle(x + r, y + r, r, c);
    fill_circle(x + w - r - 1, y + r, r, c);
    fill_circle(x + r, y + h - r - 1, r, c);
    fill_circle(x + w - r - 1, y + h - r - 1, r, c);
}

static void draw_round_rect(int x, int y, int w, int h, int r, int t, unsigned short c) {
    fill_round_rect(x, y, w, h, r, c);
    int ir = r - t;
    if (ir < 0) ir = 0;
    fill_round_rect(x + t, y + t, w - 2 * t, h - 2 * t, ir, COL_WHITE);
}

// --- Crisp Vector Weather Icons (for both Large 52px Today & Small 28px Tomorrow) ---
static void draw_sun_glyph(int cx, int cy, int r, int thick) {
    int ray_in = r + (thick > 2 ? 4 : 2);
    int ray_out = ray_in + (r >= 10 ? 7 : 4);
    static const int dirs[8][2] = {
        {100, 0}, {-100, 0}, {0, 100}, {0, -100},
        {71, 71}, {-71, 71}, {71, -71}, {-71, -71}
    };
    for (int i = 0; i < 8; i++) {
        int x0 = cx + dirs[i][0] * ray_in / 100;
        int y0 = cy + dirs[i][1] * ray_in / 100;
        int x1 = cx + dirs[i][0] * ray_out / 100;
        int y1 = cy + dirs[i][1] * ray_out / 100;
        draw_line_thick(x0, y0, x1, y1, thick, COL_BLACK);
    }
    fill_circle(cx, cy, r, COL_WHITE);
    draw_circle_ring(cx, cy, r, thick, COL_BLACK);
}

static void draw_cloud_glyph(int cx, int cy, int size, int thick) {
    // Cloud silhouette built from 3 overlapping circles + flat bottom bar, white-filled with black outline
    int r1 = size * 20 / 100;  // left puff
    int r2 = size * 26 / 100;  // center-top puff
    int r3 = size * 18 / 100;  // right puff
    if (r1 < 4) r1 = 4;
    if (r2 < 5) r2 = 5;
    if (r3 < 4) r3 = 4;

    int x1 = cx - size * 20 / 100, y1 = cy + size * 6 / 100;
    int x2 = cx - size * 2 / 100,  y2 = cy - size * 8 / 100;
    int x3 = cx + size * 22 / 100, y3 = cy + size * 8 / 100;
    int bot = y1 + r1;

    // Outer black silhouette
    fill_circle(x1, y1, r1, COL_BLACK);
    fill_circle(x2, y2, r2, COL_BLACK);
    fill_circle(x3, y3, r3, COL_BLACK);
    fill_rect(x1, y1, x3 - x1, bot - y1 + 1, COL_BLACK);

    // Inner white hollow
    int ir1 = r1 - thick, ir2 = r2 - thick, ir3 = r3 - thick;
    if (ir1 > 0) fill_circle(x1, y1, ir1, COL_WHITE);
    if (ir2 > 0) fill_circle(x2, y2, ir2, COL_WHITE);
    if (ir3 > 0) fill_circle(x3, y3, ir3, COL_WHITE);
    if (bot - y1 - thick > 0) {
        fill_rect(x1, y1, x3 - x1, bot - y1 - thick + 1, COL_WHITE);
    }
}

static const char *wmo_label(int code) {
    if (code == 0) return "晴";
    if (code == 1 || code == 2) return "多云";
    if (code == 3) return "阴";
    if (code == 45 || code == 48) return "雾";
    if ((code >= 51 && code <= 57) || code == 80) return "小雨";
    if ((code >= 61 && code <= 67) || code == 81 || code == 82) return "雨";
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) return "雪";
    if (code >= 95) return "雷雨";
    return "多云";
}

static void draw_weather_icon(int cx, int cy, int size, int code) {
    int thick = size >= 44 ? 3 : 2;
    if (code == 0) {
        // Sunny
        draw_sun_glyph(cx, cy, size * 23 / 100, thick);
    } else if (code == 1 || code == 2) {
        // Partly cloudy: sun upper-right + cloud foreground
        draw_sun_glyph(cx + size * 18 / 100, cy - size * 16 / 100, size * 14 / 100, thick > 2 ? 2 : 2);
        draw_cloud_glyph(cx - size * 6 / 100, cy + size * 10 / 100, size * 86 / 100, thick);
    } else if (code == 3) {
        // Overcast cloud
        draw_cloud_glyph(cx, cy + size * 4 / 100, size, thick);
    } else if (code == 45 || code == 48) {
        // Fog: 3 crisp horizontal bars
        int bw = size * 74 / 100;
        int bh = thick + 1;
        int gap = size * 22 / 100;
        fill_round_rect(cx - bw / 2, cy - gap - bh / 2, bw, bh, bh / 2, COL_BLACK);
        fill_round_rect(cx - bw / 2 + size / 10, cy - bh / 2, bw - size / 10, bh, bh / 2, COL_GRAY_DARK);
        fill_round_rect(cx - bw / 2, cy + gap - bh / 2, bw - size / 8, bh, bh / 2, COL_BLACK);
    } else if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) {
        // Rain: cloud + 3 crisp diagonal drops
        draw_cloud_glyph(cx, cy - size * 12 / 100, size * 88 / 100, thick);
        int dy0 = cy + size * 22 / 100;
        int dy1 = cy + size * 42 / 100;
        int step = size * 22 / 100;
        for (int i = -1; i <= 1; i++) {
            int dx = cx + i * step;
            draw_line_thick(dx + 2, dy0, dx - 3, dy1, thick > 2 ? 2 : 2, COL_BLACK);
        }
    } else if ((code >= 71 && code <= 77) || code == 85 || code == 86) {
        // Snow: cloud + 3 crisp snow dots
        draw_cloud_glyph(cx, cy - size * 12 / 100, size * 88 / 100, thick);
        int dy = cy + size * 32 / 100;
        int step = size * 22 / 100;
        int sr = size >= 44 ? 3 : 2;
        for (int i = -1; i <= 1; i++) {
            fill_circle(cx + i * step, dy + (i == 0 ? 4 : 0), sr, COL_BLACK);
        }
    } else if (code >= 95) {
        // Thunderstorm: cloud + bold lightning bolt
        draw_cloud_glyph(cx, cy - size * 14 / 100, size * 88 / 100, thick);
        int y0 = cy + size * 14 / 100;
        int y1 = cy + size * 29 / 100;
        int y2 = cy + size * 46 / 100;
        draw_line_thick(cx + 3, y0, cx - 5, y1, thick, COL_BLACK);
        draw_line_thick(cx - 5, y1, cx + 4, y1, thick, COL_BLACK);
        draw_line_thick(cx + 4, y1, cx - 3, y2, thick, COL_BLACK);
    } else {
        draw_cloud_glyph(cx, cy + size * 4 / 100, size, thick);
    }
}

// --- Text queue & button helpers ---
static void text_bitmap_scaled(int x, int y, const char *s, unsigned short c, int scale) {
    int step = 6 * scale;
    for (; *s; s++, x += step) {
        int n = glyph_index(*s);
        for (int r = 0; r < 7; r++) {
            for (int q = 0; q < 5; q++) {
                if (glyph[n][r] & (1 << (4 - q))) {
                    fill_rect(x + q * scale, y + r * scale, scale, scale, c);
                }
            }
        }
    }
}

static void clear_text_cmds(void) {
    text_cmd_count = 0;
}

static void queue_text_ex(int x, int y, int w, int h, int px, const char *utf8,
                          int align, int vcenter, int bold, uint8_t fg_gray, uint8_t bg_gray) {
    if (!utf8 || !utf8[0]) return;
    if (ot_font_ready && fbink_ready) {
        if (text_cmd_count >= MAX_TEXT_CMDS) return;
        TextCmd *c = &text_cmds[text_cmd_count++];
        c->x = x;
        c->y = y;
        c->w = w;
        c->h = h;
        c->px = (unsigned short)px;
        c->align = (uint8_t)align;
        c->vcenter = (uint8_t)(vcenter ? 1 : 0);
        c->bold = (uint8_t)(bold ? 1 : 0);
        c->fg_gray = fg_gray;
        c->bg_gray = bg_gray;
        snprintf(c->text, sizeof(c->text), "%s", utf8);
    } else {
        int scale = px / 8;
        if (scale < 1) scale = 1;
        unsigned short col = (fg_gray < 64) ? COL_BLACK : (fg_gray > 192 ? COL_WHITE : COL_GRAY_DARK);
        int tw = (int)strlen(utf8) * (6 * scale) - scale;
        int tx = x;
        if (align == ALIGN_CENTER) tx = x + (w - tw) / 2;
        else if (align == ALIGN_RIGHT) tx = x + w - tw;
        int ty = vcenter ? (y + (h - 7 * scale) / 2) : y;
        text_bitmap_scaled(tx, ty, utf8, col, scale);
    }
}

static void queue_text(int x, int y, int w, int h, int px, const char *utf8,
                       int align, int vcenter, uint8_t fg_gray, uint8_t bg_gray) {
    queue_text_ex(x, y, w, h, px, utf8, align, vcenter, 0, fg_gray, bg_gray);
}

static void draw_button(int x, int y, int w, int h, const char *label, int px, int filled) {
    if (filled) {
        fill_round_rect(x, y, w, h, 12, COL_BLACK);
        queue_text(x + 8, y, w - 16, h, px, label, ALIGN_CENTER, 1, 255, 0);
    } else {
        draw_round_rect(x, y, w, h, 12, 3, COL_BLACK);
        queue_text(x + 8, y, w - 16, h, px, label, ALIGN_CENTER, 1, 0, 255);
    }
}

// --- FBInk init & direct EPDC flush ---
static void try_load_ot_font(void) {
    if (ot_font_ready || !fbink_ready) return;
    if (access(FONT_PATH, R_OK) == 0) {
        if (fbink_add_ot_font(FONT_PATH, FNT_REGULAR) == EXIT_SUCCESS) {
            ot_font_ready = 1;
        }
    }
}

static void init_fbink(void) {
    memset(&fb_base_cfg, 0, sizeof(fb_base_cfg));
    fb_base_cfg.is_quiet = true;

    fbfd = fbink_open();
    if (fbfd < 0) return;
    fcntl(fbfd, F_SETFD, FD_CLOEXEC);

    if (fbink_init(fbfd, &fb_base_cfg) != EXIT_SUCCESS) {
        fbink_close(fbfd);
        fbfd = -1;
        return;
    }

    struct fb_var_screeninfo vinfo;
    struct fb_fix_screeninfo finfo;
    fbink_get_fb_info(&vinfo, &finfo);

    // On cold boot, Kobo N905B starts /dev/fb0 in 8bpp or boot rotation (800x600).
    // Actively enforce 16bpp RGB565 upright 600x800 (canonical rota 0 -> native rotate 3)!
    if (vinfo.bits_per_pixel != 16 || vinfo.xres != W || vinfo.yres != H) {
        uint32_t native_upright = fbink_rota_canonical_to_native(0);
        int rc = fbink_set_fb_info(fbfd, native_upright, 16, 0, &fb_base_cfg);
        (void)rc;
        fbink_get_fb_info(&vinfo, &finfo);
    }

    size_t fb_sz = 0;
    unsigned char *ptr = fbink_get_fb_pointer(fbfd, &fb_sz);

    if (!ptr || vinfo.bits_per_pixel != 16 || finfo.line_length < W * 2) {
        fbink_close(fbfd);
        fbfd = -1;
        return;
    }

    fb16 = (unsigned short *)ptr;
    fb_stride_px = finfo.line_length / 2;
    fbink_ready = 1;

    try_load_ot_font();
}

static void cleanup_fbink(void) {
    if (ot_font_ready) {
        fbink_free_ot_fonts();
        ot_font_ready = 0;
    }
    if (fbfd >= 0) {
        fbink_close(fbfd);
        fbfd = -1;
    }
    fb16 = NULL;
    fbink_ready = 0;
}

static void flush_via_pickel(void) {
    int o = open(OUT_RAW, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (o < 0) return;
    ssize_t written = 0;
    const char *ptr = (const char *)frame;
    while (written < BYTES) {
        ssize_t n = write(o, ptr + written, BYTES - written);
        if (n <= 0) break;
        written += n;
    }
    close(o);

    pid_t pid = fork();
    if (pid == 0) {
        int in = open(OUT_RAW, O_RDONLY);
        if (in >= 0) {
            dup2(in, 0);
            close(in);
        }
        setenv("PLATFORM", "mx50-ntx", 1);
        execl(PICKEL_BIN, "pickel", "showpic", "1", (char *)NULL);
        _exit(127);
    } else if (pid > 0) {
        waitpid(pid, NULL, 0);
    }
}

static void flush_region(int rx, int ry, int rw, int rh, int mode) {
    if (!fbink_ready || !fb16) {
        init_fbink();
    }
    if (fbink_ready && !ot_font_ready) {
        try_load_ot_font();
    }
    if (!fbink_ready || !fb16) {
        flush_via_pickel();
        clear_text_cmds();
        return;
    }

    if (rx < 0) rx = 0;
    if (ry < 0) ry = 0;
    if (rx + rw > W) rw = W - rx;
    if (ry + rh > H) rh = H - ry;
    if (rw <= 0 || rh <= 0) {
        clear_text_cmds();
        return;
    }

    // 1. Blit RGB565 pixels into mmap'd /dev/fb0
    for (int y = ry; y < ry + rh; y++) {
        memcpy(fb16 + (size_t)y * fb_stride_px + (size_t)rx,
               frame + (size_t)y * W + (size_t)rx,
               (size_t)rw * sizeof(unsigned short));
    }

    // 2. Render queued TrueType text with pixel-exact bbox centering/alignment (no_refresh=true)
    if (ot_font_ready && text_cmd_count > 0) {
        FBInkConfig tcfg;
        memset(&tcfg, 0, sizeof(tcfg));
        tcfg.is_quiet = true;
        tcfg.no_refresh = true;
        tcfg.is_bgless = true;

        for (int i = 0; i < text_cmd_count; i++) {
            const TextCmd *c = &text_cmds[i];
            int left = c->x;
            int top = c->y;
            int right = W - (c->x + c->w);
            int bottom = H - (c->y + c->h);
            if (left < 0) left = 0;
            if (top < 0) top = 0;
            if (right < 0) right = 0;
            if (bottom < 0) bottom = 0;
            if (left + right >= W - 4) right = 0;
            if (top + bottom >= H - 4) bottom = 0;

            FBInkOTConfig ot;
            memset(&ot, 0, sizeof(ot));
            ot.margins.left = (short)left;
            ot.margins.top = (short)top;
            ot.margins.right = (short)right;
            ot.margins.bottom = (short)bottom;
            ot.size_px = c->px;
            ot.is_centered = false;

            if (c->vcenter || c->align == ALIGN_CENTER || c->align == ALIGN_RIGHT) {
                FBInkOTConfig meas = ot;
                meas.compute_only = true;
                meas.margins.bottom = 0;
                FBInkOTFit fit;
                memset(&fit, 0, sizeof(fit));

                // Fast path: check target size first (1 call for most labels)
                int ok = (fbink_print_ot(fbfd, c->text, &meas, &tcfg, &fit) >= 0);
                if (ok && !(fit.computed_lines <= 1 && (int)fit.bbox.width <= c->w && !fit.truncated) && c->px > 24) {
                    // Binary search largest fitting px in [24, c->px - 1] (<=5 calls)
                    int lo = 24, hi = (int)c->px - 1, best = 24;
                    while (lo <= hi) {
                        int mid = (lo + hi) / 2;
                        meas.size_px = (unsigned short)mid;
                        memset(&fit, 0, sizeof(fit));
                        if (fbink_print_ot(fbfd, c->text, &meas, &tcfg, &fit) >= 0 &&
                            fit.computed_lines <= 1 && (int)fit.bbox.width <= c->w && !fit.truncated) {
                            best = mid;
                            lo = mid + 1;
                        } else {
                            hi = mid - 1;
                        }
                    }
                    meas.size_px = (unsigned short)best;
                    memset(&fit, 0, sizeof(fit));
                    fbink_print_ot(fbfd, c->text, &meas, &tcfg, &fit);
                }
                ot.size_px = meas.size_px;
                if (fit.bbox.width > 0 || fit.bbox.height > 0) {
                    if (c->vcenter && fit.bbox.height > 0) {
                        int vpad = (c->h - (int)fit.bbox.height) / 2;
                        int new_top = c->y + vpad;
                        if (new_top < 0) new_top = 0;
                        ot.margins.top = (short)new_top;
                        ot.margins.bottom = 0;
                    }
                    if (c->align == ALIGN_CENTER && fit.bbox.width > 0 && c->w > (int)fit.bbox.width) {
                        int hpad = (c->w - (int)fit.bbox.width) / 2;
                        ot.margins.left = (short)(c->x + hpad);
                        ot.margins.right = (short)right;
                    } else if (c->align == ALIGN_RIGHT && fit.bbox.width > 0 && c->w > (int)fit.bbox.width) {
                        int new_left = c->x + c->w - (int)fit.bbox.width;
                        if (new_left < c->x) new_left = c->x;
                        ot.margins.left = (short)new_left;
                        ot.margins.right = (short)right;
                    }
                }
            }

            fbink_set_fg_pen_gray(c->fg_gray, true, true);
            fbink_set_bg_pen_gray(c->bg_gray, true, true);
            fbink_print_ot(fbfd, c->text, &ot, &tcfg, NULL);
            if (c->bold) {
                // Crisp 1px horizontal embolden (synthetic bold)
                FBInkOTConfig ot_b = ot;
                ot_b.margins.left = (short)(ot.margins.left + 1);
                if (ot_b.margins.right > 0) ot_b.margins.right = (short)(ot_b.margins.right - 1);
                fbink_print_ot(fbfd, c->text, &ot_b, &tcfg, NULL);
            }
        }
    }
    clear_text_cmds();

    // 3. Single atomic EPDC refresh
    FBInkConfig rcfg;
    memset(&rcfg, 0, sizeof(rcfg));
    rcfg.is_quiet = true;

    int eff_mode = mode;
    if (eff_mode == REFRESH_PARTIAL_AUTO) {
        partial_count++;
        if (partial_count >= 8) {
            eff_mode = REFRESH_FULL_GC16;
            rx = 0; ry = 0; rw = W; rh = H;
        }
    }

    if (eff_mode == REFRESH_FULL_GC16 || eff_mode == REFRESH_FULL_WAIT) {
        partial_count = 0;
        rcfg.wfm_mode = WFM_GC16;
        rcfg.is_flashing = true;
        fbink_refresh(fbfd, (uint32_t)ry, (uint32_t)rx, (uint32_t)rw, (uint32_t)rh, &rcfg);
        if (eff_mode == REFRESH_FULL_WAIT) {
            fbink_wait_for_complete(fbfd, LAST_MARKER);
        }
    } else if (eff_mode == REFRESH_PARTIAL_DU) {
        rcfg.wfm_mode = WFM_DU;
        rcfg.is_flashing = false;
        fbink_refresh(fbfd, (uint32_t)ry, (uint32_t)rx, (uint32_t)rw, (uint32_t)rh, &rcfg);
    } else {
        rcfg.wfm_mode = WFM_AUTO;
        rcfg.is_flashing = false;
        fbink_refresh(fbfd, (uint32_t)ry, (uint32_t)rx, (uint32_t)rw, (uint32_t)rh, &rcfg);
    }
}

// --- System & Weather Helpers ---
static void read_first_line(const char *path, char *buf, size_t sz) {
    buf[0] = '\0';
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (fgets(buf, (int)sz, f)) {
        buf[strcspn(buf, "\r\n")] = '\0';
        size_t len = strlen(buf);
        while (len > 0 && (buf[len - 1] == ' ' || buf[len - 1] == '\t')) {
            buf[--len] = '\0';
        }
    }
    fclose(f);
}

static void run_cmd_line(const char *cmd, char *buf, size_t sz) {
    buf[0] = '\0';
    FILE *p = popen(cmd, "r");
    if (!p) return;
    if (fgets(buf, (int)sz, p)) {
        buf[strcspn(buf, "\r\n")] = '\0';
    }
    pclose(p);
}

static int parse_int_csv(const char *s, int *out, int max_n) {
    int n = 0;
    const char *p = s;
    while (*p && n < max_n) {
        while (*p == ',' || *p == ' ') p++;
        if (!*p) break;
        char *endp = NULL;
        long v = strtol(p, &endp, 10);
        if (endp == p) break;
        out[n++] = (int)v;
        p = endp;
    }
    return n;
}

static void load_weather_cache(void) {
    FILE *f = fopen(WEATHER_TMP_FILE, "r");
    if (!f) f = fopen(WEATHER_PERSIST_FILE, "r");
    if (!f) return;

    WeatherData w;
    memset(&w, 0, sizeof(w));
    int got_temp = 0, got_tom = 0, got_htemp = 0, got_hpop = 0;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;
        if (!strcmp(k, "CITY")) snprintf(w.city, sizeof(w.city), "%s", v);
        else if (!strcmp(k, "UPDATED_TS")) w.updated_ts = atol(v);
        else if (!strcmp(k, "UPDATED_HM")) snprintf(w.updated_hm, sizeof(w.updated_hm), "%s", v);
        else if (!strcmp(k, "CUR_TEMP")) { w.cur_temp = atoi(v); got_temp = 1; }
        else if (!strcmp(k, "CUR_CODE")) w.cur_code = atoi(v);
        else if (!strcmp(k, "CUR_HUM")) w.cur_hum = atoi(v);
        else if (!strcmp(k, "TODAY_CODE")) w.today_code = atoi(v);
        else if (!strcmp(k, "TODAY_MIN")) w.today_min = atoi(v);
        else if (!strcmp(k, "TODAY_MAX")) w.today_max = atoi(v);
        else if (!strcmp(k, "TODAY_POP")) w.today_pop = atoi(v);
        else if (!strcmp(k, "TOM_CODE")) w.tom_code = atoi(v);
        else if (!strcmp(k, "TOM_MIN")) w.tom_min = atoi(v);
        else if (!strcmp(k, "TOM_MAX")) { w.tom_max = atoi(v); got_tom = 1; }
        else if (!strcmp(k, "TOM_POP")) w.tom_pop = atoi(v);
        else if (!strcmp(k, "H_TEMP")) got_htemp = (parse_int_csv(v, w.h_temp, 48) >= 48);
        else if (!strcmp(k, "H_POP")) got_hpop = (parse_int_csv(v, w.h_pop, 48) >= 48);
        else if (!strcmp(k, "H_CODE")) (void)parse_int_csv(v, w.h_code, 48);
    }
    fclose(f);
    if (got_temp && got_tom) {
        w.valid = 1;
        w.hourly_valid = (got_htemp && got_hpop) ? 1 : 0;
        weather = w;
    }
}

static void load_quota_cache(void) {
    FILE *f = fopen(QUOTA_TMP_FILE, "r");
    if (!f) f = fopen(QUOTA_PERSIST_FILE, "r");
    if (!f) return;

    QuotaData q;
    memset(&q, 0, sizeof(q));
    q.h5_pct = -1;
    q.wk_pct = -1;
    char line[160];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;
        if (!strcmp(k, "VALID")) q.valid = atoi(v);
        else if (!strcmp(k, "UPDATED_TS")) q.updated_ts = atol(v);
        else if (!strcmp(k, "H5_PCT")) q.h5_pct = atoi(v);
        else if (!strcmp(k, "WK_PCT")) q.wk_pct = atoi(v);
        else if (!strcmp(k, "H5_RESET_TS")) q.h5_reset_ts = atol(v);
        else if (!strcmp(k, "WK_RESET_TS")) q.wk_reset_ts = atol(v);
        else if (!strcmp(k, "LABEL")) snprintf(q.label, sizeof(q.label), "%s", v);
    }
    fclose(f);
    if (q.valid && q.label[0] == '\0') {
        if (q.h5_pct >= 0 && q.wk_pct >= 0) {
            snprintf(q.label, sizeof(q.label), "AGY 5h %d%% · 周 %d%%", q.h5_pct, q.wk_pct);
        } else if (q.h5_pct >= 0) {
            snprintf(q.label, sizeof(q.label), "AGY 5h %d%%", q.h5_pct);
        } else if (q.wk_pct >= 0) {
            snprintf(q.label, sizeof(q.label), "AGY 周 %d%%", q.wk_pct);
        }
    }
    agy_quota = q;
}

static void load_schedule_rules(void) {
    sched_count = 0;
    FILE *f = fopen(SCHEDULE_FILE, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f) && sched_count < MAX_SCHED_RULES) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!line[0]) continue;
        // Format: ID\tTYPE\tVALUES(comma-separated)\tTITLE
        char *p1 = strchr(line, '\t');
        if (!p1) continue;
        char *p2 = strchr(p1 + 1, '\t');
        if (!p2) continue;
        char *p3 = strchr(p2 + 1, '\t');
        if (!p3) continue;
        char type = p1[1];
        if (type != 'W' && type != 'M') continue;
        *p3 = '\0';
        const char *title = p3 + 1;
        if (!title[0]) continue;

        uint32_t mask = 0;
        int max_v = (type == 'W') ? 7 : 31;
        const char *cur = p2 + 1;
        while (*cur) {
            while (*cur == ',' || *cur == ' ') cur++;
            if (!*cur) break;
            char *endp = NULL;
            long v = strtol(cur, &endp, 10);
            if (endp == cur) break;
            if (v >= 1 && v <= max_v) {
                mask |= (1u << (unsigned int)v);
            }
            cur = endp;
        }
        if (mask == 0) continue;

        SchedRule *r = &sched_rules[sched_count++];
        r->type = type;
        r->mask = mask;
        snprintf(r->title, sizeof(r->title), "%s", title);
    }
    fclose(f);
}

static long gregorian_to_jdn(int y, int m, int d);

static void load_iphone_calendar(void) {
    iphone_cal_date[0] = '\0';
    iphone_cal_count = 0;
    iphone_cal_sorted = 1;
    long prev_jdn = -1;
    FILE *f = fopen(IPHONE_CAL_FILE, "r");
    if (!f) { iphone_cal_sorted = 0; return; }
    char line[160];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) continue;
        if (strncmp(p, "#DATE=", 6) == 0) {
            snprintf(iphone_cal_date, sizeof(iphone_cal_date), "%s", p + 6);
            continue;
        }
        if (*p == '#') continue;
        if (iphone_cal_count < MAX_IPHONE_EVENTS) {
            IPhoneEvent *ev = &iphone_cal_events[iphone_cal_count++];
            memset(ev, 0, sizeof(*ev));
            int ey = 0, em = 0, ed = 0, eh = 0, emn = 0, nchars = 0;
            if (sscanf(p, "%d-%d-%d %d:%d %n", &ey, &em, &ed, &eh, &emn, &nchars) >= 5 && nchars > 0) {
                ev->has_date = 1;
                ev->year = ey; ev->mon = em; ev->mday = ed;
                ev->jdn = gregorian_to_jdn(ey, em, ed);
                if (prev_jdn > ev->jdn) iphone_cal_sorted = 0;
                prev_jdn = ev->jdn;
                ev->hour = eh; ev->min = emn;
                snprintf(ev->title, sizeof(ev->title), "%s", p + nchars);
            } else {
                ev->has_date = 0;
                iphone_cal_sorted = 0;
                snprintf(ev->title, sizeof(ev->title), "%s", p);
            }
        }
    }
    fclose(f);
}

// Lower-bound binary search for target_jdn when events are dated & sorted; returns -1 to signal fallback scan
static int find_cal_jdn_start(long target_jdn) {
    if (!iphone_cal_sorted || iphone_cal_count == 0) return -1;
    int lo = 0, hi = iphone_cal_count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (iphone_cal_events[mid].jdn < target_jdn) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static void load_tracker_data(void) {
    tracker_task_count = 0;
    tracker_sub_count = 0;

    FILE *ft = fopen(TASKS_FILE, "r");
    if (ft) {
        char line[256];
        while (fgets(line, sizeof(line), ft) && tracker_task_count < MAX_TRACKER_TASKS) {
            line[strcspn(line, "\r\n")] = '\0';
            if (!line[0]) continue;
            char *tab = strchr(line, '\t');
            if (!tab) continue;
            *tab = '\0';
            const char *id = line;
            const char *name = tab + 1;
            if (!id[0] || !name[0]) continue;
            TrackerTask *t = &tracker_tasks[tracker_task_count++];
            snprintf(t->id, sizeof(t->id), "%s", id);
            snprintf(t->name, sizeof(t->name), "%s", name);
        }
        fclose(ft);
    }

    FILE *fs = fopen(SUBTASKS_FILE, "r");
    if (fs) {
        char line[320];
        while (fgets(line, sizeof(line), fs) && tracker_sub_count < MAX_TRACKER_SUBS) {
            line[strcspn(line, "\r\n")] = '\0';
            if (!line[0]) continue;
            char *p1 = strchr(line, '\t');
            if (!p1) continue;
            char *p2 = strchr(p1 + 1, '\t');
            if (!p2) continue;
            char *p3 = strchr(p2 + 1, '\t');
            if (!p3) continue;
            char *p4 = strchr(p3 + 1, '\t');
            if (!p4) continue;
            *p1 = '\0'; *p2 = '\0'; *p3 = '\0'; *p4 = '\0';
            const char *sid = line;
            const char *tid = p1 + 1;
            int done = atoi(p2 + 1) ? 1 : 0;
            int weight = atoi(p3 + 1);
            if (weight < 1) weight = 1;
            if (weight > 3) weight = 3;
            const char *title = p4 + 1;
            if (!sid[0] || !tid[0] || !title[0]) continue;
            TrackerSub *s = &tracker_subs[tracker_sub_count++];
            snprintf(s->id, sizeof(s->id), "%s", sid);
            snprintf(s->task_id, sizeof(s->task_id), "%s", tid);
            s->done = done;
            s->weight = weight;
            snprintf(s->title, sizeof(s->title), "%s", title);
        }
        fclose(fs);
    }

    if (tracker_task_count == 0) {
        tracker_task_idx = 0;
        tracker_scroll = 0;
    } else if (tracker_task_idx >= tracker_task_count) {
        tracker_task_idx = tracker_task_count - 1;
    } else if (tracker_task_idx < 0) {
        tracker_task_idx = 0;
    }
}

static void save_tracker_subtasks(void) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", SUBTASKS_FILE);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    for (int i = 0; i < tracker_sub_count; i++) {
        const TrackerSub *s = &tracker_subs[i];
        fprintf(f, "%s\t%s\t%d\t%d\t%s\n", s->id, s->task_id, s->done ? 1 : 0, s->weight, s->title);
    }
    fclose(f);
    rename(tmp, SUBTASKS_FILE);
}

static int get_task_subindices(int task_idx, int *out, int max_n) {
    if (task_idx < 0 || task_idx >= tracker_task_count) return 0;
    const char *tid = tracker_tasks[task_idx].id;
    int n = 0;
    for (int i = 0; i < tracker_sub_count && n < max_n; i++) {
        if (strcmp(tracker_subs[i].task_id, tid) == 0) {
            out[n++] = i;
        }
    }
    return n;
}

static void tracker_autoscroll_to_first_undone(void) {
    int idxs[MAX_TRACKER_SUBS];
    int n = get_task_subindices(tracker_task_idx, idxs, MAX_TRACKER_SUBS);
    if (n <= TRACKER_VISIBLE_ROWS) {
        tracker_scroll = 0;
        return;
    }
    int first_undone = 0;
    int found = 0;
    for (int i = 0; i < n; i++) {
        if (!tracker_subs[idxs[i]].done) {
            first_undone = i;
            found = 1;
            break;
        }
    }
    if (!found) {
        tracker_scroll = n - TRACKER_VISIBLE_ROWS;
        return;
    }
    int target = first_undone - 1;
    if (target < 0) target = 0;
    int max_scroll = n - TRACKER_VISIBLE_ROWS;
    if (target > max_scroll) target = max_scroll;
    tracker_scroll = target;
}

static void load_study_log(void) {
    study_entry_count = 0;
    FILE *f = fopen(STUDY_LOG_FILE, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        int y = 0, m = 0, d = 0, hh = 0;
        if (sscanf(line, "%d-%d-%d\t%d", &y, &m, &d, &hh) == 4 && y >= 2020 && m >= 1 && m <= 12 && d >= 1 && d <= 31) {
            if (hh < 0) hh = 0;
            if (hh > 20) hh = 20;
            long j = gregorian_to_jdn(y, m, d);
            int updated = 0;
            for (int i = 0; i < study_entry_count; i++) {
                if (study_entries[i].jdn == j) {
                    study_entries[i].half_hours = hh;
                    updated = 1;
                    break;
                }
            }
            if (!updated) {
                if (study_entry_count >= MAX_STUDY_ENTRIES) {
                    memmove(&study_entries[0], &study_entries[1], (MAX_STUDY_ENTRIES - 1) * sizeof(StudyEntry));
                    study_entry_count = MAX_STUDY_ENTRIES - 1;
                }
                StudyEntry *e = &study_entries[study_entry_count++];
                e->year = y; e->mon = m; e->mday = d;
                e->jdn = j; e->half_hours = hh;
            }
        }
    }
    fclose(f);
}

static void save_study_entry(int year, int mon, int mday, int hh) {
    if (hh < 0) hh = 0;
    if (hh > 20) hh = 20;
    long j = gregorian_to_jdn(year, mon, mday);
    int updated = 0;
    for (int i = 0; i < study_entry_count; i++) {
        if (study_entries[i].jdn == j) {
            study_entries[i].half_hours = hh;
            updated = 1;
            break;
        }
    }
    if (!updated) {
        if (study_entry_count >= MAX_STUDY_ENTRIES) {
            memmove(&study_entries[0], &study_entries[1], (MAX_STUDY_ENTRIES - 1) * sizeof(StudyEntry));
            study_entry_count = MAX_STUDY_ENTRIES - 1;
        }
        StudyEntry *e = &study_entries[study_entry_count++];
        e->year = year; e->mon = mon; e->mday = mday;
        e->jdn = j; e->half_hours = hh;
    }

    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", STUDY_LOG_FILE);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    for (int i = 0; i < study_entry_count; i++) {
        fprintf(f, "%04d-%02d-%02d\t%d\n",
                study_entries[i].year, study_entries[i].mon, study_entries[i].mday,
                study_entries[i].half_hours);
    }
    fclose(f);
    rename(tmp, STUDY_LOG_FILE);
}

static void get_study_week_stats(int year, int mon, int mday, int wday,
                                 int *actual_hh, int *expected_hh,
                                 int *today_logged, int *today_hh) {
    int iso_wday = (wday == 0) ? 7 : wday; // 1=Mon .. 7=Sun
    long today_jdn = gregorian_to_jdn(year, mon, mday);
    long monday_jdn = today_jdn - (iso_wday - 1);
    int sum = 0, logged = 0, t_hh = 12;
    for (int i = 0; i < study_entry_count; i++) {
        if (study_entries[i].jdn >= monday_jdn && study_entries[i].jdn <= today_jdn) {
            sum += study_entries[i].half_hours;
            if (study_entries[i].jdn == today_jdn) {
                logged = 1;
                t_hh = study_entries[i].half_hours;
            }
        }
    }
    int exp_days;
    if (iso_wday <= 5) {
        exp_days = logged ? iso_wday : (iso_wday - 1);
    } else {
        exp_days = 5;
    }
    if (actual_hh) *actual_hh = sum;
    if (expected_hh) *expected_hh = exp_days * 14; // 7h/day = 14 half-hours
    if (today_logged) *today_logged = logged;
    if (today_hh) *today_hh = t_hh;
}

static void fmt_hh(int hh, char *buf, size_t sz) {
    if (hh % 2 == 0) snprintf(buf, sz, "%d", hh / 2);
    else snprintf(buf, sz, "%d.5", hh / 2);
}

static void spawn_async(const char *const argv[]) {
    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, 0);
            dup2(devnull, 1);
            dup2(devnull, 2);
            if (devnull > 2) close(devnull);
        }
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
}

static void spawn_bg_sync(const char *args) {
    if (access(SYNC_SCRIPT, R_OK) != 0) return;
    char buf[128];
    snprintf(buf, sizeof(buf), "%s", args ? args : "auto");
    const char *argv[6];
    int argc = 0;
    argv[argc++] = "/bin/sh";
    argv[argc++] = SYNC_SCRIPT;
    char *p = buf;
    while (*p && argc < 5) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        argv[argc++] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = '\0';
    }
    argv[argc] = NULL;
    spawn_async(argv);
}

static int parse_hhmm(const char *s, int fallback) {
    int h = 0, m = 0;
    if (s && sscanf(s, "%d:%d", &h, &m) == 2 && h >= 0 && h <= 23 && m >= 0 && m <= 59) {
        return h * 60 + m;
    }
    return fallback;
}

static void load_automation_config(void) {
    // Reset to defaults before reading file
    auto_cfg.iphone_enabled = 1;
    snprintf(auto_cfg.iphone_ip, sizeof(auto_cfg.iphone_ip), "192.168.0.209");
    auto_cfg.iphone_interval_min = 30;
    auto_cfg.sched_lock_enabled = 1;
    auto_cfg.lock_hm = 0;
    auto_cfg.unlock_hm = 6 * 60 + 30;

    FILE *f = fopen(AUTOMATION_CONF, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;
        if (!strcmp(k, "IPHONE_ENABLED")) auto_cfg.iphone_enabled = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "IPHONE_IP") && v[0]) snprintf(auto_cfg.iphone_ip, sizeof(auto_cfg.iphone_ip), "%s", v);
        else if (!strcmp(k, "IPHONE_INTERVAL_MIN")) {
            auto_cfg.iphone_interval_min = 30; // Locked to 30 min
        }
        else if (!strcmp(k, "SCHED_LOCK_ENABLED")) auto_cfg.sched_lock_enabled = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "LOCK_TIME")) auto_cfg.lock_hm = parse_hhmm(v, auto_cfg.lock_hm);
        else if (!strcmp(k, "UNLOCK_TIME")) auto_cfg.unlock_hm = parse_hhmm(v, auto_cfg.unlock_hm);
    }
    fclose(f);
}

static int is_in_sleep_window(int cur_hm) {
    if (!auto_cfg.sched_lock_enabled) return 0;
    if (auto_cfg.lock_hm == auto_cfg.unlock_hm) return 0;
    if (auto_cfg.lock_hm < auto_cfg.unlock_hm) {
        return (cur_hm >= auto_cfg.lock_hm && cur_hm < auto_cfg.unlock_hm);
    }
    return (cur_hm >= auto_cfg.lock_hm || cur_hm < auto_cfg.unlock_hm);
}

static void spawn_presence_probe(const char *mode) {
    if (access(PRESENCE_SCRIPT, R_OK) != 0) return;
    const char *argv[] = {"/bin/sh", PRESENCE_SCRIPT, mode, auto_cfg.iphone_ip, NULL};
    spawn_async(argv);
}

static long kobo_tz_offset_sec = 0;
static int kobo_tz_inited = 0;

static void refresh_kobo_tz_offset(void) {
    char buf[32];
    run_cmd_line("/bin/date '+%z' 2>/dev/null", buf, sizeof(buf));
    if ((buf[0] == '+' || buf[0] == '-') && strlen(buf) >= 5 &&
        isdigit((unsigned char)buf[1]) && isdigit((unsigned char)buf[2]) &&
        isdigit((unsigned char)buf[3]) && isdigit((unsigned char)buf[4])) {
        int sign = (buf[0] == '-') ? -1 : 1;
        int hh = (buf[1] - '0') * 10 + (buf[2] - '0');
        int mm = (buf[3] - '0') * 10 + (buf[4] - '0');
        kobo_tz_offset_sec = (long)sign * (hh * 3600L + mm * 60L);
        kobo_tz_inited = 1;
        return;
    }
    kobo_tz_offset_sec = 9L * 3600L; // Fallback JST (+09:00)
    kobo_tz_inited = 1;
}

static void get_kobo_time(int *year, int *mon, int *mday, int *wday, int *hour, int *min, int *sec) {
    if (!kobo_tz_inited) refresh_kobo_tz_offset();
    time_t adj = time(NULL) + (time_t)kobo_tz_offset_sec;
    struct tm tm_buf;
    struct tm *t = gmtime_r(&adj, &tm_buf);
    *year = t ? t->tm_year + 1900 : 2026;
    *mon  = t ? t->tm_mon + 1 : 1;
    *mday = t ? t->tm_mday : 1;
    *wday = t ? t->tm_wday : 0;
    *hour = t ? t->tm_hour : 0;
    *min  = t ? t->tm_min : 0;
    *sec  = t ? t->tm_sec : 0;
}

static int get_battery_capacity(void) {
    char buf[32];
    read_first_line("/sys/class/power_supply/mc13892_bat/capacity", buf, sizeof(buf));
    if (buf[0]) return atoi(buf);
    return -1;
}

static void get_battery_status_cn(char *out, size_t sz) {
    char raw[32];
    read_first_line("/sys/class/power_supply/mc13892_bat/status", raw, sizeof(raw));
    if (!strcmp(raw, "Charging")) snprintf(out, sz, "充电中");
    else if (!strcmp(raw, "Full")) snprintf(out, sz, "已充满");
    else if (!strcmp(raw, "Discharging")) snprintf(out, sz, "电池供电");
    else snprintf(out, sz, "%s", raw[0] ? raw : "未知");
}

static void get_active_net(char *ip_out, size_t ip_sz, char *iface_out, size_t iface_sz) {
    if (ip_out && ip_sz) ip_out[0] = '\0';
    if (iface_out && iface_sz) iface_out[0] = '\0';

    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock >= 0) {
        static const char *candidates[] = {"eth0", "wlan0", "mlan0", "ra0", "usb0"};
        for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
            struct ifreq ifr;
            memset(&ifr, 0, sizeof(ifr));
            strncpy(ifr.ifr_name, candidates[i], IFNAMSIZ - 1);
            if (ioctl(sock, SIOCGIFADDR, &ifr) == 0) {
                struct sockaddr_in *sin = (struct sockaddr_in *)&ifr.ifr_addr;
                const char *ip = inet_ntoa(sin->sin_addr);
                if (ip && strcmp(ip, "0.0.0.0") != 0 && strncmp(ip, "127.", 4) != 0) {
                    if (ip_out && ip_sz) snprintf(ip_out, ip_sz, "%s", ip);
                    if (iface_out && iface_sz) snprintf(iface_out, iface_sz, "%s", candidates[i]);
                    close(sock);
                    return;
                }
            }
        }
        struct ifconf ifc;
        char buf[1024];
        ifc.ifc_len = sizeof(buf);
        ifc.ifc_buf = buf;
        if (ioctl(sock, SIOCGIFCONF, &ifc) == 0) {
            struct ifreq *it = ifc.ifc_req;
            const struct ifreq * const end = it + (ifc.ifc_len / sizeof(struct ifreq));
            for (; it != end; ++it) {
                if (strcmp(it->ifr_name, "lo") == 0) continue;
                struct ifreq ifr;
                memset(&ifr, 0, sizeof(ifr));
                strncpy(ifr.ifr_name, it->ifr_name, IFNAMSIZ - 1);
                if (ioctl(sock, SIOCGIFADDR, &ifr) == 0) {
                    struct sockaddr_in *sin = (struct sockaddr_in *)&ifr.ifr_addr;
                    const char *ip = inet_ntoa(sin->sin_addr);
                    if (ip && strcmp(ip, "0.0.0.0") != 0 && strncmp(ip, "127.", 4) != 0) {
                        if (ip_out && ip_sz) snprintf(ip_out, ip_sz, "%s", ip);
                        if (iface_out && iface_sz) snprintf(iface_out, iface_sz, "%s", it->ifr_name);
                        close(sock);
                        return;
                    }
                }
            }
        }
        close(sock);
    }
}

static void get_wifi_ip(char *out, size_t sz) {
    get_active_net(out, sz, NULL, 0);
}

static void get_wifi_ssid(char *out, size_t sz) {
    run_cmd_line("iwgetid -r 2>/dev/null || wpa_cli status 2>/dev/null | awk -F= '/^ssid=/{print $2; exit}' || iwconfig 2>/dev/null | sed -n 's/.*ESSID:\"\\([^\"]*\\)\".*/\\1/p' | head -n 1", out, sz);
}

static int cmp_str(const void *a, const void *b) {
    return strcmp(*(const char **)a, *(const char **)b);
}

static void scan_dir_raw(const char *dir_path) {
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        size_t len = strlen(de->d_name);
        if (len < 5 || strcmp(de->d_name + len - 4, ".raw") != 0) continue;
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", dir_path, de->d_name);
        char **next = realloc(files, (size_t)(count + 1) * sizeof(*files));
        if (!next) break;
        files = next;
        files[count++] = strdup(full);
    }
    closedir(d);
}

static void scan_gallery(void) {
    for (int i = 0; i < count; i++) free(files[i]);
    free(files);
    files = NULL;
    count = 0;
    scan_dir_raw(GALLERY_DIR);
    scan_dir_raw(BASE_DIR "/gallery");
    if (count > 1) qsort(files, (size_t)count, sizeof(*files), cmp_str);
    if (selected >= count) selected = count - 1;
    if (selected < 0) selected = 0;
}

static int load_raw_file(const char *path) {
    if (!path || !path[0]) return 0;
    int in = open(path, O_RDONLY);
    if (in < 0) return 0;
    struct stat st;
    if (fstat(in, &st) != 0 || st.st_size != BYTES) {
        close(in);
        return 0;
    }
    ssize_t total = 0;
    char *ptr = (char *)frame;
    while (total < BYTES) {
        ssize_t n = read(in, ptr + total, BYTES - total);
        if (n <= 0) break;
        total += n;
    }
    close(in);
    return (total == BYTES) ? 1 : 0;
}

static int has_raw_file(const char *path) {
    if (!path || !path[0]) return 0;
    int in = open(path, O_RDONLY);
    if (in < 0) return 0;
    close(in);
    return 1;
}

static int copy_file(const char *src, const char *dst) {
    int in = open(src, O_RDONLY);
    if (in < 0) return 0;
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) { close(in); return 0; }
    char buf[8192];
    ssize_t n;
    int ok = 1;
    while ((n = read(in, buf, sizeof(buf))) > 0) {
        if (write(out, buf, (size_t)n) != n) { ok = 0; break; }
    }
    close(in);
    close(out);
    return ok;
}

static int save_cast_to_gallery(char *saved_path, size_t sz) {
    mkdir(GALLERY_DIR, 0755);
    int year, mon, mday, wday, hour, min, sec;
    get_kobo_time(&year, &mon, &mday, &wday, &hour, &min, &sec);
    char fname[64];
    snprintf(fname, sizeof(fname), "%04d%02d%02d-%02d%02d%02d.raw", year, mon, mday, hour, min, sec);
    snprintf(saved_path, sz, "%s/%s", GALLERY_DIR, fname);
    if (copy_file(CAST_TMP_FILE, saved_path)) {
        int f = open(CAST_SAVED_FLAG, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (f >= 0) { dprintf(f, "%s\n", saved_path); close(f); }
        cast_saved = 1;
        scan_gallery();
        return 1;
    }
    return 0;
}

static void set_lock_wallpaper(const char *raw_path) {
    mkdir(BASE_DIR, 0755);
    int o = open(WALLPAPER_PATH_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (o >= 0) { dprintf(o, "%s\n", raw_path); close(o); }
}

// --- Shared Status Bar ---
static void draw_status_bar(void) {
    char ip[64], left[96], right[64];
    get_wifi_ip(ip, sizeof(ip));
    if (ip[0]) {
        snprintf(left, sizeof(left), "WiFi  %s", ip);
    } else {
        snprintf(left, sizeof(left), "离线");
    }
    int bat = get_battery_capacity();
    if (bat >= 0) {
        snprintf(right, sizeof(right), "电量 %d%%", bat);
    } else {
        snprintf(right, sizeof(right), "电量 --");
    }
    queue_text(24, 0, 360, 46, 20, left, ALIGN_LEFT, 1, 60, 255);
    queue_text(400, 0, 176, 46, 20, right, ALIGN_RIGHT, 1, 0, 255);
    fill_rect(24, 46, W - 48, 2, COL_BLACK);
}

static int days_in_month(int year, int month) {
    static const int d[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (month < 1 || month > 12) return 30;
    if (month == 2) {
        int leap = (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
        return leap ? 29 : 28;
    }
    return d[month - 1];
}

// Gregorian date to Julian Day Number (accurate for all leap years, no timezone issues)
static long gregorian_to_jdn(int y, int m, int d) {
    int a = (14 - m) / 12;
    int y2 = y + 4800 - a;
    int m2 = m + 12 * a - 3;
    return (long)d + (153L * m2 + 2) / 5 + 365L * y2 + y2 / 4 - y2 / 100 + y2 / 400 - 32045L;
}

// Birth date: 1999.06.28 (Chinese Lunar) = 1999-08-09 (Gregorian); birth day = Day 1
static long earth_online_days(int year, int mon, int mday) {
    long days = gregorian_to_jdn(year, mon, mday) - gregorian_to_jdn(1999, 8, 9) + 1;
    return (days > 0) ? days : 1;
}

// --- Compose Compact Upper Hero (y=48..264): Same large sizes, tight vertical whitespace ---
static void compose_hero_clock(int year, int mon, int mday, int wday, int hour, int min) {
    (void)year;
    char clk[16];
    snprintf(clk, sizeof(clk), "%02d:%02d", hour, min);
    // Keep exact same +30% large clock size (target 176px, auto-fits single line in 352px)
    queue_text_ex(12, 54, 352, 152, 176, clk, ALIGN_CENTER, 1, 0, 0, 255);

    static const char *wdays[] = {
        "星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"
    };
    char date_str[64];
    snprintf(date_str, sizeof(date_str), "%d月%d日  %s",
             mon, mday, wdays[wday >= 0 && wday < 7 ? wday : 0]);
    queue_text_ex(14, 208, 352, 44, 34, date_str, ALIGN_CENTER, 1, 0, 45, 255);
}

static void compose_hero_weather(void) {
    // Vertical hairline divider between Clock and Weather
    fill_rect(374, 58, 2, 192, COL_GRAY_MID);

    if (!weather.valid) {
        queue_text(384, 134, 200, 44, 22, "天气更新中...", ALIGN_CENTER, 1, 95, 255);
        return;
    }

    // --- TODAY (Exact same large 70px icon + 68px temp + 27px range) ---
    draw_weather_icon(432, 96, 70, weather.cur_code);

    char cur_t[16];
    snprintf(cur_t, sizeof(cur_t), "%d°", weather.cur_temp);
    queue_text(472, 60, 114, 72, 68, cur_t, ALIGN_CENTER, 1, 0, 255);

    char today_sub[48];
    snprintf(today_sub, sizeof(today_sub), "%s  %d° / %d°",
             wmo_label(weather.cur_code), weather.today_min, weather.today_max);
    queue_text(384, 136, 200, 34, 27, today_sub, ALIGN_CENTER, 1, 35, 255);

    // Thin divider between Today and Tomorrow
    fill_rect(398, 176, 174, 1, COL_GRAY_MID);

    // --- TOMORROW (Exact same 38px icon + 24px/28px text) ---
    draw_weather_icon(418, 217, 38, weather.tom_code);

    char tom_l1[32], tom_l2[32];
    snprintf(tom_l1, sizeof(tom_l1), "明  %s", wmo_label(weather.tom_code));
    snprintf(tom_l2, sizeof(tom_l2), "%d° / %d°", weather.tom_min, weather.tom_max);
    queue_text(450, 184, 134, 30, 24, tom_l1, ALIGN_LEFT, 1, 65, 255);
    queue_text(450, 216, 134, 34, 28, tom_l2, ALIGN_LEFT, 1, 0, 255);
}

// --- Middle Band: Left "今日事项" (auto-expire >1h past, fill 4 lines from upcoming days) ---
static void compose_today_events(int year, int mon, int mday, int wday, int hour, int min) {
    char items[16][112];
    int item_future[16]; // 0 = today, 1 = upcoming day
    int n_match = 0;

    long today_jdn = gregorian_to_jdn(year, mon, mday);
    int now_hm = hour * 60 + min;
    int iso_wday = (wday == 0) ? 7 : wday; // 1=Mon .. 7=Sun

    // 1. Today's recurring schedule rules
    for (int i = 0; i < sched_count && n_match < 16; i++) {
        if ((sched_rules[i].type == 'W' && iso_wday >= 1 && iso_wday <= 7 && (sched_rules[i].mask & (1u << (unsigned int)iso_wday))) ||
            (sched_rules[i].type == 'M' && mday >= 1 && mday <= 31 && (sched_rules[i].mask & (1u << (unsigned int)mday)))) {
            snprintf(items[n_match], sizeof(items[0]), "%s", sched_rules[i].title);
            item_future[n_match] = 0;
            n_match++;
        }
    }

    // 2. Today's iPhone Calendar events (hide if started >= 1 hour ago)
    char today_str[16];
    snprintf(today_str, sizeof(today_str), "%04d-%02d-%02d", year, mon, mday);
    int bstart = find_cal_jdn_start(today_jdn);
    if (bstart >= 0) {
        for (int i = bstart; i < iphone_cal_count && n_match < 16; i++) {
            IPhoneEvent *ev = &iphone_cal_events[i];
            if (ev->jdn > today_jdn) break;
            int ev_hm = ev->hour * 60 + ev->min;
            if (now_hm - ev_hm >= 60) continue; // >1h past -> hide
            snprintf(items[n_match], sizeof(items[0]), "%02d:%02d %s", ev->hour, ev->min, ev->title);
            item_future[n_match] = 0;
            n_match++;
        }
    } else {
        for (int i = 0; i < iphone_cal_count && n_match < 16; i++) {
            IPhoneEvent *ev = &iphone_cal_events[i];
            if (ev->has_date) {
                if (ev->jdn == today_jdn) {
                    int ev_hm = ev->hour * 60 + ev->min;
                    if (now_hm - ev_hm >= 60) continue; // >1h past -> hide
                    snprintf(items[n_match], sizeof(items[0]), "%02d:%02d %s", ev->hour, ev->min, ev->title);
                    item_future[n_match] = 0;
                    n_match++;
                }
            } else if (strcmp(iphone_cal_date, today_str) == 0) {
                snprintf(items[n_match], sizeof(items[0]), "%s", ev->title);
                item_future[n_match] = 0;
                n_match++;
            }
        }
    }

    // 3. Look ahead into upcoming days (tomorrow, day after, ... up to +7d) to fill at least 4 lines
    for (int offset = 1; offset <= 7 && n_match < 4; offset++) {
        long target_jdn = today_jdn + offset;
        int fut_wday = ((iso_wday - 1 + offset) % 7) + 1;
        // Approximate future mday for monthly rules
        int fy = year, fm = mon, fd = mday + offset;
        while (fd > days_in_month(fy, fm)) {
            fd -= days_in_month(fy, fm);
            fm++;
            if (fm > 12) { fm = 1; fy++; }
        }
        char prefix[16];
        if (offset == 1) snprintf(prefix, sizeof(prefix), "明");
        else if (offset == 2) snprintf(prefix, sizeof(prefix), "后");
        else snprintf(prefix, sizeof(prefix), "%d/%d", fm, fd);

        // Upcoming iPhone Calendar events on target_jdn (O(log N) when sorted)
        int fstart = find_cal_jdn_start(target_jdn);
        if (fstart >= 0) {
            for (int i = fstart; i < iphone_cal_count && n_match < 4; i++) {
                IPhoneEvent *ev = &iphone_cal_events[i];
                if (ev->jdn > target_jdn) break;
                snprintf(items[n_match], sizeof(items[0]), "%s %02d:%02d %s", prefix, ev->hour, ev->min, ev->title);
                item_future[n_match] = 1;
                n_match++;
            }
        } else {
            for (int i = 0; i < iphone_cal_count && n_match < 4; i++) {
                IPhoneEvent *ev = &iphone_cal_events[i];
                if (ev->has_date && ev->jdn == target_jdn) {
                    snprintf(items[n_match], sizeof(items[0]), "%s %02d:%02d %s", prefix, ev->hour, ev->min, ev->title);
                    item_future[n_match] = 1;
                    n_match++;
                }
            }
        }
        // Upcoming recurring schedule rules on target_jdn
        for (int i = 0; i < sched_count && n_match < 4; i++) {
            if ((sched_rules[i].type == 'W' && (sched_rules[i].mask & (1u << (unsigned int)fut_wday))) ||
                (sched_rules[i].type == 'M' && (sched_rules[i].mask & (1u << (unsigned int)fd)))) {
                snprintf(items[n_match], sizeof(items[0]), "%s %s", prefix, sched_rules[i].title);
                item_future[n_match] = 1;
                n_match++;
            }
        }
    }

    // Minimalist header: crisp 4px vertical accent bar + clean label (left column x=24..364)
    fill_rect(26, 284, 4, 22, COL_BLACK);
    queue_text_ex(40, 279, 180, 32, 22, "日程事项", ALIGN_LEFT, 1, 1, 55, 255);
    if (n_match > 0) {
        char cnt[24];
        snprintf(cnt, sizeof(cnt), "%d 项", n_match);
        queue_text_ex(256, 279, 104, 32, 19, cnt, ALIGN_RIGHT, 1, 0, 110, 255);
    }

    // Always render up to 4 crisp rows (x=24..362, y=318..474)
    if (n_match == 0) {
        queue_text_ex(24, 346, 338, 84, 24, "近期无日程事项", ALIGN_CENTER, 1, 0, 115, 255);
    } else {
        int show = (n_match > 4) ? 4 : n_match;
        for (int i = 0; i < show; i++) {
            int ry = 318 + i * 39;
            int is_fut = item_future[i];
            fill_circle(38, ry + 18, 3, is_fut ? COL_GRAY_DARK : COL_BLACK);
            queue_text_ex(52, ry, 310, 36, 22, items[i], ALIGN_LEFT, 1, is_fut ? 0 : 1, is_fut ? 70 : 0, 255);
        }
    }
}

static void compose_earth_online(int year, int mon, int mday) {
    // Vertical hairline aligned with upper hero divider (x=374)
    fill_rect(374, 278, 2, 194, COL_GRAY_MID);

    // Clean rounded text box on the right of "今日事项" (x=388..576, y=284..468)
    draw_round_rect(388, 284, 188, 184, 14, 2, COL_BLACK);

    long days = earth_online_days(year, mon, mday);
    char day_str[32];
    snprintf(day_str, sizeof(day_str), "第 %ld 天", days);

    queue_text_ex(394, 302, 176, 32, 22, "Z B的地球ONLINE", ALIGN_CENTER, 1, 1, 35, 255);
    fill_rect(414, 342, 136, 1, COL_GRAY_MID);
    queue_text_ex(394, 356, 176, 56, 34, day_str, ALIGN_CENTER, 1, 1, 0, 255);
    queue_text_ex(394, 424, 176, 24, 15, "农历 1999.06.28", ALIGN_CENTER, 1, 0, 100, 255);
}

// --- Bottom-Right Study Hours Progress Card (x=388..576, y=498..774) ---
static void compose_study_card(int year, int mon, int mday, int wday) {
    // Vertical divider aligned with upper hero & middle band (x=374)
    fill_rect(374, 498, 2, 276, COL_GRAY_MID);
    draw_round_rect(388, 498, 188, 276, 14, 2, COL_BLACK);

    int actual_hh = 0, expected_hh = 0, today_logged = 0, today_hh = 0;
    get_study_week_stats(year, mon, mday, wday, &actual_hh, &expected_hh, &today_logged, &today_hh);

    queue_text_ex(394, 504, 176, 24, 19, "本周学习", ALIGN_CENTER, 1, 1, 50, 255);

    char act_s[16], prog_s[32];
    fmt_hh(actual_hh, act_s, sizeof(act_s));
    snprintf(prog_s, sizeof(prog_s), "%s / 35h", act_s);
    queue_text_ex(394, 529, 176, 28, 22, prog_s, ALIGN_CENTER, 1, 1, 0, 255);

    // Beautified progress bar (0..35h = 0..70 half-hours) with reference target marker
    int bx = 402, by = 574, bw = 160, bh = 16;
    draw_round_rect(bx, by, bw, bh, 6, 2, COL_BLACK);
    int inner_w = bw - 4;
    int fill_w = (actual_hh * inner_w) / 70;
    if (fill_w > inner_w) fill_w = inner_w;
    if (fill_w >= 4) {
        fill_round_rect(bx + 2, by + 2, fill_w, bh - 4, 4, COL_BLACK);
    } else if (fill_w > 0) {
        fill_rect(bx + 2, by + 2, fill_w, bh - 4, COL_BLACK);
    }

    if (expected_hh > 0) {
        int rx = bx + 2 + (expected_hh * inner_w) / 70;
        if (rx > bx + bw - 3) rx = bx + bw - 3;
        // Downward triangle pointer above bar (y=564..569)
        for (int dy = 0; dy < 6; dy++) {
            int half = 5 - dy;
            fill_rect(rx - half, 564 + dy, half * 2 + 1, 1, COL_BLACK);
        }
        // Contrasting reference tick inside bar
        unsigned short tick_col = (rx <= bx + 2 + fill_w) ? COL_WHITE : COL_BLACK;
        fill_rect(rx, by + 2, 2, bh - 4, tick_col);

        char ref_s[24], exp_s[16];
        fmt_hh(expected_hh, exp_s, sizeof(exp_s));
        snprintf(ref_s, sizeof(ref_s), "应学 %sh", exp_s);
        queue_text_ex(394, 593, 176, 18, 14, ref_s, ALIGN_CENTER, 1, 0, 95, 255);
    } else {
        queue_text_ex(394, 593, 176, 18, 14, "周目标 35h", ALIGN_CENTER, 1, 0, 95, 255);
    }

    // Compact status text zone (y=614..684)
    int diff_hh = actual_hh - expected_hh;
    if (expected_hh == 0 && actual_hh == 0) {
        queue_text_ex(394, 618, 176, 30, 24, "新的一周", ALIGN_CENTER, 1, 1, 0, 255);
        queue_text_ex(394, 650, 176, 30, 24, "加油！", ALIGN_CENTER, 1, 1, 55, 255);
    } else if (diff_hh < 0) {
        char d_s[16], line2[32];
        fmt_hh(-diff_hh, d_s, sizeof(d_s));
        snprintf(line2, sizeof(line2), "%s 小时", d_s);
        queue_text_ex(394, 616, 176, 28, 22, "又偷懒了", ALIGN_CENTER, 1, 1, 45, 255);
        queue_text_ex(394, 646, 176, 38, 30, line2, ALIGN_CENTER, 1, 1, 0, 255);
    } else if (diff_hh <= 6) {
        // 0 ~ 3.0 hours ahead
        queue_text_ex(394, 622, 176, 54, 38, "辛苦啦！", ALIGN_CENTER, 1, 1, 0, 255);
    } else {
        // > 3.0 hours ahead
        queue_text_ex(394, 618, 176, 58, 44, "优秀！", ALIGN_CENTER, 1, 1, 0, 255);
    }

    // Subtle hairline divider + Minimalist dual Antigravity quota rings (5h | 周)
    fill_rect(404, 688, 156, 1, COL_GRAY_MID);
    int pct_h5 = (agy_quota.valid && agy_quota.h5_pct >= 0) ? agy_quota.h5_pct : 0;
    int pct_wk = (agy_quota.valid && agy_quota.wk_pct >= 0) ? agy_quota.wk_pct : 0;
    draw_progress_ring(438, 722, 24, 5, pct_h5);
    draw_progress_ring(526, 722, 24, 5, pct_wk);

    // 5-hour cycle countdown triangle marker (5h = 18000s; rotates clockwise from 100% -> 0%)
    if (agy_quota.valid && agy_quota.h5_reset_ts > 0) {
        long rem_h5 = agy_quota.h5_reset_ts - (long)time(NULL);
        if (rem_h5 < 0) rem_h5 = 0;
        if (rem_h5 > 18000L) rem_h5 = 18000L;
        double h5_time_pct = (double)rem_h5 * 100.0 / 18000.0;
        draw_ring_marker(438, 722, 24, 5, pct_h5, h5_time_pct);
    }

    // Weekly cycle countdown triangle marker (7 days = 604800s; rotates clockwise from 100% -> 0%)
    if (agy_quota.valid && agy_quota.wk_reset_ts > 0) {
        long rem_s = agy_quota.wk_reset_ts - (long)time(NULL);
        if (rem_s < 0) rem_s = 0;
        if (rem_s > 604800L) rem_s = 604800L;
        double wk_time_pct = (double)rem_s * 100.0 / 604800.0;
        draw_ring_marker(526, 722, 24, 5, pct_wk, wk_time_pct);
    }

    char h5_s[12], wk_s[12];
    if (agy_quota.valid && agy_quota.h5_pct >= 0) snprintf(h5_s, sizeof(h5_s), "%d%%", agy_quota.h5_pct);
    else snprintf(h5_s, sizeof(h5_s), "--");
    if (agy_quota.valid && agy_quota.wk_pct >= 0) snprintf(wk_s, sizeof(wk_s), "%d%%", agy_quota.wk_pct);
    else snprintf(wk_s, sizeof(wk_s), "--");

    queue_text_ex(419, 712, 38, 20, 15, h5_s, ALIGN_CENTER, 1, 1, 0, 255);
    queue_text_ex(507, 712, 38, 20, 15, wk_s, ALIGN_CENTER, 1, 1, 0, 255);
    queue_text_ex(410, 754, 56, 16, 13, "5h", ALIGN_CENTER, 1, 0, 85, 255);
    queue_text_ex(498, 754, 56, 16, 13, "周", ALIGN_CENTER, 1, 0, 85, 255);
}

// --- Bottom-Left Interactive Monthly Calendar (x=24..360, y=490..780) ---
static void compose_calendar_panel(int cur_year, int cur_mon, int cur_mday) {
    if (cal_view_year <= 0 || cal_view_mon < 1 || cal_view_mon > 12) {
        cal_view_year = cur_year;
        cal_view_mon = cur_mon;
    }
    int vy = cal_view_year, vm = cal_view_mon;

    int col_w = 48;
    int start_x = 24; // 24 + 7*48 = 360 (< 374 divider)

    // Left/Right month switch arrows + centered "YYYY 年 M 月"
    queue_text_ex(start_x, 492, 46, 34, 24, "<", ALIGN_CENTER, 1, 1, 50, 255);
    char ym_str[32];
    snprintf(ym_str, sizeof(ym_str), "%04d 年 %d 月", vy, vm);
    queue_text_ex(start_x + 46, 494, 7 * col_w - 92, 32, 21, ym_str, ALIGN_CENTER, 1, 1, 0, 255);
    queue_text_ex(start_x + 7 * col_w - 46, 492, 46, 34, 24, ">", ALIGN_CENTER, 1, 1, 50, 255);

    static const char *hdrs[] = {"一", "二", "三", "四", "五", "六", "日"};
    int hdr_y = 530;
    for (int i = 0; i < 7; i++) {
        queue_text_ex(start_x + i * col_w, hdr_y, col_w, 22, 18, hdrs[i], ALIGN_CENTER, 1, 1, 55, 255);
    }
    fill_rect(start_x, 556, 7 * col_w, 1, COL_GRAY_MID);

    // Day of week of 1st of viewed month: JDN % 7 -> 0=Mon, 1=Tue, ..., 6=Sun
    long first_jdn = gregorian_to_jdn(vy, vm, 1);
    int first_col = (int)((first_jdn % 7 + 7) % 7);
    int dim = days_in_month(vy, vm);
    int total_rows = (first_col + dim + 6) / 7;
    int row_h = (total_rows <= 5) ? 42 : 36;
    int badge_w = 36;
    int badge_h = (total_rows <= 5) ? 32 : 28;
    int badge_xoff = (col_w - badge_w) / 2;
    int badge_yoff = (row_h - badge_h) / 2;

    int row = 0, col = first_col;
    for (int d = 1; d <= dim; d++) {
        int cx = start_x + col * col_w;
        int cy = 562 + row * row_h;
        char ds[8];
        snprintf(ds, sizeof(ds), "%d", d);
        int is_today = (vy == cur_year && vm == cur_mon && d == cur_mday);
        if (is_today) {
            fill_round_rect(cx + badge_xoff, cy + badge_yoff, badge_w, badge_h, 8, COL_BLACK);
            queue_text_ex(cx + badge_xoff, cy + badge_yoff, badge_w, badge_h, 19, ds, ALIGN_CENTER, 1, 1, 255, 0);
        } else {
            uint8_t fg = (col == 5 || col == 6) ? 75 : 0;
            queue_text_ex(cx + badge_xoff, cy + badge_yoff, badge_w, badge_h, 19, ds, ALIGN_CENTER, 1, 1, fg, 255);
        }
        col++;
        if (col >= 7) { col = 0; row++; }
    }
}

static void refresh_calendar_panel(void) {
    int year, mon, mday, wday, hour, min, sec;
    get_kobo_time(&year, &mon, &mday, &wday, &hour, &min, &sec);
    clear_text_cmds();
    fill_rect(20, 490, 348, 294, COL_WHITE);
    compose_calendar_panel(year, mon, mday);
    flush_region(20, 490, 348, 294, REFRESH_PARTIAL_AUTO);
}

static void compose_clock_screen(void) {
    fill_rect(0, 0, W, H, COL_WHITE);
    draw_status_bar();

    int year, mon, mday, wday, hour, min, sec;
    get_kobo_time(&year, &mon, &mday, &wday, &hour, &min, &sec);

    // 1. Upper Hero: Clock + Date | Weather (y=48..264)
    compose_hero_clock(year, mon, mday, wday, hour, min);
    compose_hero_weather();

    // 2. Middle Band: Today's Recurring Events + iPhone Cal | Earth Online (y=266..484)
    fill_rect(24, 264, W - 48, 2, COL_BLACK);
    compose_today_events(year, mon, mday, wday, hour, min);
    compose_earth_online(year, mon, mday);

    // 3. Bottom Band: Compact Left Calendar | Right Study Progress (y=486..784)
    fill_rect(24, 486, W - 48, 2, COL_BLACK);
    compose_calendar_panel(year, mon, mday);
    compose_study_card(year, mon, mday, wday);
}

// Fast partial refresh for Clock minute tick: keeps Weather 100% intact, zero full-screen flash!
static void render_clock_tick(int force_full) {
    if (force_full) {
        clear_text_cmds();
        load_schedule_rules();
        compose_clock_screen();
        flush_region(0, 0, W, H, REFRESH_FULL_GC16);
        return;
    }

    int year, mon, mday, wday, hour, min, sec;
    get_kobo_time(&year, &mon, &mday, &wday, &hour, &min, &sec);

    clear_text_cmds();
    fill_rect(0, 0, W, 262, COL_WHITE);
    draw_status_bar();
    compose_hero_clock(year, mon, mday, wday, hour, min);
    compose_hero_weather();
    flush_region(0, 0, W, 262, REFRESH_PARTIAL_DU);
}

// Fast partial refresh when weather, quota, or schedule rules update in background (via SIGHUP)
static void render_clock_data_refresh(void) {
    int year, mon, mday, wday, hour, min, sec;
    get_kobo_time(&year, &mon, &mday, &wday, &hour, &min, &sec);

    // 0. Refresh bottom-right Study + Antigravity quota dual-ring card
    clear_text_cmds();
    fill_rect(384, 494, 196, 284, COL_WHITE);
    compose_study_card(year, mon, mday, wday);
    flush_region(384, 494, 196, 284, REFRESH_PARTIAL_AUTO);

    // 1. Refresh Weather panel
    clear_text_cmds();
    fill_rect(374, 50, W - 374, 212, COL_WHITE);
    compose_hero_weather();
    flush_region(374, 50, W - 374, 212, REFRESH_PARTIAL_AUTO);

    // 2. Refresh middle Today's Events + Earth Online band
    clear_text_cmds();
    fill_rect(20, 268, W - 40, 216, COL_WHITE);
    compose_today_events(year, mon, mday, wday, hour, min);
    compose_earth_online(year, mon, mday);
    flush_region(20, 268, W - 40, 216, REFRESH_PARTIAL_AUTO);
}

// --- Popup Menu ---
static void render_menu(void) {
    fill_rect(0, 0, W, H, COL_WHITE);
    draw_status_bar();

    fill_round_rect(64, 104, 480, 608, 16, COL_BLACK);
    draw_round_rect(56, 96, 480, 608, 16, 4, COL_BLACK);

    queue_text(56, 108, 480, 50, 30, "菜单", ALIGN_CENTER, 1, 0, 255);
    fill_rect(92, 162, 408, 2, COL_BLACK);

    draw_button(96, 186, 400, 82, "系统信息", 28, 0);
    draw_button(96, 288, 400, 82, "无线投屏", 28, 0);
    draw_button(96, 390, 400, 82, "本地图库", 28, 0);
    draw_button(96, 492, 400, 82, "锁屏休眠", 28, 0);

    draw_button(166, 604, 260, 64, "返回", 26, 1);
}

// --- System Info ---
static void render_sysinfo(void) {
    fill_rect(0, 0, W, H, COL_WHITE);
    draw_status_bar();

    queue_text(24, 68, W - 48, 44, 30, "系统信息", ALIGN_CENTER, 1, 0, 255);
    draw_round_rect(32, 124, W - 64, 514, 14, 3, COL_BLACK);

    char ip[64], iface[32], ssid[64], bat_stat[64], uptime_str[64];
    get_active_net(ip, sizeof(ip), iface, sizeof(iface));
    get_wifi_ssid(ssid, sizeof(ssid));
    int bat = get_battery_capacity();
    get_battery_status_cn(bat_stat, sizeof(bat_stat));
    read_first_line("/proc/uptime", uptime_str, sizeof(uptime_str));
    long up_min = uptime_str[0] ? (atol(uptime_str) / 60) : 0;

    scan_gallery();
    load_weather_cache();

    char line[128];
    int y = 148, step = 58;

    snprintf(line, sizeof(line), "网络   %s", ip[0] ? "在线" : "离线");
    if (ip[0] && iface[0]) snprintf(line, sizeof(line), "网络   在线 (%s)", iface);
    queue_text(58, y, 484, 38, 24, line, ALIGN_LEFT, 1, 0, 255); y += step;

    snprintf(line, sizeof(line), "WiFi   %s", ssid[0] ? ssid : (ip[0] ? "已连接" : "未连接"));
    queue_text(58, y, 484, 38, 24, line, ALIGN_LEFT, 1, 0, 255); y += step;

    snprintf(line, sizeof(line), "地址   %s", ip[0] ? ip : "0.0.0.0");
    queue_text(58, y, 484, 38, 24, line, ALIGN_LEFT, 1, 0, 255); y += step;

    if (ip[0]) snprintf(line, sizeof(line), "投屏   http://%s:8080", ip);
    else snprintf(line, sizeof(line), "投屏   请先连接 WiFi");
    queue_text(58, y, 484, 38, 22, line, ALIGN_LEFT, 1, 0, 255); y += step;

    snprintf(line, sizeof(line), "SSH    ssh root@%s", ip[0] ? ip : "<IP>");
    queue_text(58, y, 484, 38, 22, line, ALIGN_LEFT, 1, 0, 255); y += step;

    snprintf(line, sizeof(line), "电量   %d%% · %s", bat >= 0 ? bat : 0, bat_stat);
    queue_text(58, y, 484, 38, 24, line, ALIGN_LEFT, 1, 0, 255); y += step;

    snprintf(line, sizeof(line), "图库   %d 张 · 运行 %ld 分钟", count, up_min);
    queue_text(58, y, 484, 38, 22, line, ALIGN_LEFT, 1, 0, 255); y += step;

    if (weather.valid) {
        snprintf(line, sizeof(line), "天气   %s · 更新 %s", weather.city[0] ? weather.city : "本地", weather.updated_hm);
    } else {
        snprintf(line, sizeof(line), "天气   未缓存");
    }
    queue_text(58, y, 484, 38, 22, line, ALIGN_LEFT, 1, 0, 255);

    if (status_toast[0]) {
        queue_text(32, 646, W - 64, 34, 22, status_toast, ALIGN_CENTER, 1, 0, 255);
    }

    draw_button(24, 692, 174, 76, "重连 WiFi", 23, 0);
    draw_button(213, 692, 174, 76, "更新天气", 23, 0);
    draw_button(402, 692, 174, 76, "返回", 24, 1);
}

// --- WiFi Cast ---
static int render_cast(void) {
    if (load_raw_file(CAST_TMP_FILE)) {
        if (cast_overlay) {
            fill_rect(0, 0, W, 56, COL_WHITE);
            fill_rect(0, 56, W, 2, COL_BLACK);
            if (status_toast[0]) {
                queue_text(16, 0, W - 32, 56, 24, status_toast, ALIGN_CENTER, 1, 0, 255);
            } else {
                queue_text(16, 0, W - 32, 56, 22,
                           cast_saved ? "已收藏至图库" : "轻触画面隐藏工具栏",
                           ALIGN_CENTER, 1, 0, 255);
            }

            fill_rect(0, 688, W, H - 688, COL_WHITE);
            fill_rect(0, 688, W, 2, COL_BLACK);
            draw_button(18, 704, 176, 76, cast_saved ? "已收藏" : "收藏", 25, cast_saved ? 1 : 0);
            draw_button(212, 704, 176, 76, "设锁屏", 25, 0);
            draw_button(406, 704, 176, 76, "退出", 25, 1);
            return REFRESH_PARTIAL_AUTO;
        }
        return REFRESH_FULL_GC16;
    }

    fill_rect(0, 0, W, H, COL_WHITE);
    draw_status_bar();

    queue_text(24, 88, W - 48, 44, 32, "无线投屏", ALIGN_CENTER, 1, 0, 255);
    draw_round_rect(36, 156, W - 72, 470, 14, 3, COL_BLACK);

    queue_text(50, 200, W - 100, 36, 26, "手机浏览器访问", ALIGN_CENTER, 1, 0, 255);

    char ip[64], url[96];
    get_wifi_ip(ip, sizeof(ip));
    if (ip[0]) snprintf(url, sizeof(url), "http://%s:8080", ip);
    else snprintf(url, sizeof(url), "WiFi 未连接");

    fill_round_rect(70, 274, W - 140, 82, 12, COL_BLACK);
    queue_text(78, 274, W - 156, 82, ip[0] ? 30 : 26, url, ALIGN_CENTER, 1, 255, 0);

    queue_text(60, 404, W - 120, 34, 22, "投屏默认临时显示，退出自动清理", ALIGN_CENTER, 1, 70, 255);
    queue_text(60, 448, W - 120, 34, 22, "投屏时轻触画面可收藏或设锁屏", ALIGN_CENTER, 1, 70, 255);
    queue_text(60, 492, W - 120, 34, 22, "按 Home 键随时返回时钟", ALIGN_CENTER, 1, 70, 255);

    draw_button(36, 692, 248, 76, "重连 WiFi", 25, 0);
    draw_button(316, 692, 248, 76, "返回", 25, 1);
    return REFRESH_PARTIAL_AUTO;
}

// --- Gallery ---
static void thumb(const char *path, int ox, int oy) {
    unsigned short *src = malloc(BYTES);
    int in = open(path, O_RDONLY);
    if (!src || in < 0) {
        free(src);
        if (in >= 0) close(in);
        return;
    }
    ssize_t total = 0;
    while (total < BYTES) {
        ssize_t n = read(in, (char *)src + total, BYTES - total);
        if (n <= 0) break;
        total += n;
    }
    close(in);
    if (total == BYTES) {
        for (int y = 0; y < 140; y++) {
            for (int x = 0; x < 105; x++) {
                pixel(ox + 47 + x, oy + y, src[(y * H / 140) * W + (x * W / 105)]);
            }
        }
    }
    free(src);
}

static int render_gallery(void) {
    fill_rect(0, 0, W, H, COL_WHITE);
    if (grid) {
        char hdr[64];
        snprintf(hdr, sizeof(hdr), "图库 (%d)", count);
        queue_text(20, 0, 360, 50, 26, hdr, ALIGN_LEFT, 1, 0, 255);
        draw_button(464, 6, 120, 38, "返回", 20, 1);
        fill_rect(0, 50, W, 2, COL_BLACK);

        if (count == 0) {
            queue_text(24, 340, W - 48, 40, 28, "暂无收藏图片", ALIGN_CENTER, 1, 0, 255);
            queue_text(24, 396, W - 48, 34, 22, "可在无线投屏画面轻触收藏", ALIGN_CENTER, 1, 80, 255);
        } else {
            for (int i = 0; i < 12; i++) {
                int n = page * 12 + i;
                int x = (i % 3) * 200;
                int y = 54 + (i / 3) * 165;
                if (n < count) {
                    thumb(files[n], x, y + 18);
                }
                draw_rect(x + 5, y + 3, 190, 158, 2, COL_BLACK);
                if (n < count) {
                    char s[12];
                    snprintf(s, sizeof(s), "%d", n + 1);
                    queue_text(x + 12, y + 7, 36, 22, 18, s, ALIGN_LEFT, 1, 0, 255);
                }
            }
        }

        int total_pages = (count + 11) / 12;
        if (total_pages < 1) total_pages = 1;
        draw_button(18, 724, 148, 60, "上一页", 22, 0);
        char pstr[32];
        snprintf(pstr, sizeof(pstr), "%d / %d", page + 1, total_pages);
        queue_text(180, 724, 240, 60, 24, pstr, ALIGN_CENTER, 1, 0, 255);
        draw_button(434, 724, 148, 60, "下一页", 22, 0);
        return REFRESH_PARTIAL_AUTO;
    } else {
        if (count > 0 && selected >= 0 && selected < count) {
            load_raw_file(files[selected]);
        }
        fill_rect(0, 0, W, 50, COL_WHITE);
        fill_rect(0, 50, W, 2, COL_BLACK);
        char s[64];
        snprintf(s, sizeof(s), "%d / %d", count ? selected + 1 : 0, count);
        queue_text(20, 0, 200, 50, 24, s, ALIGN_LEFT, 1, 0, 255);
        if (status_toast[0]) {
            queue_text(220, 0, 360, 50, 22, status_toast, ALIGN_RIGHT, 1, 0, 255);
        } else {
            queue_text(220, 0, 360, 50, 20, "轻触左右切图", ALIGN_RIGHT, 1, 90, 255);
        }

        fill_rect(0, 690, W, H - 690, COL_WHITE);
        fill_rect(0, 690, W, 2, COL_BLACK);
        draw_button(18, 704, 176, 76, "设锁屏", 25, 0);
        draw_button(212, 704, 176, 76, "删除", 25, 0);
        draw_button(406, 704, 176, 76, "图库", 25, 1);
        return REFRESH_FULL_GC16;
    }
}

// --- Lock Screen ---
static void render_lock(void) {
    char wp[512];
    read_first_line(WALLPAPER_PATH_FILE, wp, sizeof(wp));
    int loaded = 0;
    if (wp[0]) loaded = load_raw_file(wp);
    if (!loaded) {
        scan_gallery();
        if (count > 0) loaded = load_raw_file(files[count - 1]);
    }
    if (!loaded) loaded = load_raw_file(CAST_TMP_FILE);
    if (!loaded) {
        fill_rect(0, 0, W, H, COL_WHITE);
        draw_round_rect(36, 36, W - 72, H - 72, 16, 4, COL_BLACK);
        queue_text(60, 340, W - 120, 48, 36, "已锁屏", ALIGN_CENTER, 1, 0, 255);
        queue_text(60, 412, W - 120, 36, 22, "按按键唤醒", ALIGN_CENTER, 1, 80, 255);
    }
}

// --- Hourly Weather Detail Page (Upper = Today 24h, Lower = Tomorrow 24h) ---
static void draw_hourly_weather_card(int top_y, int card_h, int day_idx, int cur_hour) {
    int card_x = 20, card_w = W - 40;
    draw_round_rect(card_x, top_y, card_w, card_h, 14, 2, COL_BLACK);

    int base = day_idx * 24;
    int icon_code = (day_idx == 0) ? weather.cur_code : weather.tom_code;
    int tmin = (day_idx == 0) ? weather.today_min : weather.tom_min;
    int tmax = (day_idx == 0) ? weather.today_max : weather.tom_max;
    int max_pop = (day_idx == 0) ? weather.today_pop : weather.tom_pop;

    // Header row
    draw_weather_icon(card_x + 34, top_y + 30, 34, icon_code);

    char hdr_l[96], hdr_r[64];
    if (day_idx == 0) {
        snprintf(hdr_l, sizeof(hdr_l), "今天  %d°  %s  %d°~%d°",
                 weather.cur_temp, wmo_label(icon_code), tmin, tmax);
        snprintf(hdr_r, sizeof(hdr_r), "降水%d%% 湿%d%%", max_pop, weather.cur_hum);
    } else {
        snprintf(hdr_l, sizeof(hdr_l), "明天  %s  %d°~%d°",
                 wmo_label(icon_code), tmin, tmax);
        snprintf(hdr_r, sizeof(hdr_r), "最高降水 %d%%", max_pop);
    }
    queue_text_ex(card_x + 60, top_y + 12, 326, 36, 23, hdr_l, ALIGN_LEFT, 1, 1, 0, 255);
    queue_text_ex(card_x + 388, top_y + 14, 156, 32, 18, hdr_r, ALIGN_RIGHT, 1, 0, 75, 255);
    fill_rect(card_x + 14, top_y + 56, card_w - 28, 1, COL_GRAY_MID);

    if (!weather.hourly_valid) {
        queue_text_ex(card_x + 20, top_y + 140, card_w - 40, 44, 22,
                      "正在拉取逐小时预报，请点击下方「更新天气」", ALIGN_CENTER, 1, 0, 95, 255);
        return;
    }

    // Plot geometry
    int plot_x0 = card_x + 34;       // 54
    int plot_x1 = card_x + card_w - 34; // 546
    int plot_w  = plot_x1 - plot_x0; // 492

    int temp_top = top_y + 92;
    int temp_bot = top_y + 190;
    int temp_h   = temp_bot - temp_top; // 98px

    int rain_top  = top_y + 216;
    int rain_base = top_y + 276;
    int rain_h    = rain_base - rain_top; // 60px

    // Compute min/max temp across 24 hours for scaling
    int lo = weather.h_temp[base], hi = weather.h_temp[base];
    for (int h = 1; h < 24; h++) {
        int t = weather.h_temp[base + h];
        if (t < lo) lo = t;
        if (t > hi) hi = t;
    }
    if (hi - lo < 4) {
        hi = lo + 4;
    }

    int px[24], py[24];
    for (int h = 0; h < 24; h++) {
        px[h] = plot_x0 + (h * plot_w) / 23;
        py[h] = temp_bot - ((weather.h_temp[base + h] - lo) * temp_h) / (hi - lo);
    }

    // Subtle vertical dashed line for current hour on Today card
    if (day_idx == 0 && cur_hour >= 0 && cur_hour < 24) {
        int cx = px[cur_hour];
        for (int yy = top_y + 62; yy < rain_base; yy += 8) {
            fill_rect(cx, yy, 2, 4, COL_GRAY_MID);
        }
    }

    // Draw 24h smooth temperature polyline
    for (int h = 0; h < 23; h++) {
        draw_line_thick(px[h], py[h], px[h + 1], py[h + 1], 3, COL_BLACK);
    }

    // Draw dots & temperature labels at 0, 3, 6, 9, 12, 15, 18, 21
    for (int h = 0; h < 24; h += 3) {
        fill_circle(px[h], py[h], 4, COL_WHITE);
        draw_circle_ring(px[h], py[h], 4, 2, COL_BLACK);
        char ts[12];
        snprintf(ts, sizeof(ts), "%d°", weather.h_temp[base + h]);
        queue_text_ex(px[h] - 24, py[h] - 28, 48, 22, 18, ts, ALIGN_CENTER, 1, 1, 0, 255);
    }

    // Highlight current hour dot on Today
    if (day_idx == 0 && cur_hour >= 0 && cur_hour < 24) {
        fill_circle(px[cur_hour], py[cur_hour], 6, COL_BLACK);
    }

    // Draw 24h precipitation probability bars
    fill_rect(plot_x0 - 8, rain_base, plot_w + 16, 1, COL_GRAY_MID);
    int any_rain = 0;
    for (int h = 0; h < 24; h++) {
        int pop = weather.h_pop[base + h];
        if (pop > 100) pop = 100;
        if (pop < 0) pop = 0;
        if (pop >= 10) any_rain = 1;
        if (pop > 0) {
            int bh = (pop * rain_h) / 100;
            if (bh < 3) bh = 3;
            unsigned short col = (pop >= 50) ? COL_BLACK : COL_GRAY_DARK;
            fill_rect(px[h] - 6, rain_base - bh, 12, bh, col);
        }
    }

    if (!any_rain) {
        queue_text_ex(plot_x0, rain_top + 18, plot_w, 26, 18, "降水概率 < 10%", ALIGN_CENTER, 1, 0, 120, 255);
    } else {
        // Print rain % above the peak hour in each 3-hour bucket if >= 10%
        for (int g = 0; g < 8; g++) {
            int best_h = g * 3;
            int best_p = weather.h_pop[base + best_h];
            for (int k = 1; k < 3; k++) {
                int hh = g * 3 + k;
                if (weather.h_pop[base + hh] > best_p) {
                    best_p = weather.h_pop[base + hh];
                    best_h = hh;
                }
            }
            if (best_p >= 10) {
                int bh = (best_p * rain_h) / 100;
                if (bh < 3) bh = 3;
                int ly = rain_base - bh - 20;
                if (ly < rain_top - 12) ly = rain_top - 12;
                char ps[12];
                snprintf(ps, sizeof(ps), "%d%%", best_p);
                queue_text_ex(px[best_h] - 24, ly, 48, 18, 15, ps, ALIGN_CENTER, 1, 0, 50, 255);
            }
        }
    }

    // X-axis hour labels (0时 .. 21时)
    for (int h = 0; h < 24; h += 3) {
        char hs[12];
        snprintf(hs, sizeof(hs), "%d时", h);
        queue_text_ex(px[h] - 24, top_y + 284, 48, 24, 17, hs, ALIGN_CENTER, 1, 0, 70, 255);
    }
}

static void render_weather_detail(void) {
    fill_rect(0, 0, W, H, COL_WHITE);
    draw_status_bar();

    int year, mon, mday, wday, hour, min, sec;
    get_kobo_time(&year, &mon, &mday, &wday, &hour, &min, &sec);

    load_weather_cache();
    draw_hourly_weather_card(58, 318, 0, hour);
    draw_hourly_weather_card(390, 318, 1, -1);

    if (status_toast[0]) {
        queue_text(20, 712, W - 40, 24, 18, status_toast, ALIGN_CENTER, 1, 0, 255);
    } else if (weather.valid && weather.updated_hm[0]) {
        char foot[64];
        snprintf(foot, sizeof(foot), "%s · 更新于 %s", weather.city[0] ? weather.city : "本地", weather.updated_hm);
        queue_text(20, 712, W - 40, 24, 17, foot, ALIGN_CENTER, 1, 105, 255);
    }

    draw_button(20, 740, 268, 48, "更新天气", 22, 0);
    draw_button(312, 740, 268, 48, "返回桌面", 22, 1);
}

// --- Full-Screen Study Hours Check-in Prompt (STATE_STUDY_PROMPT) ---
static void render_study_prompt(void) {
    fill_rect(0, 0, W, H, COL_WHITE);
    draw_status_bar();

    int year, mon, mday, wday, hour, min, sec;
    get_kobo_time(&year, &mon, &mday, &wday, &hour, &min, &sec);
    static const char *wdays[] = {
        "星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"
    };

    queue_text_ex(24, 88, W - 48, 46, 34, "今日有效学习时长", ALIGN_CENTER, 1, 1, 0, 255);
    char dstr[48];
    snprintf(dstr, sizeof(dstr), "%d月%d日  %s", mon, mday, wdays[wday >= 0 && wday < 7 ? wday : 0]);
    queue_text_ex(24, 144, W - 48, 34, 24, dstr, ALIGN_CENTER, 1, 0, 80, 255);

    // Center value box (x=170, y=264, w=260, h=140)
    draw_round_rect(170, 264, 260, 140, 16, 3, COL_BLACK);
    char val_s[24];
    snprintf(val_s, sizeof(val_s), "%d.%d h", study_draft_hh / 2, (study_draft_hh % 2) ? 5 : 0);
    queue_text_ex(176, 274, 248, 120, 74, val_s, ALIGN_CENTER, 1, 1, 0, 255);

    // Left -0.5 and Right +0.5 big buttons
    draw_button(30, 284, 124, 100, "- 0.5", 32, 0);
    draw_button(446, 284, 124, 100, "+ 0.5", 32, 0);

    queue_text_ex(24, 428, W - 48, 30, 20, "范围 0.0 ~ 10.0 小时 · 每日目标 7.0 小时", ALIGN_CENTER, 1, 0, 95, 255);

    // Confirm button
    draw_button(110, 520, 380, 88, "确认打卡", 32, 1);

    if (!study_prompt_forced) {
        draw_button(190, 636, 220, 62, "取消返回", 24, 0);
    } else {
        queue_text_ex(24, 646, W - 48, 30, 19, "完成后自动返回主桌面", ALIGN_CENTER, 1, 0, 110, 255);
    }
}

static void refresh_study_prompt_value(void) {
    clear_text_cmds();
    fill_rect(176, 272, 248, 124, COL_WHITE);
    char val_s[24];
    snprintf(val_s, sizeof(val_s), "%d.%d h", study_draft_hh / 2, (study_draft_hh % 2) ? 5 : 0);
    queue_text_ex(176, 274, 248, 120, 74, val_s, ALIGN_CENTER, 1, 1, 0, 255);
    flush_region(176, 272, 248, 124, REFRESH_PARTIAL_DU);
}

static void render_mode(int refresh_override);

static void open_study_prompt(int forced) {
    int yr, mo, md, wd, hr, mn, sc;
    get_kobo_time(&yr, &mo, &md, &wd, &hr, &mn, &sc);
    int logged = 0, t_hh = 12;
    get_study_week_stats(yr, mo, md, wd, NULL, NULL, &logged, &t_hh);
    study_draft_hh = logged ? t_hh : 12; // default 6.0h
    study_prompt_forced = forced;
    ui_state = STATE_STUDY_PROMPT;
    render_mode(REFRESH_FULL_GC16);
}

static void render_day_agenda(void) {
    fill_rect(0, 0, W, H, COL_WHITE);
    draw_status_bar();

    long target_jdn = gregorian_to_jdn(agenda_year, agenda_mon, agenda_mday);
    int iso_wday = (int)((target_jdn % 7 + 7) % 7) + 1; // 1=Mon..7=Sun
    static const char *wd_cn[] = {"", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六", "星期日"};

    char hdr[64];
    snprintf(hdr, sizeof(hdr), "%04d年%d月%d日  %s", agenda_year, agenda_mon, agenda_mday, wd_cn[iso_wday]);
    queue_text_ex(24, 68, W - 48, 44, 28, hdr, ALIGN_CENTER, 1, 1, 0, 255);
    draw_round_rect(28, 124, W - 56, 544, 14, 3, COL_BLACK);

    char lines[12][128];
    int n_lines = 0;

    // 1. iCloud ICS events on this date (O(log N) when sorted)
    int astart = find_cal_jdn_start(target_jdn);
    if (astart >= 0) {
        for (int i = astart; i < iphone_cal_count && n_lines < 12; i++) {
            IPhoneEvent *ev = &iphone_cal_events[i];
            if (ev->jdn > target_jdn) break;
            if (ev->hour == 0 && ev->min == 0) {
                snprintf(lines[n_lines++], sizeof(lines[0]), "全天  %s", ev->title);
            } else {
                snprintf(lines[n_lines++], sizeof(lines[0]), "%02d:%02d  %s", ev->hour, ev->min, ev->title);
            }
        }
    } else {
        for (int i = 0; i < iphone_cal_count && n_lines < 12; i++) {
            IPhoneEvent *ev = &iphone_cal_events[i];
            if (ev->has_date && ev->jdn == target_jdn) {
                if (ev->hour == 0 && ev->min == 0) {
                    snprintf(lines[n_lines++], sizeof(lines[0]), "全天  %s", ev->title);
                } else {
                    snprintf(lines[n_lines++], sizeof(lines[0]), "%02d:%02d  %s", ev->hour, ev->min, ev->title);
                }
            }
        }
    }
    // 2. Recurring schedule rules on this date
    for (int i = 0; i < sched_count && n_lines < 12; i++) {
        if ((sched_rules[i].type == 'W' && (sched_rules[i].mask & (1u << (unsigned int)iso_wday))) ||
            (sched_rules[i].type == 'M' && agenda_mday >= 1 && agenda_mday <= 31 && (sched_rules[i].mask & (1u << (unsigned int)agenda_mday)))) {
            snprintf(lines[n_lines++], sizeof(lines[0]), "[重复] %s", sched_rules[i].title);
        }
    }

    if (n_lines == 0) {
        queue_text_ex(48, 350, W - 96, 50, 28, "当日无日程安排", ALIGN_CENTER, 1, 0, 105, 255);
    } else {
        int show = (n_lines > 9) ? 9 : n_lines;
        int row_h = (show <= 6) ? 74 : 54;
        int fsz = (show <= 6) ? 26 : 22;
        for (int i = 0; i < show; i++) {
            int ry = 148 + i * row_h;
            fill_circle(54, ry + row_h / 2 - 2, 4, COL_BLACK);
            queue_text_ex(72, ry, W - 116, row_h - 6, fsz, lines[i], ALIGN_LEFT, 1, 1, 0, 255);
            if (i < show - 1) {
                fill_rect(54, ry + row_h - 3, W - 108, 1, COL_GRAY_LIGHT);
            }
        }
    }

    draw_button(28, 694, 168, 72, "前一天", 24, 0);
    draw_button(216, 694, 168, 72, "返回", 24, 1);
    draw_button(404, 694, 168, 72, "后一天", 24, 0);
}

static void shift_agenda_day(int delta) {
    agenda_mday += delta;
    if (agenda_mday < 1) {
        agenda_mon--;
        if (agenda_mon < 1) { agenda_mon = 12; agenda_year--; }
        agenda_mday = days_in_month(agenda_year, agenda_mon);
    } else if (agenda_mday > days_in_month(agenda_year, agenda_mon)) {
        agenda_mday = 1;
        agenda_mon++;
        if (agenda_mon > 12) { agenda_mon = 1; agenda_year++; }
    }
    cal_view_year = agenda_year;
    cal_view_mon = agenda_mon;
}

// --- Progress Tracker Screen (STATE_TRACKER, 600x800) ---
static void draw_tracker_nav(void) {
    if (tracker_task_count == 0) {
        queue_text_ex(24, 58, W - 48, 38, 26, "进度追踪", ALIGN_CENTER, 1, 1, 0, 255);
        return;
    }

    const TrackerTask *t = &tracker_tasks[tracker_task_idx];
    int multi = (tracker_task_count > 1);

    // Symmetric left/right pill switcher buttons (y=58..96)
    draw_round_rect(24, 58, 46, 38, 10, multi ? 2 : 1, multi ? COL_BLACK : COL_GRAY_LIGHT);
    queue_text_ex(24, 58, 46, 38, 20, "◀", ALIGN_CENTER, 1, multi ? 1 : 0, multi ? 0 : 185, 255);

    queue_text_ex(80, 56, 440, 42, 25, t->name, ALIGN_CENTER, 1, 1, 0, 255);

    draw_round_rect(530, 58, 46, 38, 10, multi ? 2 : 1, multi ? COL_BLACK : COL_GRAY_LIGHT);
    queue_text_ex(530, 58, 46, 38, 20, "▶", ALIGN_CENTER, 1, multi ? 1 : 0, multi ? 0 : 185, 255);
}

static void draw_tracker_progress_card(void) {
    if (tracker_task_count == 0) return;

    // Rounded hero card (x=24..576, y=106..210, w=552, h=104)
    draw_round_rect(24, 106, 552, 104, 14, 2, COL_BLACK);

    int idxs[MAX_TRACKER_SUBS];
    int n = get_task_subindices(tracker_task_idx, idxs, MAX_TRACKER_SUBS);
    int done_cnt = 0, done_w = 0, total_w = 0;
    for (int i = 0; i < n; i++) {
        const TrackerSub *s = &tracker_subs[idxs[i]];
        total_w += s->weight;
        if (s->done) {
            done_cnt++;
            done_w += s->weight;
        }
    }

    char pct_str[24];
    if (total_w == 0) {
        snprintf(pct_str, sizeof(pct_str), "0%%");
    } else {
        int tenths = (done_w * 1000 + total_w / 2) / total_w;
        if (tenths % 10 == 0) {
            snprintf(pct_str, sizeof(pct_str), "%d%%", tenths / 10);
        } else {
            snprintf(pct_str, sizeof(pct_str), "%d.%d%%", tenths / 10, tenths % 10);
        }
    }
    queue_text_ex(42, 114, 220, 54, 42, pct_str, ALIGN_LEFT, 1, 1, 0, 255);

    char stat_top[64], stat_bot[64];
    snprintf(stat_top, sizeof(stat_top), "已完成 %d / %d 项", done_cnt, n);
    snprintf(stat_bot, sizeof(stat_bot), "权重 %d / %d  ·  任务 %d/%d",
             done_w, total_w, tracker_task_idx + 1, tracker_task_count);
    queue_text_ex(268, 118, 290, 26, 19, stat_top, ALIGN_RIGHT, 1, 1, 35, 255);
    queue_text_ex(268, 144, 290, 22, 15, stat_bot, ALIGN_RIGHT, 1, 0, 100, 255);

    // Sleek full-width progress bar with subtle 25% / 50% / 75% tick marks
    int bx = 42, by = 178, bw = 516, bh = 16;
    draw_round_rect(bx, by, bw, bh, 8, 2, COL_BLACK);
    int inner_w = bw - 4;
    int fill_w = 0;
    if (total_w > 0 && done_w > 0) {
        fill_w = (done_w * inner_w) / total_w;
        if (fill_w > inner_w) fill_w = inner_w;
        if (fill_w >= 6) {
            fill_round_rect(bx + 2, by + 2, fill_w, bh - 4, 6, COL_BLACK);
        } else if (fill_w > 0) {
            fill_rect(bx + 2, by + 2, fill_w, bh - 4, COL_BLACK);
        }
    }
    for (int q = 1; q <= 3; q++) {
        int tx = bx + 2 + (inner_w * q) / 4;
        unsigned short tick_col = (tx <= bx + 2 + fill_w) ? COL_WHITE : COL_GRAY_MID;
        fill_rect(tx, by + 3, 1, bh - 6, tick_col);
    }
}

static void draw_tracker_row(int row_idx, const TrackerSub *s, int is_next_undone, int draw_divider) {
    int ry = TRACKER_LIST_Y + row_idx * TRACKER_ROW_H;

    // Next-up accent bar (matches "今日事项" header style)
    if (is_next_undone) {
        fill_rect(14, ry + 16, 4, 36, COL_BLACK);
    }

    // Left checkbox (cx=28, cy=ry+20, cs=28, r=7)
    int cx = 28, cy = ry + 20, cs = 28;
    if (s->done) {
        fill_round_rect(cx, cy, cs, cs, 7, COL_BLACK);
        draw_line_thick(cx + 6, cy + 15, cx + 12, cy + 21, 3, COL_WHITE);
        draw_line_thick(cx + 12, cy + 21, cx + 22, cy + 8, 3, COL_WHITE);
    } else {
        draw_round_rect(cx, cy, cs, cs, 7, 2, COL_BLACK);
    }

    // Middle title
    queue_text_ex(70, ry + 8, 440, 52, 23, s->title, ALIGN_LEFT, 1, s->done ? 0 : 1, s->done ? 130 : 0, 255);

    // 3-tier weight badge (×1 / ×2 / ×3) at wx=518, wy=ry+19, ww=54, wh=30, r=8
    int wx = 518, wy = ry + 19, ww = 54, wh = 30;
    char w_str[12];
    snprintf(w_str, sizeof(w_str), "×%d", s->weight);
    if (s->weight >= 3) {
        if (s->done) {
            draw_round_rect(wx, wy, ww, wh, 8, 1, COL_GRAY_MID);
            queue_text_ex(wx, wy, ww, wh, 17, w_str, ALIGN_CENTER, 1, 0, 120, 255);
        } else {
            fill_round_rect(wx, wy, ww, wh, 8, COL_BLACK);
            queue_text_ex(wx, wy, ww, wh, 17, w_str, ALIGN_CENTER, 1, 1, 255, 0);
        }
    } else if (s->weight == 2) {
        draw_round_rect(wx, wy, ww, wh, 8, 2, s->done ? COL_GRAY_MID : COL_BLACK);
        queue_text_ex(wx, wy, ww, wh, 17, w_str, ALIGN_CENTER, 1, 1, s->done ? 120 : 0, 255);
    } else {
        draw_round_rect(wx, wy, ww, wh, 8, 1, COL_GRAY_LIGHT);
        queue_text_ex(wx, wy, ww, wh, 17, w_str, ALIGN_CENTER, 1, 0, s->done ? 140 : 100, 255);
    }

    // Indented hairline divider
    if (draw_divider) {
        fill_rect(70, ry + TRACKER_ROW_H - 1, 502, 1, COL_GRAY_LIGHT);
    }
}

static void draw_tracker_page_dots(void) {
    draw_circle_ring(290, 782, 4, 2, COL_GRAY_MID);
    fill_circle(310, 782, 4, COL_BLACK);
}

static void draw_tracker_list(void) {
    if (tracker_task_count == 0) {
        draw_round_rect(56, 236, 488, 252, 16, 2, COL_BLACK);
        queue_text_ex(76, 266, 448, 42, 26, "暂无追踪任务", ALIGN_CENTER, 1, 1, 25, 255);
        char ip[64], url[96];
        get_wifi_ip(ip, sizeof(ip));
        if (ip[0]) snprintf(url, sizeof(url), "http://%s:8080", ip);
        else snprintf(url, sizeof(url), "http://<Kobo-IP>:8080");
        queue_text_ex(76, 324, 448, 32, 20, "请在浏览器打开控制台「进度追踪」添加", ALIGN_CENTER, 1, 0, 85, 255);
        fill_round_rect(120, 370, 360, 48, 10, COL_BLACK);
        queue_text_ex(126, 370, 348, 48, 21, url, ALIGN_CENTER, 1, 1, 255, 0);
        queue_text_ex(76, 434, 448, 28, 17, "左右滑动或按 Home 键返回主桌面", ALIGN_CENTER, 1, 0, 115, 255);
        return;
    }

    int idxs[MAX_TRACKER_SUBS];
    int n = get_task_subindices(tracker_task_idx, idxs, MAX_TRACKER_SUBS);
    if (n == 0) {
        draw_round_rect(56, 268, 488, 180, 16, 2, COL_BLACK);
        queue_text_ex(76, 308, 448, 42, 24, "当前任务暂无子任务", ALIGN_CENTER, 1, 1, 45, 255);
        queue_text_ex(76, 362, 448, 34, 18, "可在 8080 网页端批量粘贴或编号生成", ALIGN_CENTER, 1, 0, 105, 255);
        return;
    }

    int first_undone_idx = -1;
    for (int i = 0; i < n; i++) {
        if (!tracker_subs[idxs[i]].done) {
            first_undone_idx = i;
            break;
        }
    }

    int max_scroll = n - TRACKER_VISIBLE_ROWS;
    if (max_scroll < 0) max_scroll = 0;
    if (tracker_scroll > max_scroll) tracker_scroll = max_scroll;
    if (tracker_scroll < 0) tracker_scroll = 0;

    int show = n - tracker_scroll;
    if (show > TRACKER_VISIBLE_ROWS) show = TRACKER_VISIBLE_ROWS;
    for (int r = 0; r < show; r++) {
        int pos = tracker_scroll + r;
        draw_tracker_row(r, &tracker_subs[idxs[pos]], (pos == first_undone_idx), (r < show - 1));
    }

    // Minimalist 4px scrollbar on the far right when scrollable (x=586, y=228..760)
    if (n > TRACKER_VISIBLE_ROWS) {
        int track_x = 586, track_y = 228, track_h = 532;
        fill_rect(track_x + 1, track_y, 2, track_h, COL_GRAY_LIGHT);
        int thumb_h = (track_h * TRACKER_VISIBLE_ROWS) / n;
        if (thumb_h < 32) thumb_h = 32;
        int thumb_y = track_y + ((track_h - thumb_h) * tracker_scroll) / max_scroll;
        fill_round_rect(track_x, thumb_y, 4, thumb_h, 2, COL_BLACK);
    }
}

static void render_tracker(void) {
    fill_rect(0, 0, W, H, COL_WHITE);
    draw_status_bar();
    draw_tracker_nav();
    draw_tracker_progress_card();
    draw_tracker_list();
    draw_tracker_page_dots();
}

static void refresh_tracker_list(void) {
    if (++tracker_du_count >= 12) {
        tracker_du_count = 0;
        render_mode(REFRESH_FULL_GC16);
        return;
    }
    clear_text_cmds();
    fill_rect(10, 218, W - 16, 552, COL_WHITE);
    draw_tracker_list();
    flush_region(10, 218, W - 16, 552, REFRESH_PARTIAL_DU);
}

static void refresh_tracker_after_toggle(int r) {
    (void)r;
    if (++tracker_du_count >= 12) {
        tracker_du_count = 0;
        render_mode(REFRESH_FULL_GC16);
        return;
    }
    // Single atomic grayscale partial refresh over progress card + list (zero nav overprint)
    clear_text_cmds();
    fill_rect(10, 104, W - 16, 666, COL_WHITE);
    draw_tracker_progress_card();
    draw_tracker_list();
    flush_region(10, 104, W - 16, 666, REFRESH_PARTIAL_AUTO);
}

static void render_mode(int refresh_override) {
    clear_text_cmds();
    int mode = REFRESH_PARTIAL_AUTO;

    switch (ui_state) {
        case STATE_CLOCK:
            compose_clock_screen();
            mode = REFRESH_PARTIAL_AUTO;
            break;
        case STATE_MENU:
            render_menu();
            mode = REFRESH_PARTIAL_AUTO;
            break;
        case STATE_SYSINFO:
            render_sysinfo();
            mode = REFRESH_PARTIAL_AUTO;
            break;
        case STATE_CAST:
            mode = render_cast();
            break;
        case STATE_GALLERY:
            mode = render_gallery();
            break;
        case STATE_LOCK:
            render_lock();
            mode = REFRESH_FULL_WAIT;
            break;
        case STATE_WEATHER:
            render_weather_detail();
            mode = REFRESH_PARTIAL_AUTO;
            break;
        case STATE_STUDY_PROMPT:
            render_study_prompt();
            mode = REFRESH_FULL_GC16;
            break;
        case STATE_DAY_AGENDA:
            render_day_agenda();
            mode = REFRESH_PARTIAL_AUTO;
            break;
        case STATE_TRACKER:
            render_tracker();
            mode = REFRESH_PARTIAL_AUTO;
            break;
    }
    if (refresh_override >= 0) mode = refresh_override;
    flush_region(0, 0, W, H, mode);
}

static void render(void) {
    render_mode(-1);
}

static void enter_lock_mode(void) {
    ui_state = STATE_LOCK;
    study_prompt_forced = 0;
    status_toast[0] = '\0';
    last_presence_probe = time(NULL);
    int lf = open(LOCK_FLAG_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (lf >= 0) close(lf);
    // Keep Wi-Fi in idle 802.11 PSM instead of tearing down wpa_supplicant/dhd.ko
    // (avoids Linux 2.6.35 SDIO driver freezes and makes 1-min wake_probe 100% reliable)
    render_mode(REFRESH_FULL_WAIT);
}

static void exit_lock_mode(void) {
    unlink(LOCK_FLAG_FILE);
    unlink(REQ_LOCK_FLAG_FILE);
    last_manual_wake = time(NULL);
    cal_view_year = 0;
    cal_view_mon = 0;
    ui_state = STATE_CLOCK;
    status_toast[0] = '\0';
    load_weather_cache();
    load_schedule_rules();
    load_iphone_calendar();
    load_study_log();
    load_tracker_data();
    load_automation_config();
    render_mode(REFRESH_FULL_GC16);
}

static void trigger_wifi_retry(void) {
    snprintf(status_toast, sizeof(status_toast), "正在重连 WiFi...");
    render();
    if (access(WIFI_SCRIPT, R_OK) == 0) {
        int rc = system("/bin/sh " WIFI_SCRIPT " retry >/dev/null 2>&1");
        (void)rc;
    }
    char ip[64];
    get_wifi_ip(ip, sizeof(ip));
    if (ip[0]) snprintf(status_toast, sizeof(status_toast), "已连接: %s", ip);
    else snprintf(status_toast, sizeof(status_toast), "未获取到 IP");
    render();
}

static void trigger_weather_force(void) {
    snprintf(status_toast, sizeof(status_toast), "正在更新天气...");
    render();
    if (access(SYNC_SCRIPT, R_OK) == 0) {
        int rc = system("/bin/sh " SYNC_SCRIPT " weather force >/dev/null 2>&1");
        (void)rc;
    }
    load_weather_cache();
    if (weather.valid) {
        snprintf(status_toast, sizeof(status_toast), "天气已更新 (%s)", weather.updated_hm);
    } else {
        snprintf(status_toast, sizeof(status_toast), "天气更新失败");
    }
    render();
}

static void handle_tap(int x, int y) {
    if (x < 0) x = 0;
    if (x >= W) x = W - 1;
    if (y < 0) y = 0;
    if (y >= H) y = H - 1;

    status_toast[0] = '\0';

    switch (ui_state) {
        case STATE_CLOCK:
            // Tap right weather area (x>=374, y=48..264) to open Today/Tomorrow hourly weather detail
            if (x >= 374 && y >= 48 && y <= 264) {
                load_weather_cache();
                ui_state = STATE_WEATHER;
                render();
                if (!weather.hourly_valid) {
                    spawn_bg_sync("weather force");
                }
            } else if (x < 374 && y >= 266 && y <= 320) {
                // Tap "日程事项" header to force an immediate iCloud calendar refresh
                spawn_bg_sync("calendar force");
            } else if (x >= 374 && y >= 688) {
                // Tap dual quota rings to force an immediate Antigravity quota refresh
                spawn_bg_sync("quota force");
            } else if (x >= 374 && y >= 486) {
                // Tap bottom-right Study Card upper area to manually log/edit today's study hours
                open_study_prompt(0);
            } else if (x < 374 && y >= 486 && y <= 536) {
                // Calendar month header: < prev | center reset to today | > next
                int yr, mo, md, wd, hr, mn, sc;
                get_kobo_time(&yr, &mo, &md, &wd, &hr, &mn, &sc);
                if (cal_view_year <= 0) { cal_view_year = yr; cal_view_mon = mo; }
                if (x < 82) {
                    cal_view_mon--;
                    if (cal_view_mon < 1) { cal_view_mon = 12; cal_view_year--; }
                } else if (x > 296) {
                    cal_view_mon++;
                    if (cal_view_mon > 12) { cal_view_mon = 1; cal_view_year++; }
                } else {
                    cal_view_year = yr;
                    cal_view_mon = mo;
                }
                refresh_calendar_panel();
            } else if (x >= 24 && x < 360 && y >= 560 && y <= 784) {
                // Tap a date cell on the calendar -> open day agenda popup
                int yr, mo, md, wd, hr, mn, sc;
                get_kobo_time(&yr, &mo, &md, &wd, &hr, &mn, &sc);
                if (cal_view_year <= 0) { cal_view_year = yr; cal_view_mon = mo; }
                long first_jdn = gregorian_to_jdn(cal_view_year, cal_view_mon, 1);
                int first_col = (int)((first_jdn % 7 + 7) % 7);
                int dim = days_in_month(cal_view_year, cal_view_mon);
                int total_rows = (first_col + dim + 6) / 7;
                int row_h = (total_rows <= 5) ? 42 : 36;
                int col = (x - 24) / 48;
                int row = (y - 562) / row_h;
                int d = row * 7 + col - first_col + 1;
                if (col >= 0 && col < 7 && row >= 0 && d >= 1 && d <= dim) {
                    agenda_year = cal_view_year;
                    agenda_mon = cal_view_mon;
                    agenda_mday = d;
                    ui_state = STATE_DAY_AGENDA;
                    render();
                }
            }
            break;

        case STATE_DAY_AGENDA:
            if (y >= 686) {
                if (x < 200) {
                    shift_agenda_day(-1);
                    render();
                } else if (x > 396) {
                    shift_agenda_day(1);
                    render();
                } else {
                    ui_state = STATE_CLOCK;
                    render();
                }
            }
            break;

        case STATE_STUDY_PROMPT:
            if (y >= 260 && y <= 410 && x < 170) {
                // -0.5h (min 0.0h)
                if (study_draft_hh > 0) {
                    study_draft_hh--;
                    refresh_study_prompt_value();
                }
            } else if (y >= 260 && y <= 410 && x > 430) {
                // +0.5h (max 10.0h = 20 half-hours)
                if (study_draft_hh < 20) {
                    study_draft_hh++;
                    refresh_study_prompt_value();
                }
            } else if (y >= 510 && y <= 618 && x >= 90 && x <= 510) {
                // Confirm check-in
                int yr, mo, md, wd, hr, mn, sc;
                get_kobo_time(&yr, &mo, &md, &wd, &hr, &mn, &sc);
                save_study_entry(yr, mo, md, study_draft_hh);
                study_prompt_forced = 0;
                ui_state = STATE_CLOCK;
                render_mode(REFRESH_FULL_GC16);
            } else if (!study_prompt_forced && y >= 626 && y <= 710 && x >= 170 && x <= 430) {
                ui_state = STATE_CLOCK;
                render_mode(REFRESH_FULL_GC16);
            }
            break;

        case STATE_WEATHER:
            if (y >= 724) {
                if (x < 300) {
                    trigger_weather_force();
                } else {
                    ui_state = STATE_CLOCK;
                    render();
                }
            }
            break;

        case STATE_MENU:
            if (x >= 96 && x <= 496 && y >= 186 && y <= 268) {
                ui_state = STATE_SYSINFO;
                render();
            } else if (x >= 96 && x <= 496 && y >= 288 && y <= 370) {
                cast_overlay = 0;
                cast_saved = has_raw_file(CAST_SAVED_FLAG);
                ui_state = STATE_CAST;
                render();
            } else if (x >= 96 && x <= 496 && y >= 390 && y <= 472) {
                scan_gallery();
                grid = 1;
                page = 0;
                ui_state = STATE_GALLERY;
                render();
            } else if (x >= 96 && x <= 496 && y >= 492 && y <= 574) {
                enter_lock_mode();
            } else {
                ui_state = STATE_CLOCK;
                render();
            }
            break;

        case STATE_SYSINFO:
            if (y >= 680) {
                if (x < 205) {
                    trigger_wifi_retry();
                } else if (x < 395) {
                    trigger_weather_force();
                } else {
                    ui_state = STATE_CLOCK;
                    render();
                }
            }
            break;

        case STATE_CAST:
            if (has_raw_file(CAST_TMP_FILE)) {
                if (!cast_overlay) {
                    cast_overlay = 1;
                    render();
                } else if (y >= 688) {
                    if (x < 200) {
                        if (!cast_saved) {
                            char saved_path[512];
                            if (save_cast_to_gallery(saved_path, sizeof(saved_path))) {
                                snprintf(status_toast, sizeof(status_toast), "已收藏至图库");
                            } else {
                                snprintf(status_toast, sizeof(status_toast), "收藏失败");
                            }
                        } else {
                            snprintf(status_toast, sizeof(status_toast), "已在图库中");
                        }
                        render();
                    } else if (x < 400) {
                        char saved_path[512];
                        if (!cast_saved) {
                            if (save_cast_to_gallery(saved_path, sizeof(saved_path))) {
                                set_lock_wallpaper(saved_path);
                                snprintf(status_toast, sizeof(status_toast), "已收藏并设锁屏");
                            }
                        } else {
                            read_first_line(CAST_SAVED_FLAG, saved_path, sizeof(saved_path));
                            if (saved_path[0]) {
                                set_lock_wallpaper(saved_path);
                                snprintf(status_toast, sizeof(status_toast), "已设锁屏壁纸");
                            }
                        }
                        render();
                    } else {
                        unlink(CAST_TMP_FILE);
                        unlink(CAST_SAVED_FLAG);
                        cast_overlay = 0;
                        ui_state = STATE_CLOCK;
                        render_mode(REFRESH_FULL_GC16);
                    }
                } else {
                    cast_overlay = 0;
                    render();
                }
            } else {
                if (y >= 680) {
                    if (x < 300) {
                        trigger_wifi_retry();
                    } else {
                        ui_state = STATE_CLOCK;
                        render();
                    }
                }
            }
            break;

        case STATE_GALLERY:
            if (grid) {
                if (y < 52 && x >= 440) {
                    ui_state = STATE_CLOCK;
                } else if (y >= 54 && y < 714) {
                    int n = page * 12 + ((y - 54) / 165) * 3 + (x / 200);
                    if (n >= 0 && n < count) {
                        selected = n;
                        grid = 0;
                    }
                } else if (y >= 714) {
                    if (x < 220 && page > 0) page--;
                    else if (x >= 380 && page < (count - 1) / 12) page++;
                }
                render();
            } else {
                if (y < 56) {
                    grid = 1;
                    scan_gallery();
                } else if (y >= 690) {
                    if (x < 200 && count > 0) {
                        set_lock_wallpaper(files[selected]);
                        snprintf(status_toast, sizeof(status_toast), "已设锁屏");
                    } else if (x >= 200 && x < 400 && count > 0) {
                        unlink(files[selected]);
                        scan_gallery();
                        if (count == 0) grid = 1;
                        page = selected / 12;
                    } else {
                        grid = 1;
                        scan_gallery();
                    }
                } else if (count > 0) {
                    selected = (selected + (x < 300 ? -1 : 1) + count) % count;
                }
                render();
            }
            break;

        case STATE_TRACKER:
            if (y >= 50 && y <= 102 && tracker_task_count > 1) {
                if (x < 96) {
                    tracker_task_idx = (tracker_task_idx - 1 + tracker_task_count) % tracker_task_count;
                    tracker_autoscroll_to_first_undone();
                    tracker_du_count = 0;
                    render_mode(REFRESH_FULL_GC16);
                } else if (x > 504) {
                    tracker_task_idx = (tracker_task_idx + 1) % tracker_task_count;
                    tracker_autoscroll_to_first_undone();
                    tracker_du_count = 0;
                    render_mode(REFRESH_FULL_GC16);
                }
            } else if (y >= TRACKER_LIST_Y && y < TRACKER_LIST_Y + TRACKER_VISIBLE_ROWS * TRACKER_ROW_H) {
                int r = (y - TRACKER_LIST_Y) / TRACKER_ROW_H;
                int idxs[MAX_TRACKER_SUBS];
                int n = get_task_subindices(tracker_task_idx, idxs, MAX_TRACKER_SUBS);
                int pos = tracker_scroll + r;
                if (r >= 0 && r < TRACKER_VISIBLE_ROWS && pos >= 0 && pos < n) {
                    tracker_subs[idxs[pos]].done ^= 1;
                    save_tracker_subtasks();
                    refresh_tracker_after_toggle(r);
                }
            }
            break;

        case STATE_LOCK:
            break;
    }
}

static void handle_touch_end(int sx, int sy, int ex, int ey) {
    int dx = ex - sx;
    int dy = ey - sy;
    int adx = abs(dx);
    int ady = abs(dy);

    // 1. Horizontal swipe: snappy 90px flick (safe now that pre-BTN_TOUCH=1 packets are ignored)
    if (adx >= 90 && adx * 10 >= ady * 15) {
        if (ui_state == STATE_LOCK || ui_state == STATE_STUDY_PROMPT) {
            return;
        }
        if (ui_state == STATE_CLOCK) {
            load_tracker_data();
            tracker_autoscroll_to_first_undone();
            ui_state = STATE_TRACKER;
            tracker_du_count = 0;
            render_mode(REFRESH_PARTIAL_AUTO);
        } else if (ui_state == STATE_TRACKER) {
            ui_state = STATE_CLOCK;
            render_mode(REFRESH_PARTIAL_AUTO);
        }
        return;
    }

    // 2. Vertical swipe inside Progress Tracker: scroll subtasks proportionally
    if (ui_state == STATE_TRACKER && ady >= 50 && ady * 10 >= adx * 14) {
        int idxs[MAX_TRACKER_SUBS];
        int n = get_task_subindices(tracker_task_idx, idxs, MAX_TRACKER_SUBS);
        int max_scroll = n - TRACKER_VISIBLE_ROWS;
        if (max_scroll <= 0) return;

        int rows = (ady + 35) / 70;
        if (rows < 2) rows = 2;
        if (rows > 7) rows = 7;

        int old_scroll = tracker_scroll;
        if (dy < 0) tracker_scroll += rows; // swipe up -> scroll down
        else tracker_scroll -= rows;        // swipe down -> scroll up

        if (tracker_scroll < 0) tracker_scroll = 0;
        if (tracker_scroll > max_scroll) tracker_scroll = max_scroll;
        if (tracker_scroll != old_scroll) {
            refresh_tracker_list();
        }
        return;
    }

    // 3. Regular tap fallback: unconditionally tap final exact 600x800 (ex, ey)
    handle_tap(ex, ey);
}

static void on_sigterm(int s) { (void)s; running = 0; }
static void on_sigusr1(int s) { (void)s; got_cast_signal = 1; }
static void on_sigusr2(int s) { (void)s; got_time_signal = 1; }
static void on_sighup(int s)  { (void)s; got_data_signal = 1; }

static long long now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000LL + tv.tv_usec / 1000;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--selftest")) {
        printf("kobo-gallery: musl+FBInk (%s) weather-ui OK\n", fbink_version());
        return 0;
    }

    frame = malloc(BYTES);
    if (!frame) return 1;

    int krc = system("killall -TERM sickel fickel strickel hindenburg nickel adobe-fulfillment on-animator.sh kobo-dashboard-listen.sh 2>/dev/null");
    (void)krc;
    usleep(400000);
    krc = system("killall -9 sickel fickel strickel hindenburg nickel kobo-dashboard-listen.sh 2>/dev/null");
    (void)krc;
    usleep(100000);

    int wdfd = open("/dev/watchdog", O_WRONLY | O_NONBLOCK);
    if (wdfd >= 0) {
        ssize_t wn = write(wdfd, "V", 1);
        (void)wn;
        close(wdfd);
    }

    // Singleton self-heal: cleanly stop any previous instance recorded in PID_FILE
    FILE *opf = fopen(PID_FILE, "r");
    if (opf) {
        int old_pid = 0;
        if (fscanf(opf, "%d", &old_pid) == 1 && old_pid > 1 && old_pid != (int)getpid()) {
            if (kill((pid_t)old_pid, 0) == 0) {
                kill((pid_t)old_pid, SIGTERM);
                for (int w = 0; w < 5; w++) {
                    usleep(100000);
                    if (kill((pid_t)old_pid, 0) != 0) break;
                }
                if (kill((pid_t)old_pid, 0) == 0) {
                    kill((pid_t)old_pid, SIGKILL);
                    usleep(100000);
                }
            }
        }
        fclose(opf);
    }

    FILE *pf = fopen(PID_FILE, "w");
    if (pf) { fprintf(pf, "%d\n", (int)getpid()); fclose(pf); }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sigterm;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sa.sa_handler = on_sigusr1;
    sigaction(SIGUSR1, &sa, NULL);
    sa.sa_handler = on_sigusr2;
    sigaction(SIGUSR2, &sa, NULL);
    sa.sa_handler = on_sighup;
    sigaction(SIGHUP, &sa, NULL);
    // Auto-reap async child processes (zero zombies)
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    sa.sa_flags = SA_NOCLDWAIT;
    sigaction(SIGCHLD, &sa, NULL);

    unlink(LOCK_FLAG_FILE);
    unlink(REQ_LOCK_FLAG_FILE);
    init_fbink();
    load_weather_cache();
    load_quota_cache();
    load_schedule_rules();
    load_iphone_calendar();
    load_study_log();
    load_tracker_data();
    load_automation_config();

    struct pollfd pfds[4];
    int nfds = 0;
    for (int i = 0; i < 4; i++) {
        char dev[32];
        snprintf(dev, sizeof(dev), "/dev/input/event%d", i);
        int fd = open(dev, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) {
            fcntl(fd, F_SETFD, FD_CLOEXEC);
            ioctl(fd, EVIOCGRAB, 1);
            pfds[nfds].fd = fd;
            pfds[nfds].events = POLLIN;
            nfds++;
        }
    }

    scan_gallery();
    int yr, mo, md, wd, hr, last_rendered_min = -1, last_rendered_mday = -1, sc;
    get_kobo_time(&yr, &mo, &md, &wd, &hr, &last_rendered_min, &sc);
    last_rendered_mday = md;

    render_mode(REFRESH_FULL_GC16);

    // Kick off scheduled sync (24h time / 3h weather / 1m calendar) in background right after first paint
    time_t last_sync_attempt = time(NULL);
    time_t last_cal_sync = time(NULL);
    int last_auto_lock_day = -1;
    int last_auto_unlock_day = -1;
    spawn_bg_sync("auto");

    int cur_x = 0, cur_y = 0, touch_down = 0;
    int touch_start_x = 0, touch_start_y = 0;
    int got_start_x = 0, got_start_y = 0;
    long long last_tap_ms = 0;
    long long last_key_ms = 0;

    while (running) {
        if (got_cast_signal) {
            got_cast_signal = 0;
            if (ui_state != STATE_LOCK) {
                cast_overlay = 0;
                cast_saved = has_raw_file(CAST_SAVED_FLAG);
                status_toast[0] = '\0';
                ui_state = STATE_CAST;
                render_mode(REFRESH_FULL_GC16);
            }
        }

        if (got_time_signal) {
            got_time_signal = 0;
            if (ui_state == STATE_LOCK) {
                exit_lock_mode();
                get_kobo_time(&yr, &mo, &md, &wd, &hr, &last_rendered_min, &sc);
                last_rendered_mday = md;
            } else {
                ui_state = STATE_CLOCK;
                status_toast[0] = '\0';
                refresh_kobo_tz_offset();
                load_weather_cache();
                load_schedule_rules();
                load_iphone_calendar();
                load_study_log();
                load_tracker_data();
                load_automation_config();
                get_kobo_time(&yr, &mo, &md, &wd, &hr, &last_rendered_min, &sc);
                last_rendered_mday = md;
                render_mode(REFRESH_FULL_GC16);
            }
        }

        if (got_data_signal) {
            got_data_signal = 0;
            if (access(REQ_LOCK_FLAG_FILE, F_OK) == 0) {
                unlink(REQ_LOCK_FLAG_FILE);
                if ((ui_state == STATE_CLOCK || ui_state == STATE_TRACKER) && auto_cfg.iphone_enabled) {
                    enter_lock_mode();
                    continue;
                }
            }
            load_weather_cache();
            load_quota_cache();
            load_schedule_rules();
            load_iphone_calendar();
            load_study_log();
            load_tracker_data();
            load_automation_config();
            if (ui_state == STATE_CLOCK) {
                render_clock_data_refresh();
            } else if (ui_state == STATE_TRACKER) {
                tracker_du_count = 0;
                render();
            } else if (ui_state == STATE_SYSINFO || ui_state == STATE_WEATHER || ui_state == STATE_DAY_AGENDA) {
                render();
            }
        }

        int cur_min = 0, cur_sec = 0;
        get_kobo_time(&yr, &mo, &md, &wd, &hr, &cur_min, &cur_sec);
        int day_key = yr * 10000 + mo * 100 + md;
        int cur_hm = hr * 60 + cur_min;
        time_t now_s = time(NULL);

        // 1. Scheduled auto-lock & auto-unlock (default 00:00 lock / 06:30 unlock)
        if (auto_cfg.sched_lock_enabled) {
            if (ui_state != STATE_LOCK && cur_hm == auto_cfg.lock_hm && last_auto_lock_day != day_key) {
                last_auto_lock_day = day_key;
                enter_lock_mode();
            } else if (ui_state == STATE_LOCK && cur_hm == auto_cfg.unlock_hm && last_auto_unlock_day != day_key) {
                last_auto_unlock_day = day_key;
                exit_lock_mode();
                last_rendered_min = cur_min;
                last_rendered_mday = md;
            }
        }

        // 2. Bidirectional iPhone LAN presence check:
        //    - Locked (outside night sleep window): wake_probe every 1 minute
        //    - Unlocked on Clock or Tracker screen: away_probe every 10 minutes (:00/:10/:20/:30/:40/:50)
        if (auto_cfg.iphone_enabled && (ui_state == STATE_CLOCK || ui_state == STATE_TRACKER || (ui_state == STATE_LOCK && !is_in_sleep_window(cur_hm)))) {
            int iv = (ui_state == STATE_LOCK) ? 1 : 10;
            int probe_due = 0;
            long slot = (long)day_key * 1440L + (long)cur_hm;
            if ((cur_min % iv == 0) && slot != last_presence_slot) {
                probe_due = 1;
            }
            if (probe_due) {
                last_presence_slot = slot;
                last_presence_probe = now_s;
                if (ui_state == STATE_LOCK) {
                    spawn_presence_probe("wake_probe");
                } else if ((ui_state == STATE_CLOCK || ui_state == STATE_TRACKER) && (now_s - last_manual_wake >= 50)) {
                    spawn_presence_probe("away_probe");
                }
            }
        }

        int timeout_ms = 25000;
        if (ui_state == STATE_CLOCK || ui_state == STATE_TRACKER) {
            // Mandatory weekday study check-in prompt after 20:00 if not logged today
            int iso_wday = (wd == 0) ? 7 : wd;
            if (iso_wday >= 1 && iso_wday <= 5 && hr >= 20) {
                int logged = 0;
                get_study_week_stats(yr, mo, md, wd, NULL, NULL, &logged, NULL);
                if (!logged) {
                    open_study_prompt(1);
                    continue;
                }
            }

            if (cur_min != last_rendered_min || md != last_rendered_mday) {
                if (md != last_rendered_mday) {
                    cal_view_year = 0;
                    cal_view_mon = 0;
                }
                int full_clear = (md != last_rendered_mday) || (cur_min % 15 == 0);
                last_rendered_min = cur_min;
                last_rendered_mday = md;
                if (ui_state == STATE_CLOCK) {
                    render_clock_tick(full_clear);
                } else {
                    clear_text_cmds();
                    fill_rect(0, 0, W, 46, COL_WHITE);
                    draw_status_bar();
                    flush_region(0, 0, W, 46, REFRESH_PARTIAL_DU);
                }
            }

            // Periodic 3h weather & 24h time check (non-blocking background script, 10-min retry cooldown)
            int weather_due = (!weather.valid) || (now_s - weather.updated_ts >= WEATHER_REFRESH_SEC);
            if ((weather_due && now_s - last_sync_attempt >= 600) || (now_s - last_sync_attempt >= TIME_REFRESH_SEC)) {
                last_sync_attempt = now_s;
                spawn_bg_sync("auto");
            }
            // Periodic 10-min iCloud ICS calendar & Antigravity quota sync while screen is awake
            if (now_s - last_cal_sync >= 600) {
                last_cal_sync = now_s;
                spawn_bg_sync("periodic");
            }

            timeout_ms = (60 - cur_sec) * 1000 + 200;
        }

        int pr = poll(pfds, (nfds_t)nfds, timeout_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;

        for (int i = 0; i < nfds; i++) {
            if (!(pfds[i].revents & POLLIN)) continue;
            struct input_event ev;
            while (read(pfds[i].fd, &ev, sizeof(ev)) == sizeof(ev)) {
                if (ev.type == EV_ABS) {
                    // zForce-ir-touch (ABS=1030003) emits ABS_X/ABS_Y (NOT ABS_MT_POSITION_X/Y).
                    // Pre-BTN_TOUCH=1 packets can contain a stale 90deg-rotated coord, so only
                    // latch touch_start_x/y AFTER touch_down == 1.
                    if (ev.code == ABS_X || ev.code == ABS_MT_POSITION_X) {
                        if (touch_down && !got_start_x) {
                            touch_start_x = ev.value;
                            got_start_x = 1;
                        }
                        cur_x = ev.value;
                    } else if (ev.code == ABS_Y || ev.code == ABS_MT_POSITION_Y) {
                        if (touch_down && !got_start_y) {
                            touch_start_y = ev.value;
                            got_start_y = 1;
                        }
                        cur_y = ev.value;
                    } else if (ev.code == ABS_MT_TRACKING_ID && ev.value == -1 && touch_down) {
                        touch_down = 0;
                        int sx = got_start_x ? touch_start_x : cur_x;
                        int sy = got_start_y ? touch_start_y : cur_y;
                        got_start_x = 0; got_start_y = 0;
                        if (now_ms() - last_tap_ms > 220) {
                            handle_touch_end(sx, sy, cur_x, cur_y);
                            last_tap_ms = now_ms();
                        }
                    }
                } else if (ev.type == EV_KEY) {
                    if (ev.code == BTN_TOUCH || ev.code == BTN_MOUSE) {
                        if (ev.value == 1) {
                            touch_down = 1;
                            got_start_x = 0; got_start_y = 0;
                        } else if (ev.value == 0 && touch_down) {
                            touch_down = 0;
                            int sx = got_start_x ? touch_start_x : cur_x;
                            int sy = got_start_y ? touch_start_y : cur_y;
                            got_start_x = 0; got_start_y = 0;
                            if (now_ms() - last_tap_ms > 220) {
                                handle_touch_end(sx, sy, cur_x, cur_y);
                                last_tap_ms = now_ms();
                            }
                        }
                    } else if (ev.value == 1) {
                        long long t = now_ms();
                        if (t - last_key_ms <= 300) continue;
                        last_key_ms = t;

                        if (ev.code == KEY_POWER || ev.code == KEY_SLEEP || ev.code == KEY_WAKEUP) {
                            if (ui_state == STATE_LOCK) exit_lock_mode();
                            else enter_lock_mode();
                        } else {
                            // Front Home physical button:
                            // - In LOCK -> wake to Clock
                            // - In CLOCK (home) -> open Menu
                            // - In Menu or any subpage -> return to Clock
                            if (ui_state == STATE_LOCK) {
                                exit_lock_mode();
                            } else if (ui_state == STATE_CLOCK) {
                                ui_state = STATE_MENU;
                                status_toast[0] = '\0';
                                render();
                            } else if (ui_state == STATE_STUDY_PROMPT && study_prompt_forced) {
                                // Mandatory check-in: ignore Home key until submitted
                            } else {
                                if (ui_state == STATE_CAST) {
                                    unlink(CAST_TMP_FILE);
                                    unlink(CAST_SAVED_FLAG);
                                }
                                ui_state = STATE_CLOCK;
                                status_toast[0] = '\0';
                                load_weather_cache();
                                load_schedule_rules();
                                render_mode(REFRESH_FULL_GC16);
                            }
                        }
                    }
                }
            }
        }
    }

    for (int i = 0; i < nfds; i++) {
        ioctl(pfds[i].fd, EVIOCGRAB, 0);
        close(pfds[i].fd);
    }
    cleanup_fbink();
    unlink(LOCK_FLAG_FILE);
    unlink(REQ_LOCK_FLAG_FILE);
    unlink(PID_FILE);
    free(frame);
    return 0;
}
