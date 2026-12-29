#ifndef VTS_H
#define VTS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct Vts Vts;
typedef struct { int x, y; bool pressed; } VtsTouch;
typedef enum { VTS_RGB565_LE, VTS_RGB565_BE, VTS_RGB888, VTS_BGRA8888 } VtsFormat;

/* Single-threaded, origin top left, dimensions 1..4096. */
Vts *vts_create(int width, int height);
void vts_destroy(Vts *screen);
/* Copies immediately. Stride and size in bytes. Rejects out-of-bounds rectangles. */
bool vts_write(Vts *screen, int x, int y, int width, int height,
               VtsFormat format, const void *pixels, size_t size, size_t stride);
const uint8_t *vts_rgb(const Vts *screen); /* borrowed RGB888, tightly packed */
bool vts_input(Vts *screen, int x, int y, bool pressed);
VtsTouch vts_touch(const Vts *screen);
uint32_t vts_now(const Vts *screen);

/* Optional scripted host: executable WIDTH HEIGHT. Callbacks return false on failure.
 * tick runs at t=0, at input changes and then in increments of at most 5 ms.
 * Use stderr for application logs. The screen is owned by vts_run. */
typedef bool (*VtsStart)(Vts *, int width, int height, void *context);
typedef bool (*VtsTick)(Vts *, void *context);
int vts_run(int argc, char **argv, VtsStart start, VtsTick tick, void *context);
#ifdef __cplusplus
}
#endif
#endif
