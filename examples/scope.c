/* VTS Scope: a touch oscilloscope hero frame, 960x360, pure C11 + vts.h + libm.
 *
 * Zero GUI libraries and zero external assets: the dark graticule, the two
 * glowing traces, the measurement cursors, the trigger reference line and the
 * touch reticle are all rasterised into the RGB888 frame, and every label is
 * the small 5x7 bitmap font below.
 *
 * Touch: tap anywhere (for example 680,140) to toggle preset A <-> B.  The
 * waveform frequency doubles and the X1/X2 cursors move to a new pair of
 * positions.  The frame is redrawn only when the touch state changes.
 *
 * Build: cc -std=c11 -O2 -Iinclude src/vts.c examples/scope.c -lm -o vts_scope
 * Run:   vts_scope 960 360   (normally launched by tools/vscreen.py)
 */
#include "vts.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define W 960
#define H 360
#define PX 30                    /* graticule panel: 10 x 8 major divisions */
#define PY 60
#define PW 900
#define PH 240
#define PR 10
#define PX1 (PX + PW)
#define PY1 (PY + PH)
#define CX (PX + PW / 2)
#define CY (PY + PH / 2)
#define TRIG_Y (CY - 32)         /* trigger reference level */
#define HINT_X 680               /* default reticle: the advertised tap point */
#define HINT_Y 140
#define GLOW_R 15

#define COL_HI 0xEEF6FF
#define COL_MUTE 0x7B97B3
#define COL_BORDER 0x2A4C69
#define COL_CYAN 0x3BF5C8
#define COL_ORANGE 0xFF9D4F
#define COL_LAV 0xC7B2FF

static uint8_t fb[W * H * 3];

/* ------------------------------------------------------------------ pixels */

static void set_px(int x, int y, uint32_t c)
{
    if (x < 0 || y < 0 || x >= W || y >= H) return;
    uint8_t *p = fb + (y * W + x) * 3;
    p[0] = (uint8_t)(c >> 16); p[1] = (uint8_t)(c >> 8); p[2] = (uint8_t)c;
}

static void blend_px(int x, int y, uint32_t c, float a)
{
    if (x < 0 || y < 0 || x >= W || y >= H) return;
    uint8_t *p = fb + (y * W + x) * 3;
    p[0] = (uint8_t)(p[0] + ((int)((c >> 16) & 255) - p[0]) * a);
    p[1] = (uint8_t)(p[1] + ((int)((c >> 8) & 255) - p[1]) * a);
    p[2] = (uint8_t)(p[2] + ((int)(c & 255) - p[2]) * a);
}

static void add_px(int x, int y, float r, float g, float b)
{
    if (x < 0 || y < 0 || x >= W || y >= H) return;
    uint8_t *p = fb + (y * W + x) * 3;
    float v = p[0] + r; p[0] = v > 255 ? 255 : (uint8_t)v;
    v = p[1] + g; p[1] = v > 255 ? 255 : (uint8_t)v;
    v = p[2] + b; p[2] = v > 255 ? 255 : (uint8_t)v;
}

/* ------------------------------------------------------------ rounded boxes */

/* True when (x,y) lies inside the rounded rectangle.  r == 0 is a plain box. */
static int rr_in(int x, int y, int x0, int y0, int w, int h, int r)
{
    if (x < x0 || y < y0 || x >= x0 + w || y >= y0 + h) return 0;
    int dx = x < x0 + r ? x0 + r - x : x >= x0 + w - r ? x - (x0 + w - r - 1) : 0;
    int dy = y < y0 + r ? y0 + r - y : y >= y0 + h - r ? y - (y0 + h - r - 1) : 0;
    return dx * dx + dy * dy <= r * r;
}

static void fill_rr(int x0, int y0, int w, int h, int r, uint32_t c, float a)
{
    for (int y = y0; y < y0 + h; ++y)
        for (int x = x0; x < x0 + w; ++x)
            if (rr_in(x, y, x0, y0, w, h, r)) blend_px(x, y, c, a);
}

static void stroke_rr(int x0, int y0, int w, int h, int r, uint32_t c, float a)
{
    for (int y = y0; y < y0 + h; ++y)
        for (int x = x0; x < x0 + w; ++x)
            if (rr_in(x, y, x0, y0, w, h, r) && !rr_in(x + 1, y + 1, x0 + 1, y0 + 1, w - 2, h - 2, r > 0 ? r - 1 : 0))
                blend_px(x, y, c, a);
}

/* Inside the graticule, one pixel in from its border. */
static int in_plot(int x, int y)
{
    return rr_in(x, y, PX + 1, PY + 1, PW - 2, PH - 2, PR - 1);
}

/* ------------------------------------------------------------- 5x7 typeface */

static const char GLYPHS[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.,:-+/%'!?=";
static const uint8_t FONT[][5] = {          /* one byte per column, bit 0 = top */
    {0x00, 0x00, 0x00, 0x00, 0x00},         /*   */
    {0x7E, 0x11, 0x11, 0x11, 0x7E},         /* A */
    {0x7F, 0x49, 0x49, 0x49, 0x36},         /* B */
    {0x3E, 0x41, 0x41, 0x41, 0x22},         /* C */
    {0x7F, 0x41, 0x41, 0x22, 0x1C},         /* D */
    {0x7F, 0x49, 0x49, 0x49, 0x41},         /* E */
    {0x7F, 0x09, 0x09, 0x09, 0x01},         /* F */
    {0x3E, 0x41, 0x49, 0x49, 0x7A},         /* G */
    {0x7F, 0x08, 0x08, 0x08, 0x7F},         /* H */
    {0x00, 0x41, 0x7F, 0x41, 0x00},         /* I */
    {0x20, 0x40, 0x41, 0x3F, 0x01},         /* J */
    {0x7F, 0x08, 0x14, 0x22, 0x41},         /* K */
    {0x7F, 0x40, 0x40, 0x40, 0x40},         /* L */
    {0x7F, 0x02, 0x0C, 0x02, 0x7F},         /* M */
    {0x7F, 0x04, 0x08, 0x10, 0x7F},         /* N */
    {0x3E, 0x41, 0x41, 0x41, 0x3E},         /* O */
    {0x7F, 0x09, 0x09, 0x09, 0x06},         /* P */
    {0x3E, 0x41, 0x51, 0x21, 0x5E},         /* Q */
    {0x7F, 0x09, 0x19, 0x29, 0x46},         /* R */
    {0x46, 0x49, 0x49, 0x49, 0x31},         /* S */
    {0x01, 0x01, 0x7F, 0x01, 0x01},         /* T */
    {0x3F, 0x40, 0x40, 0x40, 0x3F},         /* U */
    {0x1F, 0x20, 0x40, 0x20, 0x1F},         /* V */
    {0x3F, 0x40, 0x38, 0x40, 0x3F},         /* W */
    {0x63, 0x14, 0x08, 0x14, 0x63},         /* X */
    {0x07, 0x08, 0x70, 0x08, 0x07},         /* Y */
    {0x61, 0x51, 0x49, 0x45, 0x43},         /* Z */
    {0x3E, 0x51, 0x49, 0x45, 0x3E},         /* 0 */
    {0x00, 0x42, 0x7F, 0x40, 0x00},         /* 1 */
    {0x42, 0x61, 0x51, 0x49, 0x46},         /* 2 */
    {0x21, 0x41, 0x45, 0x4B, 0x31},         /* 3 */
    {0x18, 0x14, 0x12, 0x7F, 0x10},         /* 4 */
    {0x27, 0x45, 0x45, 0x45, 0x39},         /* 5 */
    {0x3C, 0x4A, 0x49, 0x49, 0x30},         /* 6 */
    {0x01, 0x71, 0x09, 0x05, 0x03},         /* 7 */
    {0x36, 0x49, 0x49, 0x49, 0x36},         /* 8 */
    {0x06, 0x49, 0x49, 0x29, 0x1E},         /* 9 */
    {0x00, 0x60, 0x60, 0x00, 0x00},         /* . */
    {0x00, 0x50, 0x30, 0x00, 0x00},         /* , */
    {0x00, 0x36, 0x36, 0x00, 0x00},         /* : */
    {0x08, 0x08, 0x08, 0x08, 0x08},         /* - */
    {0x08, 0x08, 0x3E, 0x08, 0x08},         /* + */
    {0x20, 0x10, 0x08, 0x04, 0x02},         /* / */
    {0x23, 0x13, 0x08, 0x64, 0x62},         /* % */
    {0x00, 0x05, 0x03, 0x00, 0x00},         /* ' */
    {0x00, 0x00, 0x5F, 0x00, 0x00},         /* ! */
    {0x02, 0x01, 0x51, 0x09, 0x06},         /* ? */
    {0x14, 0x14, 0x14, 0x14, 0x14},         /* = */
};
_Static_assert(sizeof GLYPHS - 1 == sizeof FONT / sizeof FONT[0], "glyph table");

static int glyph_index(char c)
{
    if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    const char *p = strchr(GLYPHS, c);
    return p ? (int)(p - GLYPHS) : 0;
}

/* Width of a string in pixels; characters advance 6*sc (5 columns + 1 gap). */
static int tw(const char *s, int sc)
{
    return (int)strlen(s) * 6 * sc - sc;
}

static void text(int x, int y, const char *s, int sc, uint32_t c)
{
    for (; *s; ++s, x += 6 * sc) {
        const uint8_t *g = FONT[glyph_index(*s)];
        for (int col = 0; col < 5; ++col)
            for (int row = 0; row < 7; ++row)
                if (g[col] & (1u << row))
                    for (int dy = 0; dy < sc; ++dy)
                        for (int dx = 0; dx < sc; ++dx)
                            set_px(x + col * sc + dx, y + row * sc + dy, c);
    }
}

/* A small scale-1 pill; returns its width. */
static int pill(int x, int y, const char *s, uint32_t fg, uint32_t line, uint32_t bg)
{
    int w = tw(s, 1) + 20;
    fill_rr(x, y, w, 20, 10, bg, 0.96f);
    stroke_rr(x, y, w, 20, 10, line, 0.95f);
    text(x + 10, y + 6, s, 1, fg);
    return w;
}

/* ------------------------------------------------------------------ presets */

typedef struct {
    const char *mode, *f1, *f2, *dt, *t1, *t2;
    float cyc1, cyc2, amp1, amp2, ph1, ph2;
    int cur1, cur2;             /* cursor x positions: 225 px = 1.00 ms */
} Preset;

static const Preset PRESET[2] = {
    /* 10 div x 400 us = 4 ms window: 4 cycles = 1.00 kHz, 3 cycles = 0.75 kHz */
    {"A", "1.00KHZ", "0.75KHZ", "1.60MS", "0.80MS", "2.40MS",
     4.0f, 3.0f, 72.0f, 52.0f, 0.40f, 2.10f, 210, 570},
    {"B", "2.00KHZ", "1.50KHZ", "2.00MS", "1.20MS", "3.20MS",
     8.0f, 6.0f, 72.0f, 52.0f, 1.05f, 0.35f, 300, 750},
};

typedef struct {
    VtsTouch seen;
    bool alt, drawn, have_touch, pressed;
    int mark_x, mark_y;
} Scope;

static Scope scope;

/* ------------------------------------------------------------ static canvas */

static void paint_background(void)
{
    for (int y = 0; y < H; ++y) {
        float t = (float)y / (H - 1);
        uint8_t c[3] = {(uint8_t)(4 + 5 * t), (uint8_t)(8 + 8 * t), (uint8_t)(15 + 15 * t)};
        for (int x = 0; x < W; ++x)
            memcpy(fb + (y * W + x) * 3, c, 3);
    }
}

static void paint_panel(void)
{
    for (int y = PY; y < PY1; ++y) {
        float v = 1.0f - fabsf((float)(y - CY)) / (PH * 0.5f);   /* 1 mid, 0 edge */
        uint8_t c[3] = {(uint8_t)(7 + 3 * v), (uint8_t)(15 + 5 * v), (uint8_t)(25 + 8 * v)};
        for (int x = PX; x < PX1; ++x)
            if (rr_in(x, y, PX, PY, PW, PH, PR))
                memcpy(fb + (y * W + x) * 3, c, 3);
    }
}

static void paint_grid(void)
{
    /* minor lines every 18 px / 6 px, major every 90 px / 30 px */
    for (int i = 1; i < 50; ++i) {
        int x = PX + i * 18;
        uint32_t c = i == 25 ? 0x2E5678 : i % 5 == 0 ? 0x1B3852 : 0x102335;
        for (int y = PY + 2; y < PY1 - 2; ++y)
            if (in_plot(x, y)) set_px(x, y, c);
    }
    for (int j = 1; j < 40; ++j) {
        int y = PY + j * 6;
        uint32_t c = j == 20 ? 0x2E5678 : j % 5 == 0 ? 0x1B3852 : 0x102335;
        for (int x = PX + 2; x < PX1 - 2; ++x)
            if (in_plot(x, y)) set_px(x, y, c);
    }
    /* little ruler ticks along the centre crosshair */
    for (int i = 1; i < 50; ++i)
        if (i % 5 != 0)
            for (int d = -3; d <= 3; ++d) set_px(PX + i * 18, CY + d, 0x44739A);
    for (int j = 1; j < 40; ++j)
        if (j % 5 != 0)
            for (int d = -3; d <= 3; ++d) set_px(CX + d, PY + j * 6, 0x44739A);
}

static void paint_trigger(void)
{
    for (int x = PX + 4; x < PX1 - 4; ++x) {
        if ((x - PX) % 16 >= 10) continue;                     /* 10 on, 6 off */
        if (!in_plot(x, TRIG_Y)) continue;
        add_px(x, TRIG_Y, 44, 62, 84);
        add_px(x, TRIG_Y + 1, 12, 16, 24);
    }
}

static void paint_band(int x1, int x2)
{
    for (int y = PY + 2; y < PY1 - 2; ++y)
        for (int x = x1 + 1; x < x2; ++x)
            if (in_plot(x, y)) blend_px(x, y, 0x8C7BFF, 0.08f);
}

/* One x column of a glowing trace: tight bright core plus a soft wide halo. */
static void glow_column(int x, float fy, const int rgb[3])
{
    int y0 = (int)floorf(fy);
    for (int y = y0 - GLOW_R; y <= y0 + GLOW_R; ++y) {
        if (y < PY + 2 || y >= PY1 - 2 || !in_plot(x, y)) continue;
        float d = (float)y - fy;
        float w = expf(-d * d / (2.0f * 1.7f * 1.7f)) + 0.26f * expf(-d * d / (2.0f * 7.5f * 7.5f));
        add_px(x, y, rgb[0] * w, rgb[1] * w, rgb[2] * w);
    }
}

static void paint_waves(const Preset *p)
{
    static const int ch1[3] = {68, 255, 208};
    static const int ch2[3] = {255, 150, 60};
    for (int x = PX + 2; x < PX1 - 2; ++x) {
        float u = (float)(x - PX) / (float)PW;
        float a = sinf(6.2831853f * p->cyc1 * u + p->ph1);
        float b = sinf(6.2831853f * p->cyc2 * u + p->ph2);
        glow_column(x, CY - p->amp1 * a, ch1);
        glow_column(x, CY - p->amp2 * b, ch2);
    }
}

static void cursor_line(int x)
{
    for (int y = PY + 3; y < PY1 - 3; ++y) {
        if (!in_plot(x, y) || (y - PY) % 12 >= 7) continue;   /* 7 on, 5 off */
        add_px(x, y, 172, 146, 255);
        add_px(x - 1, y, 38, 30, 72);
        add_px(x + 1, y, 38, 30, 72);
    }
}

/* Reticle: a soft mint halo, a white-hot ring, four ticks and a centre dot.
 * A faint dark disc under the ring keeps it readable over dense traces. */
static void paint_touch(int x, int y, bool pressed)
{
    for (int dy = -13; dy <= 13; ++dy)
        for (int dx = -13; dx <= 13; ++dx)
            if (dx * dx + dy * dy <= 13 * 13) blend_px(x + dx, y + dy, 0x030A10, 0.34f);
    for (int dy = -26; dy <= 26; ++dy)
        for (int dx = -26; dx <= 26; ++dx) {
            float r2 = (float)(dx * dx + dy * dy);
            if (r2 > 26 * 26) continue;
            float g = expf(-r2 / (2.0f * 9.0f * 9.0f));
            add_px(x + dx, y + dy, 34.0f * g, 120.0f * g, 112.0f * g);
        }
    int ring = pressed ? 12 : 11;
    for (int dy = -20; dy <= 20; ++dy)
        for (int dx = -20; dx <= 20; ++dx) {
            float r = sqrtf((float)(dx * dx + dy * dy));
            if (fabsf(r - ring) < 1.1f) add_px(x + dx, y + dy, 220, 255, 250);
            if (pressed && fabsf(r - 17.5f) < 0.9f) add_px(x + dx, y + dy, 76, 180, 172);
            if (r < 3.4f) add_px(x + dx, y + dy, 200, 250, 244);
        }
    for (int t = 15; t <= 22; ++t) {
        add_px(x + t, y, 190, 250, 242); add_px(x - t, y, 190, 250, 242);
        add_px(x, y + t, 190, 250, 242); add_px(x, y - t, 190, 250, 242);
        add_px(x + t, y + 1, 70, 100, 98); add_px(x - t, y + 1, 70, 100, 98);
        add_px(x + 1, y + t, 70, 100, 98); add_px(x + 1, y - t, 70, 100, 98);
    }
    if (pressed) {                                            /* hot white core */
        for (int dy = -2; dy <= 2; ++dy)
            for (int dx = -2; dx <= 2; ++dx)
                if (dx * dx + dy * dy <= 4) add_px(x + dx, y + dy, 80, 90, 90);
    }
}

/* ------------------------------------------------------------- plot overlays */

static void chip(int x, int y, const char *label, uint32_t col)
{
    fill_rr(x, y, 48, 20, 10, 0x0B1725, 0.95f);
    stroke_rr(x, y, 48, 20, 10, 0x274766, 0.9f);
    for (int dy = -5; dy <= 5; ++dy)
        for (int dx = -5; dx <= 5; ++dx) {
            float g = expf(-(float)(dx * dx + dy * dy) / 7.0f) * 0.5f;
            add_px(x + 12 + dx, y + 10 + dy, ((col >> 16) & 255) * g,
                   ((col >> 8) & 255) * g, (col & 255) * g);
        }
    for (int dy = -2; dy <= 2; ++dy)
        for (int dx = -2; dx <= 2; ++dx)
            if (dx * dx + dy * dy <= 4) set_px(x + 12 + dx, y + 10 + dy, col);
    text(x + 21, y + 6, label, 1, col);
}

static void freq_card(const Preset *p)
{
    const int x = PX1 - 16 - 112, y = PY + 6, w = 112, h = 38;
    fill_rr(x - 3, y - 3, w + 6, h + 6, 11, COL_CYAN, 0.05f);    /* faint aura */
    fill_rr(x, y, w, h, 8, 0x0A1724, 0.97f);
    stroke_rr(x, y, w, h, 8, 0x285249, 0.95f);
    text(x + 12, y + 7, "CH1 FREQ", 1, 0x6FA9A0);
    text(x + 12, y + 18, p->f1, 2, 0x53FFD5);
}

static void cursor_tag(int cx, const char *s)
{
    int w = tw(s, 1) + 20;
    int x = cx - w / 2, y = PY + 8;
    fill_rr(x, y, w, 20, 10, 0x15142C, 0.96f);
    stroke_rr(x, y, w, 20, 10, 0x5B4B93, 0.95f);
    text(x + 10, y + 6, s, 1, 0xE4D8FF);
}

static void delta_card(const Preset *p, int x1, int x2)
{
    const int w = 114, h = 32;
    int x = (x1 + x2) / 2 - w / 2, y = PY1 - 12 - h;
    fill_rr(x - 3, y - 3, w + 6, h + 6, 10, COL_LAV, 0.055f);
    fill_rr(x, y, w, h, 8, 0x121226, 0.96f);
    stroke_rr(x, y, w, h, 8, 0x4A3F78, 0.95f);
    text(x + 12, y + 12, "DT", 1, 0x9C88D8);
    text(x + 31, y + 9, p->dt, 2, 0xE2D5FF);
}

static void trigger_tag(void)
{
    pill(PX + 10, TRIG_Y - 10, "TRIG", 0xBBD0E4, 0x3E5C78, 0x0B1826);
}

static int overlaps(int x, int y, int w, int h, int x0, int y0, int x1, int y1)
{
    return x < x1 && x + w > x0 && y < y1 && y + h > y0;
}

static void touch_tag(const Scope *d)
{
    const char *s = d->have_touch ? "TOUCH" : "TAP HERE";
    int w = tw(s, 1) + 20, h = 20;
    int x = d->mark_x + 20, y = d->mark_y - 32;
    if (x + w > PX1 - 10) x = d->mark_x - 20 - w;
    if (y < PY + 10) y = d->mark_y + 20;
    if (x < PX + 10) x = PX + 10;
    if (y + h > PY1 - 10) y = PY1 - 10 - h;
    /* never sit on the top-right frequency card */
    int fx = PX1 - 128, fy = PY + 6, left = d->mark_x - 20 - w;
    if (overlaps(x, y, w, h, fx, fy, fx + 112, fy + 38)) {
        if (left >= PX + 10 && left + w <= fx) x = left;
        else if (d->mark_y + 20 + h <= PY1 - 10) y = d->mark_y + 20;
    }
    fill_rr(x, y, w, h, 10, 0x0C1D26, 0.95f);
    stroke_rr(x, y, w, h, 10, d->pressed ? 0x7DFFF0 : 0x3A7C80, 0.95f);
    text(x + 10, y + 6, s, 1, d->pressed ? 0xF4FFFD : 0xC9F7EF);
}

/* --------------------------------------------------------------- chrome bars */

static void paint_header(const Preset *p)
{
    for (int x = 28; x <= W - 28; ++x) blend_px(x, 46, 0x16304A, 0.8f);

    /* mint tile with a little waveform cut out of it */
    fill_rr(28, 12, 22, 22, 6, COL_CYAN, 1.0f);
    for (int i = 0; i < 14; ++i) {
        int y = 23 - (int)roundf(4.2f * sinf((float)i * 1.15f + 0.4f));
        set_px(32 + i, y, 0x07131F);
        set_px(32 + i, y + 1, 0x07131F);
    }

    text(62, 16, "VTS", 2, 0xF2F9FF);
    text(104, 16, "//", 2, 0x3D6685);
    text(134, 16, "SCOPE", 2, COL_CYAN);
    for (int y = 17; y <= 29; ++y) blend_px(202, y, 0x24435F, 0.9f);
    text(212, 20, "TOUCH OSCILLOSCOPE", 1, 0x7391AD);

    /* status pills, right aligned */
    int xt = W - 28 - 72;                                     /* TRIG'D */
    fill_rr(xt, 13, 72, 20, 10, 0x0B1C19, 0.96f);
    stroke_rr(xt, 13, 72, 20, 10, 0x1E4B3E, 0.95f);
    for (int dy = -4; dy <= 4; ++dy)
        for (int dx = -4; dx <= 4; ++dx) {
            float g = expf(-(float)(dx * dx + dy * dy) / 4.0f);
            add_px(xt + 14 + dx, 23 + dy, 30 * g, 150 * g, 95 * g);
        }
    for (int dy = -2; dy <= 2; ++dy)
        for (int dx = -2; dx <= 2; ++dx)
            if (dx * dx + dy * dy <= 4) set_px(xt + 14 + dx, 23 + dy, 0x62F2A8);
    text(xt + 24, 20, "TRIG'D", 1, 0x8BF4C0);

    char mode[8] = "MODE ";
    mode[5] = p->mode[0];
    pill(xt - 8 - (tw(mode, 1) + 20), 13, mode, 0xE3D7FF, 0x3F356E, 0x141329);
}

static int kv(int x, int y, const char *key, uint32_t kc, const char *val, uint32_t vc)
{
    text(x, y, key, 1, kc);
    int vx = x + tw(key, 1) + 7;
    text(vx, y, val, 1, vc);
    return vx + tw(val, 1);
}

static void paint_footer(const Preset *p)
{
    for (int y = 313; y < H; ++y)
        for (int x = 0; x < W; ++x) blend_px(x, y, 0x04080E, 0.55f);
    for (int x = 28; x <= W - 28; ++x) blend_px(x, 312, 0x16304A, 0.85f);

    const int y = 333;
    int x = kv(28, y, "TB", 0x6C86A2, "400US/DIV", 0xCFE0F0);
    for (int n = 0; n < 3; ++n) {
        for (int i = -1; i <= 8; ++i) set_px(x + 11, y + i, 0x243C53);
        x += 22;
        x = kv(x, y, n == 0 ? "CH2" : n == 1 ? "X1" : "X2",
               n == 0 ? COL_ORANGE : 0xA992E8, n == 0 ? p->f2 : n == 1 ? p->t1 : p->t2,
               n == 0 ? 0xFFC08A : 0xD9CBFF);
    }

    /* touch hint, right aligned: tap 680,140 to toggle */
    int hx = W - 28 - (tw("TAP", 1) + 5 + tw("680,140", 1) + 5 + tw("TO TOGGLE", 1));
    for (int dy = -5; dy <= 5; ++dy)
        for (int dx = -5; dx <= 5; ++dx) {
            float r = sqrtf((float)(dx * dx + dy * dy));
            if (fabsf(r - 3.8f) < 0.75f) set_px(hx - 20 + dx, 337 + dy, 0x52C9B4);
            if (r < 1.3f) set_px(hx - 20 + dx, 337 + dy, 0x9BF5E6);
        }
    int tx = hx;
    text(tx, y, "TAP", 1, 0x6C86A2); tx += tw("TAP", 1) + 5;
    text(tx, y, "680,140", 1, COL_CYAN); tx += tw("680,140", 1) + 5;
    text(tx, y, "TO TOGGLE", 1, 0x6C86A2);
}

static void render(const Scope *d)
{
    const Preset *p = &PRESET[d->alt];
    paint_background();
    paint_panel();
    paint_grid();
    paint_trigger();
    paint_band(p->cur1, p->cur2);
    paint_waves(p);
    cursor_line(p->cur1);
    cursor_line(p->cur2);
    paint_touch(d->mark_x, d->mark_y, d->pressed);

    chip(PX + 14, PY + 8, "CH1", COL_CYAN);
    chip(PX + 70, PY + 8, "CH2", COL_ORANGE);
    freq_card(p);
    cursor_tag(p->cur1, "X1");
    cursor_tag(p->cur2, "X2");
    delta_card(p, p->cur1, p->cur2);
    trigger_tag();
    touch_tag(d);
    stroke_rr(PX, PY, PW, PH, PR, COL_BORDER, 1.0f);

    paint_header(p);
    paint_footer(p);
}

/* ----------------------------------------------------------- vts callbacks */

static bool start(Vts *s, int w, int h, void *ctx)
{
    (void)s; (void)ctx;
    if (w != W || h != H) {
        fputs("vts_scope: the display must be 960x360\n", stderr);
        return false;
    }
    memset(&scope, 0, sizeof scope);
    scope.mark_x = HINT_X;
    scope.mark_y = HINT_Y;
    return true;
}

static bool tick(Vts *s, void *ctx)
{
    Scope *d = ctx;
    VtsTouch t = vts_touch(s);
    if (d->drawn && t.x == d->seen.x && t.y == d->seen.y && t.pressed == d->seen.pressed)
        return true;                                          /* idle: no redraw */

    if (t.pressed && !d->seen.pressed) {                      /* press edge */
        d->alt = !d->alt;
        d->have_touch = true;
    }
    if (t.pressed) {                                          /* keep reticle on the graticule */
        d->mark_x = t.x < PX + 24 ? PX + 24 : t.x > PX1 - 24 ? PX1 - 24 : t.x;
        d->mark_y = t.y < PY + 24 ? PY + 24 : t.y > PY1 - 24 ? PY1 - 24 : t.y;
    }
    d->pressed = t.pressed;
    d->seen = t;
    d->drawn = true;

    render(d);
    return vts_write(s, 0, 0, W, H, VTS_RGB888, fb, sizeof fb, W * 3);
}

int main(int argc, char **argv)
{
    return vts_run(argc, argv, start, tick, &scope);
}
