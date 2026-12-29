#include "vts.h"

/* No GUI library. Draw a touch marker and change the background on each press. */
typedef struct { int w, h; bool bright; VtsTouch last; } Demo;
static bool start(Vts *s, int w, int h, void *ctx)
{
    (void)s;
    *(Demo *)ctx = (Demo){.w=w, .h=h, .last={-1,-1,false}};
    return true;
}
static bool tick(Vts *s, void *ctx)
{
    Demo *d = ctx;
    VtsTouch t = vts_touch(s);
    if (t.x == d->last.x && t.y == d->last.y && t.pressed == d->last.pressed) return true;
    if (t.pressed && !d->last.pressed) d->bright = !d->bright;
    d->last = t;
    uint8_t row[4096 * 3];
    for (int y=0; y<d->h; ++y) {
        for (int x=0; x<d->w; ++x) {
            int dx=x-t.x, dy=y-t.y;
            bool mark = dx*dx + dy*dy < (t.pressed ? 625 : 144);
            row[3*x] = mark ? 255 : 12;
            row[3*x+1] = mark ? 200 : (d->bright ? 155 : 42);
            row[3*x+2] = mark ? 60 : (uint8_t)(70 + 90*y/d->h);
        }
        if (!vts_write(s,0,y,d->w,1,VTS_RGB888,row,sizeof row,3*d->w)) return false;
    }
    return true;
}
int main(int argc, char **argv)
{
    Demo demo;
    return vts_run(argc, argv, start, tick, &demo);
}
