#include "tutorial.h"
#include "lessons.h"
#include "codeedit.h"
#include "srcstore.h"
#include "jsconsole.h"
#include "jpfont.h"
#include "board.h"
#include "paint.h"
#include "sound.h"
#include "fonts.h"
#include "nvs.h"
#include "esp_log.h"
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
#include "msp2807.h"
#define TUTORIAL_EXTERNAL 1
#endif
#include <string.h>
#include <stdio.h>

#define LINE_H 12
#define BODY_TOP 16

static unsigned chapter;
static bool     reference;      // Tab opened the summary page
static bool     cleared;        // the current chapter has been reached
static bool     saw_error;      // chapter 2: an exception has been seen
static tutorial_state_t state;
static bool     dirty=true;
static char     verdict[40];
#ifdef TUTORIAL_EXTERNAL
static bool external_available;
static unsigned external_chapter;
#endif

static uint16_t *strip;
static int strip_y, strip_h;

tutorial_state_t tutorial_state(void) { return state; }

// While the Playground is up it owns the display, so its repaints have to be
// reported as this screen's. Without the second half a keystroke reached the
// buffer and the screen never redrew, which looks exactly like a keyboard
// that has stopped working.
bool tutorial_dirty(void) {
    return dirty || (state==TUTORIAL_WRITING && code_dirty());
}

// Where to resume: the chapter after the last one reached, so a power cycle
// does not send anyone back to the beginning. The last chapter is one people
// come back to and play with, so progress stops there rather than wrapping.
static unsigned recall_progress(void) {
    nvs_handle_t h;
    uint8_t v=0;
    if(nvs_open("tutorial",NVS_READONLY,&h)==ESP_OK) {
        nvs_get_u8(h,"next",&v);
        nvs_close(h);
    }
    return v<lesson_count()?v:0;
}
static void remember_progress(void) {
    unsigned next=chapter+1;
    if(next>=lesson_count()) next=lesson_count()-1;
    if(next<=recall_progress()) return;
    nvs_handle_t h;
    if(nvs_open("tutorial",NVS_READWRITE,&h)!=ESP_OK) return;
    nvs_set_u8(h,"next",(uint8_t)next);
    nvs_commit(h);
    nvs_close(h);
}

static void enter_chapter(unsigned index) {
    chapter=index;
    cleared=false; saw_error=false; reference=false;
    verdict[0]=0;
    state=TUTORIAL_READING;
    dirty=true;
}

void tutorial_open(void) {
    enter_chapter(recall_progress());
#ifdef TUTORIAL_EXTERNAL
    external_available=msp2807_surface_ready() && jpfont_ready(JPFONT_TEXT);
    external_chapter=lesson_count();
#endif
    ESP_LOGI("tutorial","OPEN chapter=%u of %u",chapter+1,lesson_count());
}

// The learner's own lines, and nothing else. The chapter's prelude used to be
// concatenated onto the front of them here, into an SRC_MAX+512 byte static
// that was resident from boot for the sake of four chapters out of nine -- and
// resident through every run, which is the stretch where the radio cannot find
// its 48 KB. The two now go to the guest as two evaluations in one realm, so
// there is nothing to join and nothing to hold.
const char *tutorial_source(size_t *len) { return code_source(len); }

// Run before it, in the same realm. Eight of the nine chapters have none.
const char *tutorial_prelude(size_t *len) {
    const char *p=lesson_at(chapter)->prelude;
    *len = p ? strlen(p) : 0;
    return p;
}

// Leaving the screen, and the two ends of a run. The editor is this screen's
// while a lesson is being written, so its buffer travels with these.
void tutorial_close(void) { code_close(); }
void tutorial_run_release(void) { code_run_release(); }
void tutorial_run_restore(void) { code_run_restore(); }

// ---- did they get there? --------------------------------------------------

static bool console_has(const char *want, bool prefix) {
    unsigned n=jsconsole_count();
    for(unsigned i=0;i<n;i++) {
        const char *line=jsconsole_line(i);
        if(prefix ? !strncmp(line,want,strlen(want)) : !strcmp(line,want))
            return true;
    }
    return false;
}
// codeedit keeps its buffer NUL terminated, so strstr is safe on it.
static bool source_has(const char *want) {
    size_t n=0;
    const char *src=code_source(&n);
    return want && strstr(src,want)!=NULL;
}
static bool source_has_japanese(void) {
    size_t n=0;
    const char *src=code_source(&n);
    for(size_t i=0;i<n;i++) if((unsigned char)src[i]>=0x80) return true;
    return false;
}

void tutorial_ran(esp_err_t started, const char *error) {
    const lesson_t *l=lesson_at(chapter);
    bool threw = error && error[0];
    bool clean = !threw;
    bool ok=false;

    switch(l->check) {
        case CHECK_PRINTS:
            ok = clean && started==ESP_ERR_NOT_FOUND && console_has(l->want,false);
            break;
        case CHECK_ERROR_THEN_PRINTS:
            // The chapter is about reading a mistake, so making one is part of
            // it: a run that was right the first time has not been through it.
            if(threw && strstr(error,l->want)) { saw_error=true; break; }
            ok = saw_error && clean && console_has(l->want2,false);
            break;
        case CHECK_PRINTS_BOTH:
            ok = clean && console_has(l->want,false) && console_has(l->want2,false);
            break;
        case CHECK_CHANGED:
            ok = clean && started==ESP_OK && !source_has(l->want);
            break;
        case CHECK_PRINTS_PREFIX:
            ok = clean && started==ESP_OK && console_has(l->want,true);
            break;
        case CHECK_JAPANESE:
            ok = clean && started==ESP_OK && source_has(l->want) && source_has_japanese();
            break;
    }

    if(ok && !cleared) {
        cleared=true;
        sound_play(1);
        remember_progress();
        ESP_LOGI("tutorial","CHAPTER %u CLEARED",chapter+1);
    }
    bool last = chapter+1>=lesson_count();
    snprintf(verdict,sizeof(verdict),"%s",
             cleared ? (last?"全部できた!":"できた! Enter で次へ") :
             threw   ? "赤い字を読んで直そう" :
                       "まだ。もう一度 Ctrl+R");

    // An attempt that missed stays in the editor. The message it has to act on
    // — the exception, or what print produced — is drawn there and nowhere
    // else, so bouncing back to the chapter would hide the very thing chapter
    // two is about. Only success is worth changing screens for.
    code_returned(cleared?NULL:verdict);
    state = cleared ? TUTORIAL_READING : TUTORIAL_WRITING;
    dirty=true;
}

// ---- keys -----------------------------------------------------------------

static void open_editor(void) {
    const lesson_t *l=lesson_at(chapter);
    code_open_lesson(chapter, l->preload?l->code:"", l->preload?strlen(l->code):0);
    state=TUTORIAL_WRITING;
    dirty=true;
}

bool tutorial_key(const keystroke_t *k) {
    if(state==TUTORIAL_WRITING) {
        if(code_key(k)) return true;
        state=TUTORIAL_READING;      // Esc in the editor comes back here
        dirty=true;
        return true;
    }

    dirty=true;
    if(!k->len) return true;

    // Nothing is typed on this screen, so it steers by the navigation key the
    // way the home screen does: the bare , and . work, not only their Fn
    // arrows. keymap fills `nav` for both.
    switch(k->nav) {
        case KEY_BACK:  return false;
        case KEY_LEFT:  if(chapter) enter_chapter(chapter-1); return true;
        case KEY_RIGHT: if(chapter+1<lesson_count()) enter_chapter(chapter+1); return true;
        case KEY_ENTER:
            if(cleared && chapter+1<lesson_count()) enter_chapter(chapter+1);
            else open_editor();
            return true;
        default: break;
    }
    if(k->text[0]=='\t') { reference=!reference; return true; }
    // Del throws away this chapter's working copy. A chapter only seeds its
    // example into an empty slot, so without this a learner who edited one
    // into a mess had no way back to it.
    if(k->text[0]=='\0' && k->len==4 && !memcmp(k->text+1,"del",3)) {
        srcstore_clear(SRC_SLOT_LESSON+chapter);
        cleared=false; saw_error=false;
        snprintf(verdict,sizeof(verdict),"%s","この章を最初から");
        ESP_LOGI("tutorial","CHAPTER %u RESET",chapter+1);
        return true;
    }
    return true;
}

// ---- drawing --------------------------------------------------------------

static void jp(int x,int y,const char *s,uint16_t colour) {
    if(!s||!*s) return;
    jpfont_draw(JPFONT_TEXT,strip,strip_y,strip_h,x,y,s,strlen(s),colour);
}

#ifdef TUTORIAL_EXTERNAL
static void reference_text(uint16_t *pixels,int y,int rows,int x,int top,
                           const char *text,size_t len,uint16_t colour) {
    if(!len || top>=y+rows || top+LINE_H<=y) return;
    jpfont_draw_clip_width(JPFONT_TEXT,pixels,y,rows,x,top,text,len,colour,
                           0,MSP2807_WIDTH-8,MSP2807_WIDTH);
}

static void draw_reference_strip(uint16_t *pixels,int y,int rows) {
    const lesson_t *lesson=lesson_at(chapter);
    const uint16_t ground=board_rgb(7,13,23), ink=board_rgb(223,233,245);
    const uint16_t accent=board_rgb(132,203,250), dim=board_rgb(157,178,203);
    const uint16_t example=board_rgb(175,226,196), rule=board_rgb(36,57,80);
    for(int i=0;i<MSP2807_WIDTH*rows;i++) pixels[i]=ground;
    paint_begin_width(pixels,y,rows,MSP2807_WIDTH);
    char progress[12];
    snprintf(progress,sizeof(progress),"%u/%u",chapter+1,lesson_count());
    paint_ascii(MSP2807_WIDTH-31,9,progress,dim);
    paint_fill(8,24,MSP2807_WIDTH-16,1,rule);
    paint_fill(8,118,MSP2807_WIDTH-16,1,rule);

    reference_text(pixels,y,rows,10,6,lesson->title,strlen(lesson->title),accent);
    for(unsigned i=0;i<LESSON_BODY_ROWS;i++)
        reference_text(pixels,y,rows,10,31+14*i,lesson->body[i],strlen(lesson->body[i]),ink);
    reference_text(pixels,y,rows,10,102,lesson->hint,strlen(lesson->hint),dim);
    reference_text(pixels,y,rows,10,123,"見本",sizeof("見本")-1,accent);

    const char *source=lesson->code;
    for(int top=139;*source && top+LINE_H<=MSP2807_HEIGHT;top+=LINE_H) {
        size_t len=strcspn(source,"\n");
        reference_text(pixels,y,rows,10,top,source,len,example);
        source+=len;
        if(*source=='\n') source++;
    }
}

void tutorial_present_reference(void) {
    if(!external_available || external_chapter==chapter) return;
    external_available=msp2807_present_bands(MSP2807_ALL_BANDS,draw_reference_strip);
    if(external_available) external_chapter=chapter;
}

static void draw_lesson_status(uint16_t ink,uint16_t dim,uint16_t accent,uint16_t good) {
    if(!cleared) {
        jp(6,24,"課題と見本は外部LCD",ink);
        jp(6,44,"Enter で編集を始める",accent);
        jp(6,62,"編集中は Ctrl+R で実行",dim);
        if(verdict[0]) jp(6,89,verdict,accent);
        return;
    }
    jp(6,22,verdict,good);
    unsigned count=jsconsole_count();
    if(count) {
        paint_ascii(6,44,"CONSOLE",dim);
        unsigned first=count>4?count-4:0;
        for(unsigned i=first;i<count;i++) jp(6,54+(int)(i-first)*LINE_H,jsconsole_line(i),ink);
    }
}
#endif

void tutorial_repaint_all(void) {
    dirty=true;
    if(state==TUTORIAL_WRITING) code_repaint_all();
}

void tutorial_draw(void) {
#ifdef TUTORIAL_EXTERNAL
    tutorial_present_reference();
#endif
    if(state==TUTORIAL_WRITING) { code_draw(); dirty=false; return; }
    dirty=false;
    strip=board_strip();
    const lesson_t *l=lesson_at(chapter);
    const uint16_t ink   =board_rgb(222,232,244);
    const uint16_t dim   =board_rgb(96,118,146);
    const uint16_t accent=board_rgb(120,200,255);
    const uint16_t good  =board_rgb(130,230,150);
    const uint16_t rule  =board_rgb(24,40,62);

    char progress[12];
    snprintf(progress,sizeof(progress),"%u/%u",chapter+1,lesson_count());

    for(strip_y=0;strip_y<LCD_H;strip_y+=STRIP_H) {
        strip_h=LCD_H-strip_y<STRIP_H?LCD_H-strip_y:STRIP_H;
        paint_begin(strip,strip_y,strip_h);
        for(int i=0;i<LCD_W*strip_h;i++) strip[i]=board_rgb(6,11,20);

        jp(4,1,reference?"書き方のまとめ":l->title,accent);
        paint_ascii(LCD_W-28,3,progress,dim);
        paint_fill(0,14,LCD_W,1,rule);

        if(reference) {
            for(unsigned r=0;r<LESSON_REF_ROWS;r++)
                jp(6,BODY_TOP+(int)r*LINE_H,lesson_reference(r),ink);
#ifdef TUTORIAL_EXTERNAL
        } else if(external_available) {
            draw_lesson_status(ink,dim,accent,good);
#endif
        } else {
            for(unsigned r=0;r<LESSON_BODY_ROWS;r++)
                jp(6,BODY_TOP+(int)r*LINE_H,l->body[r],ink);
            jp(6,BODY_TOP+LESSON_BODY_ROWS*LINE_H,l->hint,dim);
            if(verdict[0]) jp(6,92,verdict,cleared?good:accent);
        }

        paint_fill(0,LCD_H-13,LCD_W,1,rule);
        jp(4,LCD_H-12,reference?"Tab:もどる":
           cleared?"Enter:次へ Tab:まとめ ←→:章":
                   "Enter:書く Tab:まとめ Del:戻す",dim);
        ESP_ERROR_CHECK(board_present(strip_y,strip_h,strip));
    }
}
