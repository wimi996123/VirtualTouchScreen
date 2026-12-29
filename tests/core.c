/* Standalone core tests for the portable virtual touch screen.
 *
 * C11, no test framework, no assert(): every check is evaluated even in
 * Release/NDEBUG builds.  Exit code 0 means all checks passed, 1 means at
 * least one failed.  Only the public vts.h API is exercised.
 */
#include "vts.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks;
static int g_failures;

static void check(int condition, const char *expression, int line)
{
    ++g_checks;
    if (!condition) {
        ++g_failures;
        fprintf(stderr, "core: FAIL line %d: %s\n", line, expression);
    }
}

#define CHECK(expr) check((expr) ? 1 : 0, #expr, __LINE__)

/* Independent reference conversion for RGB565. */
static void expand565(unsigned v, uint8_t out[3])
{
    unsigned r = (v >> 11) & 31u;
    unsigned g = (v >> 5) & 63u;
    unsigned b = v & 31u;
    out[0] = (uint8_t)((r << 3) | (r >> 2));
    out[1] = (uint8_t)((g << 2) | (g >> 4));
    out[2] = (uint8_t)((b << 3) | (b >> 2));
}

static const uint8_t *pixel(const Vts *screen, int width, int x, int y)
{
    return vts_rgb(screen) + ((size_t)y * (size_t)width + (size_t)x) * 3u;
}

static int pixel_is(const Vts *screen, int width, int x, int y,
                    uint8_t r, uint8_t g, uint8_t b)
{
    const uint8_t *p = pixel(screen, width, x, y);
    return p[0] == r && p[1] == g && p[2] == b;
}

static int all_pixels_are(const Vts *screen, int width, int height,
                          uint8_t r, uint8_t g, uint8_t b)
{
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            if (!pixel_is(screen, width, x, y, r, g, b)) return 0;
        }
    }
    return 1;
}

/* Fills the whole screen through the public API with one solid colour. */
static int fill_screen(Vts *screen, int width, int height,
                       uint8_t r, uint8_t g, uint8_t b)
{
    size_t stride = (size_t)width * 3u;
    uint8_t *row = malloc(stride);
    if (!row) return 0;
    for (int x = 0; x < width; ++x) {
        row[3 * x] = r;
        row[3 * x + 1] = g;
        row[3 * x + 2] = b;
    }
    int ok = 1;
    for (int y = 0; y < height && ok; ++y) {
        ok = vts_write(screen, 0, y, width, 1, VTS_RGB888, row, stride, stride);
    }
    free(row);
    return ok;
}

static void test_create_dimensions(void)
{
    static const int bad[][2] = {
        {0, 1}, {1, 0}, {0, 0},
        {-1, 1}, {1, -1}, {-4096, -4096},
        {4097, 1}, {1, 4097}, {4096, 4097}, {4097, 4096},
        {INT_MIN, 1}, {1, INT_MIN}, {INT_MAX, 1}, {1, INT_MAX},
        {INT_MAX, INT_MAX},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        Vts *s = vts_create(bad[i][0], bad[i][1]);
        CHECK(s == NULL);
        vts_destroy(s);
    }

    /* Documented bounds are inclusive. */
    static const int good[][2] = {
        {1, 1}, {3, 2}, {4096, 1}, {1, 4096}, {4096, 4096},
    };
    for (size_t i = 0; i < sizeof good / sizeof good[0]; ++i) {
        Vts *s = vts_create(good[i][0], good[i][1]);
        CHECK(s != NULL);
        if (!s) continue;
        CHECK(vts_rgb(s) != NULL);
        CHECK(vts_now(s) == 0);
        VtsTouch t = vts_touch(s);
        CHECK(t.x == 0 && t.y == 0 && !t.pressed);
        const size_t size = (size_t)good[i][0] * (size_t)good[i][1] * 3u;
        const uint8_t *rgb = vts_rgb(s);
        CHECK(rgb[0] == 0 && rgb[size - 1] == 0);
        vts_destroy(s);
    }

    /* A new screen is zero-filled across the whole tightly packed buffer. */
    Vts *s = vts_create(5, 4);
    CHECK(s != NULL);
    if (s) {
        static const uint8_t zeros[5 * 4 * 3] = {0};
        CHECK(memcmp(vts_rgb(s), zeros, sizeof zeros) == 0);
        vts_destroy(s);
    }

    /* Destroying NULL must be harmless (free(NULL)). */
    vts_destroy(NULL);
    CHECK(1);
}

static void test_touch(void)
{
    Vts *s = vts_create(4, 3);
    CHECK(s != NULL);
    if (!s) return;

    CHECK(!vts_input(NULL, 0, 0, true));
    CHECK(!vts_input(NULL, INT_MAX, INT_MAX, false));

    /* The four corners and every press/release transition are accepted. */
    static const int corners[][2] = {{0, 0}, {3, 0}, {0, 2}, {3, 2}, {1, 1}};
    for (size_t i = 0; i < sizeof corners / sizeof corners[0]; ++i) {
        int x = corners[i][0], y = corners[i][1];
        CHECK(vts_input(s, x, y, true));
        VtsTouch t = vts_touch(s);
        CHECK(t.x == x && t.y == y && t.pressed);
        CHECK(vts_input(s, x, y, false));
        t = vts_touch(s);
        CHECK(t.x == x && t.y == y && !t.pressed);
    }
    CHECK(vts_now(s) == 0);

    /* Leave a known touch state and make sure rejected input does not change it. */
    CHECK(vts_input(s, 2, 1, false));
    static const int bad[][2] = {
        {-1, 0}, {0, -1}, {4, 0}, {0, 3}, {4, 3}, {5, 1}, {1, 4},
        {-1, -1}, {INT_MIN, 0}, {0, INT_MIN}, {INT_MAX, 0}, {0, INT_MAX},
        {INT_MAX, INT_MAX}, {INT_MIN, INT_MIN},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        CHECK(!vts_input(s, bad[i][0], bad[i][1], true));
        VtsTouch t = vts_touch(s);
        CHECK(t.x == 2 && t.y == 1 && !t.pressed);
    }
    vts_destroy(s);

    /* Smallest and largest valid coordinates. */
    Vts *one = vts_create(1, 1);
    CHECK(one != NULL);
    if (one) {
        CHECK(vts_input(one, 0, 0, true));
        CHECK(!vts_input(one, 1, 0, true));
        CHECK(!vts_input(one, 0, 1, true));
        CHECK(!vts_input(one, -1, 0, true));
        CHECK(!vts_input(one, 0, -1, true));
        CHECK(!vts_input(one, INT_MAX, 0, true));
        CHECK(!vts_input(one, 0, INT_MAX, true));
        VtsTouch t = vts_touch(one);
        CHECK(t.x == 0 && t.y == 0 && t.pressed);
        vts_destroy(one);
    }

    Vts *big = vts_create(4096, 1);
    CHECK(big != NULL);
    if (big) {
        CHECK(vts_input(big, 4095, 0, true));
        CHECK(!vts_input(big, 4096, 0, true));
        VtsTouch t = vts_touch(big);
        CHECK(t.x == 4095 && t.y == 0 && t.pressed);
        vts_destroy(big);
    }
}

static void test_write_rejections(void)
{
    enum { W = 8, H = 6 };
    Vts *s = vts_create(W, H);
    CHECK(s != NULL);
    if (!s) return;

    uint8_t buf[256];
    memset(buf, 0x5A, sizeof buf);
    CHECK(fill_screen(s, W, H, 1, 2, 3));
    uint8_t before[W * H * 3];
    memcpy(before, vts_rgb(s), sizeof before);

/* A rejected call must report false and leave the screen byte-for-byte intact. */
#define REJECT(call)                                          \
    do {                                                      \
        CHECK(!(call));                                       \
        CHECK(memcmp(before, vts_rgb(s), sizeof before) == 0); \
    } while (0)

    /* NULL screen or pixel pointer. */
    REJECT(vts_write(NULL, 0, 0, 1, 1, VTS_RGB888, buf, 3, 3));
    REJECT(vts_write(NULL, 0, 0, 2, 2, VTS_RGB565_LE, buf, 8, 4));
    REJECT(vts_write(s, 0, 0, 1, 1, VTS_RGB888, NULL, 3, 3));
    REJECT(vts_write(s, 0, 0, 2, 2, VTS_BGRA8888, NULL, 16, 8));

    /* Non-positive or absurd rectangle sizes. */
    REJECT(vts_write(s, 0, 0, 0, 1, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, 0, 0, -1, 1, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, 0, 0, 1, 0, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, 0, 0, 1, -1, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, 0, 0, INT_MIN, 1, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, 0, 0, 1, INT_MIN, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, 0, 0, INT_MAX, 1, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, 0, 0, 1, INT_MAX, VTS_RGB888, buf, sizeof buf, 3));

    /* Negative origins. */
    REJECT(vts_write(s, -1, 0, 1, 1, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, 0, -1, 1, 1, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, INT_MIN, 0, 1, 1, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, 0, INT_MIN, 1, 1, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, INT_MIN, INT_MIN, W, H, VTS_RGB888, buf, sizeof buf, 3 * W));

    /* Rectangles that cross the right or bottom edge. */
    REJECT(vts_write(s, W, 0, 1, 1, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, 0, H, 1, 1, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, W - 1, 0, 2, 1, VTS_RGB888, buf, sizeof buf, 6));
    REJECT(vts_write(s, 0, H - 1, 1, 2, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, 4, 4, 5, 2, VTS_RGB888, buf, sizeof buf, 15));
    REJECT(vts_write(s, 4, 4, 4, 3, VTS_RGB888, buf, sizeof buf, 12));
    REJECT(vts_write(s, 1, 1, W, 1, VTS_RGB888, buf, sizeof buf, 3 * W));
    REJECT(vts_write(s, 1, 1, 1, H, VTS_RGB888, buf, sizeof buf, 3));
    /* Origin arithmetic must not wrap: INT_MAX coordinates are rejected. */
    REJECT(vts_write(s, INT_MAX, 0, 1, 1, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, 0, INT_MAX, 1, 1, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, INT_MAX, INT_MAX, 1, 1, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, 1, 0, INT_MAX, 1, VTS_RGB888, buf, sizeof buf, 3));
    REJECT(vts_write(s, 0, 1, 1, INT_MAX, VTS_RGB888, buf, sizeof buf, 3));

    /* Unknown format values. */
    REJECT(vts_write(s, 0, 0, 1, 1, (VtsFormat)-1, buf, sizeof buf, 3));
    REJECT(vts_write(s, 0, 0, 1, 1, (VtsFormat)4, buf, sizeof buf, 3));
    REJECT(vts_write(s, 0, 0, 1, 1, (VtsFormat)INT_MAX, buf, sizeof buf, 3));
    REJECT(vts_write(s, 0, 0, 1, 1, (VtsFormat)INT_MIN, buf, sizeof buf, 3));

    /* RGB888 2x2: row bytes = 6, stride 8 needs 6 + 8 = 14 bytes. */
    REJECT(vts_write(s, 0, 0, 2, 2, VTS_RGB888, buf, 6, 8));
    REJECT(vts_write(s, 0, 0, 2, 2, VTS_RGB888, buf, 13, 8));
    REJECT(vts_write(s, 0, 0, 2, 2, VTS_RGB888, buf, sizeof buf, 5));   /* stride < row */
    REJECT(vts_write(s, 0, 0, 2, 2, VTS_RGB888, buf, sizeof buf, 0));   /* zero stride */
    REJECT(vts_write(s, 0, 0, 2, 2, VTS_RGB888, buf, 5, 6));            /* size < row */
    REJECT(vts_write(s, 0, 0, 2, 2, VTS_RGB888, buf, 6, 6));            /* room for one row */
    REJECT(vts_write(s, 0, 0, 2, 2, VTS_RGB888, buf, 11, 6));
    REJECT(vts_write(s, 0, 0, 2, 2, VTS_RGB888, buf, 0, 6));

    /* The same row/stride rules apply to the other three formats. */
    /* RGB565: row bytes = 4, stride 8, 3 rows need 4 + 16 = 20 bytes. */
    REJECT(vts_write(s, 0, 0, 2, 3, VTS_RGB565_LE, buf, 19, 8));
    REJECT(vts_write(s, 0, 0, 2, 3, VTS_RGB565_BE, buf, 19, 8));
    REJECT(vts_write(s, 0, 0, 2, 3, VTS_RGB565_LE, buf, sizeof buf, 3));
    REJECT(vts_write(s, 0, 0, 2, 3, VTS_RGB565_BE, buf, sizeof buf, 3));
    /* BGRA8888: row bytes = 8, stride 12, 2 rows need 8 + 12 = 20 bytes. */
    REJECT(vts_write(s, 0, 0, 2, 2, VTS_BGRA8888, buf, 19, 12));
    REJECT(vts_write(s, 0, 0, 2, 2, VTS_BGRA8888, buf, sizeof buf, 7));
    REJECT(vts_write(s, 0, 0, 2, 2, VTS_BGRA8888, buf, 7, 8));

    /* Size/stride arithmetic near SIZE_MAX must be rejected, not wrap. */
    REJECT(vts_write(s, 0, 0, 2, 2, VTS_RGB888, buf, SIZE_MAX, SIZE_MAX));
    REJECT(vts_write(s, 0, 0, 2, 2, VTS_RGB888, buf, 6, SIZE_MAX));
    REJECT(vts_write(s, 0, 0, 2, 3, VTS_RGB888, buf, SIZE_MAX, SIZE_MAX / 2 + 1));
    REJECT(vts_write(s, 0, 0, 2, 5, VTS_RGB888, buf, SIZE_MAX, SIZE_MAX / 4 + 1));
    REJECT(vts_write(s, 0, 0, 2, 2, VTS_RGB565_LE, buf, SIZE_MAX, SIZE_MAX));
    REJECT(vts_write(s, 0, 0, 2, 4, VTS_RGB565_BE, buf, SIZE_MAX, SIZE_MAX / 2));
    REJECT(vts_write(s, 0, 0, 2, 2, VTS_BGRA8888, buf, SIZE_MAX, SIZE_MAX));
    REJECT(vts_write(s, 0, 0, 2, 3, VTS_BGRA8888, buf, SIZE_MAX / 3, SIZE_MAX / 2));

#undef REJECT

    /* Rejected writes must not have disturbed the original fill. */
    CHECK(all_pixels_are(s, W, H, 1, 2, 3));
    vts_destroy(s);
}

static void test_rgb888(void)
{
    /* Cross-row stride: 2x2 rectangle, 6 meaningful bytes per row, stride 8. */
    Vts *s = vts_create(6, 5);
    CHECK(s != NULL);
    if (!s) return;

    uint8_t data[2 * 8];
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 6; ++i) data[j * 8 + i] = (uint8_t)(10 * j + i + 1);
        data[j * 8 + 6] = 0xEE; /* padding must be ignored */
        data[j * 8 + 7] = 0xDD;
    }
    CHECK(vts_write(s, 2, 1, 2, 2, VTS_RGB888, data, sizeof data, 8));

    for (int y = 0; y < 5; ++y) {
        for (int x = 0; x < 6; ++x) {
            int inside = (x == 2 || x == 3) && (y == 1 || y == 2);
            if (inside) {
                const uint8_t *p = data + (size_t)(y - 1) * 8u + (size_t)(x - 2) * 3u;
                CHECK(pixel_is(s, 6, x, y, p[0], p[1], p[2]));
            } else {
                CHECK(pixel_is(s, 6, x, y, 0, 0, 0));
            }
        }
    }
    /* Spot-check the exact expected values rather than only the source buffer. */
    CHECK(pixel_is(s, 6, 2, 1, 1, 2, 3));
    CHECK(pixel_is(s, 6, 3, 1, 4, 5, 6));
    CHECK(pixel_is(s, 6, 2, 2, 11, 12, 13));
    CHECK(pixel_is(s, 6, 3, 2, 14, 15, 16));
    CHECK(pixel_is(s, 6, 4, 1, 0, 0, 0));
    CHECK(pixel_is(s, 6, 2, 0, 0, 0, 0));
    CHECK(pixel_is(s, 6, 2, 3, 0, 0, 0));
    vts_destroy(s);

    /* Full-screen RGB888 copy with larger-than-needed size and exact stride. */
    s = vts_create(4, 3);
    CHECK(s != NULL);
    if (!s) return;
    uint8_t full[4 * 3 * 3];
    for (size_t i = 0; i < sizeof full; ++i) full[i] = (uint8_t)(i * 7u + 3u);
    CHECK(vts_write(s, 0, 0, 4, 3, VTS_RGB888, full, sizeof full, 12));
    CHECK(memcmp(vts_rgb(s), full, sizeof full) == 0);
    vts_destroy(s);

    /* Minimum accepted size for a strided RGB888 write (bytes + (h-1)*stride). */
    s = vts_create(4, 3);
    CHECK(s != NULL);
    if (!s) return;
    uint8_t exact[9 + 12]; /* 3-byte rows, stride 12, 2 rows */
    memset(exact, 0xAB, sizeof exact);
    for (int i = 0; i < 9; ++i) exact[i] = (uint8_t)(i + 1);
    for (int i = 0; i < 9; ++i) exact[12 + i] = (uint8_t)(0x40 + i);
    memset(exact + 9, 0xEE, 3);
    CHECK(!vts_write(s, 0, 0, 3, 2, VTS_RGB888, exact, sizeof exact - 1, 12));
    CHECK(all_pixels_are(s, 4, 3, 0, 0, 0));
    CHECK(vts_write(s, 0, 0, 3, 2, VTS_RGB888, exact, sizeof exact, 12));
    CHECK(pixel_is(s, 4, 0, 0, 1, 2, 3));
    CHECK(pixel_is(s, 4, 2, 0, 7, 8, 9));
    CHECK(pixel_is(s, 4, 0, 1, 0x40, 0x41, 0x42));
    CHECK(pixel_is(s, 4, 1, 1, 0x43, 0x44, 0x45));
    CHECK(pixel_is(s, 4, 2, 1, 0x46, 0x47, 0x48));
    CHECK(all_pixels_are(s, 4, 3, 0, 0, 0) == 0);
    CHECK(pixel_is(s, 4, 0, 2, 0, 0, 0));
    CHECK(pixel_is(s, 4, 3, 0, 0, 0, 0));
    CHECK(pixel_is(s, 4, 3, 1, 0, 0, 0));
    vts_destroy(s);
}

static void test_rgb565(void)
{
    /* Anchor the reference conversion itself on the unambiguous primaries. */
    uint8_t anchor[3];
    expand565(0x0000u, anchor);
    CHECK(anchor[0] == 0 && anchor[1] == 0 && anchor[2] == 0);
    expand565(0xF800u, anchor);
    CHECK(anchor[0] == 255 && anchor[1] == 0 && anchor[2] == 0);
    expand565(0x07E0u, anchor);
    CHECK(anchor[0] == 0 && anchor[1] == 255 && anchor[2] == 0);
    expand565(0x001Fu, anchor);
    CHECK(anchor[0] == 0 && anchor[1] == 0 && anchor[2] == 255);
    expand565(0xFFFFu, anchor);
    CHECK(anchor[0] == 255 && anchor[1] == 255 && anchor[2] == 255);

    /* Values covering zero, all-ones, primaries and mixed bit patterns. */
    static const uint16_t samples[] = {
        0x0000, 0xFFFF, 0xF800, 0x07E0, 0x001F, 0x1234,
        0x8421, 0xAD55, 0x52AA, 0x7BEF, 0x8410, 0x0001,
    };

    Vts *s = vts_create(1, 1);
    CHECK(s != NULL);
    if (!s) return;

    for (size_t i = 0; i < sizeof samples / sizeof samples[0]; ++i) {
        uint16_t word = samples[i];
        uint8_t expected[3];
        expand565(word, expected);

        uint8_t le[2] = {(uint8_t)(word & 0xFFu), (uint8_t)(word >> 8)};
        uint8_t be[2] = {(uint8_t)(word >> 8), (uint8_t)(word & 0xFFu)};

        /* A pre-filled screen proves the pixel is overwritten, not OR-ed in. */
        CHECK(fill_screen(s, 1, 1, 9, 9, 9));
        CHECK(vts_write(s, 0, 0, 1, 1, VTS_RGB565_LE, le, sizeof le, 2));
        CHECK(pixel_is(s, 1, 0, 0, expected[0], expected[1], expected[2]));

        CHECK(fill_screen(s, 1, 1, 9, 9, 9));
        CHECK(vts_write(s, 0, 0, 1, 1, VTS_RGB565_BE, be, sizeof be, 2));
        CHECK(pixel_is(s, 1, 0, 0, expected[0], expected[1], expected[2]));
    }
    vts_destroy(s);

    /* Little- and big-endian bytes of the same word must decode differently. */
    s = vts_create(2, 1);
    CHECK(s != NULL);
    if (!s) return;
    uint8_t raw[4] = {0x34, 0x12, 0x12, 0x34};
    CHECK(vts_write(s, 0, 0, 2, 1, VTS_RGB565_LE, raw, sizeof raw, 4));
    expand565(0x1234u, anchor);
    CHECK(pixel_is(s, 2, 0, 0, anchor[0], anchor[1], anchor[2]));
    expand565(0x3412u, anchor);
    CHECK(pixel_is(s, 2, 1, 0, anchor[0], anchor[1], anchor[2]));
    CHECK(!pixel_is(s, 2, 1, 0, 0, 0, 0));
    vts_destroy(s);

    /* Cross-row stride with 2x2 RGB565: row bytes = 4, stride 8. */
    s = vts_create(4, 4);
    CHECK(s != NULL);
    if (!s) return;
    static const uint16_t words[4] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
    uint8_t le[2 * 8];
    uint8_t be[2 * 8];
    memset(le, 0xEE, sizeof le);
    memset(be, 0xDD, sizeof be);
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            uint16_t v = words[2 * j + i];
            le[j * 8 + 2 * i] = (uint8_t)(v & 0xFFu);
            le[j * 8 + 2 * i + 1] = (uint8_t)(v >> 8);
            be[j * 8 + 2 * i] = (uint8_t)(v >> 8);
            be[j * 8 + 2 * i + 1] = (uint8_t)(v & 0xFFu);
        }
    }
    CHECK(vts_write(s, 1, 1, 2, 2, VTS_RGB565_LE, le, 4 + 8, 8));
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            uint8_t exp[3];
            expand565(words[2 * j + i], exp);
            CHECK(pixel_is(s, 4, 1 + i, 1 + j, exp[0], exp[1], exp[2]));
        }
    }
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            if (x == 1 || x == 2) {
                if (y == 1 || y == 2) continue;
            }
            CHECK(pixel_is(s, 4, x, y, 0, 0, 0));
        }
    }
    vts_destroy(s);

    /* The same rectangle in big-endian byte order yields identical pixels. */
    s = vts_create(4, 4);
    CHECK(s != NULL);
    if (!s) return;
    CHECK(vts_write(s, 1, 1, 2, 2, VTS_RGB565_BE, be, sizeof be, 8));
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            uint8_t exp[3];
            expand565(words[2 * j + i], exp);
            CHECK(pixel_is(s, 4, 1 + i, 1 + j, exp[0], exp[1], exp[2]));
        }
    }
    CHECK(pixel_is(s, 4, 0, 0, 0, 0, 0));
    CHECK(pixel_is(s, 4, 3, 3, 0, 0, 0));
    vts_destroy(s);
}

static void test_bgra8888(void)
{
    Vts *s = vts_create(5, 4);
    CHECK(s != NULL);
    if (!s) return;

    /* 2x2 BGRA (row bytes 8) at (1,1) with stride 12 and sentinel padding. */
    uint8_t data[2 * 12];
    memset(data, 0xEE, sizeof data);
    static const uint8_t pixels[4][4] = {
        {10, 20, 30, 40},     /* B,G,R,A -> RGB 30,20,10 */
        {1, 2, 3, 4},         /* -> 3,2,1 */
        {250, 251, 252, 253}, /* -> 252,251,250 */
        {0, 128, 255, 64},    /* -> 255,128,0 */
    };
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            memcpy(data + j * 12 + i * 4, pixels[2 * j + i], 4);
        }
    }
    CHECK(vts_write(s, 1, 1, 2, 2, VTS_BGRA8888, data, 8 + 12, 12));

    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 5; ++x) {
            int inside = (x == 1 || x == 2) && (y == 1 || y == 2);
            if (inside) {
                const uint8_t *p = pixels[2 * (y - 1) + (x - 1)];
                CHECK(pixel_is(s, 5, x, y, p[2], p[1], p[0]));
            } else {
                CHECK(pixel_is(s, 5, x, y, 0, 0, 0));
            }
        }
    }
    CHECK(pixel_is(s, 5, 1, 1, 30, 20, 10));
    CHECK(pixel_is(s, 5, 2, 1, 3, 2, 1));
    CHECK(pixel_is(s, 5, 1, 2, 252, 251, 250));
    CHECK(pixel_is(s, 5, 2, 2, 255, 128, 0));
    vts_destroy(s);

    /* Alpha must be dropped, not blended or swapped into the RGB channels. */
    s = vts_create(2, 1);
    CHECK(s != NULL);
    if (!s) return;
    static const uint8_t alphas[2][4] = {
        {7, 8, 9, 0}, {7, 8, 9, 255},
    };
    for (int i = 0; i < 2; ++i) {
        CHECK(vts_write(s, i, 0, 1, 1, VTS_BGRA8888, alphas[i], 4, 4));
        CHECK(pixel_is(s, 2, i, 0, 9, 8, 7));
    }
    vts_destroy(s);
}

static bool dummy_start(Vts *screen, int width, int height, void *context)
{
    (void)screen;
    (void)width;
    (void)height;
    (void)context;
    return true;
}

static bool dummy_tick(Vts *screen, void *context)
{
    (void)screen;
    (void)context;
    return true;
}

static void test_run_arguments(void)
{
    /* vts_run rejects bad WIDTH/HEIGHT before touching stdin or callbacks. */
    char *bad_extras[] = {"vts_test", "3", "2", "extra"};
    CHECK(vts_run(1, (char *[]){"vts_test"}, dummy_start, dummy_tick, NULL) == 2);
    CHECK(vts_run(0, NULL, dummy_start, dummy_tick, NULL) == 2);
    CHECK(vts_run(4, bad_extras, dummy_start, dummy_tick, NULL) == 2);

    static const char *bad_dims[][2] = {
        {"0", "2"}, {"3", "0"}, {"-1", "2"}, {"3", "-1"},
        {"4097", "2"}, {"3", "4097"}, {"3x", "2"}, {"3", "2x"},
        {"", "2"}, {"3", ""}, {" 3", "2x"}, {"3 ", "2"},
        {"999999999999999999999999", "2"},
    };
    for (size_t i = 0; i < sizeof bad_dims / sizeof bad_dims[0]; ++i) {
        char *argv[] = {"vts_test", (char *)bad_dims[i][0], (char *)bad_dims[i][1]};
        CHECK(vts_run(3, argv, dummy_start, dummy_tick, NULL) == 2);
    }

    /* Valid dimensions but a missing callback fail without reading stdin. */
    char *good_args[] = {"vts_test", "3", "2"};
    CHECK(vts_run(3, good_args, NULL, dummy_tick, NULL) == 1);
    CHECK(vts_run(3, good_args, dummy_start, NULL, NULL) == 1);
    CHECK(vts_run(3, good_args, NULL, NULL, NULL) == 1);
}

int main(void)
{
    test_create_dimensions();
    test_touch();
    test_write_rejections();
    test_rgb888();
    test_rgb565();
    test_bgra8888();
    test_run_arguments();

    if (g_failures) {
        fprintf(stderr, "core: %d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    printf("core: %d checks passed\n", g_checks);
    return 0;
}
