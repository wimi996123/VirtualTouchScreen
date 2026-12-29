#include "vts.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

struct Vts {
    int w, h;
    VtsTouch touch;
    uint32_t now;
    uint8_t rgb[];
};

Vts *vts_create(int w, int h)
{
    if (w < 1 || h < 1 || w > 4096 || h > 4096) return NULL;
    Vts *s = calloc(1, sizeof(*s) + (size_t)w*h*3);
    if (s) { s->w = w; s->h = h; }
    return s;
}
void vts_destroy(Vts *s) { free(s); }
const uint8_t *vts_rgb(const Vts *s) { return s->rgb; }
VtsTouch vts_touch(const Vts *s) { return s->touch; }
uint32_t vts_now(const Vts *s) { return s->now; }

bool vts_input(Vts *s, int x, int y, bool pressed)
{
    if (!s || x < 0 || y < 0 || x >= s->w || y >= s->h) return false;
    s->touch = (VtsTouch){x, y, pressed};
    return true;
}

bool vts_write(Vts *s, int x, int y, int w, int h, VtsFormat fmt,
               const void *pixels, size_t size, size_t stride)
{
    if (!s || !pixels || x < 0 || y < 0 || w <= 0 || h <= 0 ||
        w > s->w - x || h > s->h - y || (unsigned)fmt > VTS_BGRA8888) return false;
    const int bpp = fmt == VTS_RGB888 ? 3 : fmt == VTS_BGRA8888 ? 4 : 2;
    size_t bytes = (size_t)w*bpp;
    if (stride < bytes || size < bytes || (size_t)(h-1) > (size-bytes)/stride) return false;
    for (int j=0; j<h; ++j) {
        uint8_t *dst = s->rgb + ((y+j)*s->w + x)*3;
        const uint8_t *p = (const uint8_t *)pixels + j*stride;
        if (fmt == VTS_RGB888) { memcpy(dst,p,bytes); continue; }
        for (int i=0; i<w; ++i, p+=bpp, dst+=3) {
            if (fmt == VTS_BGRA8888) {
                dst[0]=p[2]; dst[1]=p[1]; dst[2]=p[0];
            } else {
                unsigned v = fmt == VTS_RGB565_LE ? p[0] | (p[1]<<8) : p[1] | (p[0]<<8);
                unsigned r=v>>11, g=(v>>5)&63, b=v&31;
                dst[0]=(r<<3)|(r>>2); dst[1]=(g<<2)|(g>>4); dst[2]=(b<<3)|(b>>2);
            }
        }
    }
    return true;
}

static bool frame(const Vts *s)
{
    const size_t size = (size_t)s->w*s->h*3;
    return puts("VTS_RGB") >= 0 && fwrite(s->rgb,1,size,stdout) == size;
}

static int dimension(const char *value)
{
    char *end;
    long n = strtol(value,&end,10);
    return *end || n < 1 || n > 4096 ? 0 : (int)n;
}

static bool step(Vts *s, const char *line, VtsTick tick, void *context)
{
    int ms, x, y, down;
    char extra;
    if (sscanf(line,"step %6d %5d %5d %1d %c",&ms,&x,&y,&down,&extra) != 4 ||
        ms < 0 || ms > 60000 || down < 0 || down > 1 || !vts_input(s,x,y,down)) return false;
    if (!tick(s,context)) return false;
    while (ms > 0) {
        int delta = ms > 5 ? 5 : ms;
        s->now += (uint32_t)delta;
        ms -= delta;
        if (!tick(s,context)) return false;
    }
    return true;
}

int vts_run(int argc, char **argv, VtsStart start, VtsTick tick, void *context)
{
    Vts *s = argc == 3 ? vts_create(dimension(argv[1]),dimension(argv[2])) : NULL;
    if (!s) { fputs("Expected WIDTH HEIGHT (1..4096)\n",stderr); return 2; }
#ifdef _WIN32
    /* The CRT must not expand byte 0x0a inside pixel data to CRLF. */
    if (_setmode(_fileno(stdout), _O_BINARY) == -1) { vts_destroy(s); return 1; }
#endif
    bool ok = start && tick && start(s,s->w,s->h,context) && tick(s,context);
    char line[128];
    while (ok && fgets(line,sizeof line,stdin)) {
        line[strcspn(line,"\r\n")] = 0;
        if (!strcmp(line,"quit")) break;
        ok = !strcmp(line,"frame") ? frame(s) : step(s,line,tick,context);
        puts(ok ? "VTS_OK" : "VTS_ERROR");
        fflush(stdout);
    }
    vts_destroy(s);
    return ok && !ferror(stdin) ? 0 : 1;
}
