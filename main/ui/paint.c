#include "paint.h"
#include "fonts.h"

static uint16_t *strip;
static int strip_y, strip_h;
static int clip_x0, clip_x1=LCD_W;
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
static int stride = LCD_W;

void paint_begin_width(uint16_t *pixels, int y, int rows, int width) {
    strip=pixels; strip_y=y; strip_h=rows; stride=width;
    clip_x0=0; clip_x1=width;
}
#else
#define stride LCD_W
#endif

void paint_begin(uint16_t *pixels, int y, int rows) {
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
    paint_begin_width(pixels,y,rows,LCD_W);
#else
    strip=pixels; strip_y=y; strip_h=rows;
    clip_x0=0; clip_x1=LCD_W;
#endif
}

void paint_clip(int x0, int x1) {
    clip_x0=x0<0?0:x0;
    clip_x1=x1>stride?stride:x1;
}

void paint_ascii(int x, int y, const char *s, uint16_t colour) {
    if(!strip || y>=strip_y+strip_h || y+7<=strip_y) return;
    for(;*s;s++,x+=6) {
        unsigned c=(unsigned char)*s;
        if(c<32||c>126) c='?';
        for(int gy=0;gy<7;gy++) {
            int py=y+gy-strip_y;
            if(py<0||py>=strip_h) continue;
            for(int gx=0;gx<5;gx++)
                if(font_rows[(c-32)*7+gy]&(1<<(4-gx))) {
                    int px=x+gx;
                    if(px>=clip_x0&&px<clip_x1) strip[py*stride+px]=colour;
                }
        }
    }
}

void paint_fill(int x, int y, int w, int h, uint16_t colour) {
    if(!strip) return;
    for(int r=0;r<h;r++) {
        int py=y+r-strip_y;
        if(py<0||py>=strip_h) continue;
        for(int c=0;c<w;c++) {
            int px=x+c;
            if(px>=clip_x0&&px<clip_x1) strip[py*stride+px]=colour;
        }
    }
}
