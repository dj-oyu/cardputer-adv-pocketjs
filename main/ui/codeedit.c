#include "codeedit.h"
#include "vimcmd.h"
#include "utf8.h"
#include "board.h"
#include "paint.h"
#include "jpfont.h"
#include "skk_session.h"
#include "srcstore.h"
#include "sound.h"
#include "skk_core.h"
#include "jsconsole.h"
#include "jslex.h"
#include "esp_log.h"
#include "fonts.h"
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
#include "msp2807.h"
#endif
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

// A gap buffer would save the memmove on every insert, but the source is
// capped at 8 KB and one memmove of that is microseconds — far below the 27 ms
// the repaint costs. A flat buffer keeps the cursor arithmetic obvious.
//
// On the heap rather than in .bss, and not because 8 KB is much to reserve but
// because of *when* it is reserved: as a static it was resident from boot to
// power-off, including the whole of a run, which is the one moment the guest,
// the font atlas and the Wi-Fi driver are all competing for a contiguous
// block. It is taken when this screen opens, given back when it closes, and
// given back again for the length of every run — the source is in flash by
// then, so it comes back from there rather than from a copy.
static char   text_stub[1];
static char  *text = text_stub;   // never NULL: everything below walks it
static bool text_live(void) { return text!=text_stub; }

// Whether flash holds what the buffer holds. `doc.changed` cannot answer this
// on its own: a slot opened on its seed has never been written, is not
// modified, and would come back empty from a reload.
static bool stored;

// The buffer, the cursor and the modified flag live in the document the command
// engine works on, so there is one copy of each rather than two that drift.
static vim_doc_t   doc;
static vim_state_t vim;

// The kana state the person last asked for. Normal mode must not run the
// engine — the next key is a command, not a reading — so a toggle pressed
// there only records the wish, and each insert restores it.
static bool ime_wanted;

static size_t top_line;        // first visible line
// Pixels of the text column scrolled off to the left. A pixel rather than a
// column count because jpfont draws variable-width glyphs: "a" is 6 px and
// "あ" is 12, so "column 20" is not a position any two lines agree on.
// One offset is shared by all six rows -- per-line offsets would make a
// vertical motion slide the text sideways under the cursor.
static int    left_px;
static bool   dirty=true;
static char   notice[48];
static code_state_t state;

#define LINE_H   12
#define GUTTER   22
#define VIEW_TOP 16
#define VIEW_ROWS 6
#define CONSOLE_TOP (VIEW_TOP+VIEW_ROWS*LINE_H+3)
// 8 px rows, so four of them fit the 33 px between the code and the footer.
#define CONSOLE_ROWS 4
// The text column: everything right of the line numbers.
#if defined(MSP2807_HOME_DISPLAY) && defined(MSP2807_HOME_ANIMATION)
#define CODE_DUAL_DISPLAY 1
enum { EXT_ROWS = MSP2807_BANDS, EXT_GUTTER = 30 };
#define MAX_VIEW_ROWS EXT_ROWS
static bool dual_display;
static bool external_valid;
static uint32_t external_shown[EXT_ROWS];
#else
#define MAX_VIEW_ROWS VIEW_ROWS
#define dual_display false
#endif

static int source_width(void) {
#ifdef CODE_DUAL_DISPLAY
    if(dual_display) return MSP2807_WIDTH;
#endif
    return LCD_W;
}
static int source_rows(void) {
#ifdef CODE_DUAL_DISPLAY
    if(dual_display) return EXT_ROWS;
#endif
    return VIEW_ROWS;
}
static int source_gutter(void) {
#ifdef CODE_DUAL_DISPLAY
    if(dual_display) return EXT_GUTTER;
#endif
    return GUTTER;
}
// Scroll in bands rather than by one column. A margin alone still moves the
// view on every keystroke once the cursor is parked at the edge, which is the
// jitter that makes a scrolling editor unreadable; jumping a band puts the
// cursor well inside the window and buys 48 px of typing before the next move.
#define HSCROLL_BAND 48
// ...and keep this much of the line beyond the cursor in view, so the
// character being typed is never the last one on the panel.
#define HSCROLL_EDGE 24

// Draws something on the first frame, so a run that works looks like it did.
// It draws through kobako.kasane, as apps/hello/main.js does at greater length.
static const char TEMPLATE[] =
    "const view = kobako.kasane;\n"
    "let n = 0, t;\n"
    "view.replace(tx => {\n"
    "  tx.background(0x071425ff);\n"
    "  t = tx.text({bounds: [16, 40, 224, 58], font: 'display',\n"
    "    color: 0xf0f8ffff, text: 'Hello!', capacity: 32});\n"
    "});\n"
    "globalThis.frame = (b) => {\n"
    "  if (b & 0x4000) view.patch(tx => t.setText(tx, 'ENTER ' + (++n)));\n"
    "};\n";

code_state_t code_state(void) { return state; }
bool code_dirty(void) { return dirty; }
const char *code_source(size_t *out) { *out=doc.len; return text; }

// Takes the buffer if it is not held. A failure is not fatal: `cap` of zero
// makes the engine refuse every insert and the stub keeps every reader in
// bounds, so the screen still draws and still says why it is empty.
static void take_buffer(void) {
    if(!text_live()) {
        char *b=malloc(SRC_MAX+1);
        if(b) b[0]=0;
        else ESP_LOGE("code","NO MEMORY %u B; the slot is still in flash",
                      (unsigned)SRC_MAX+1);
        if(b) text=b;
    }
    doc.text=text; doc.cap=text_live()?SRC_MAX:0;
}
static void give_buffer(void) {
    if(text_live()) free(text);
    text=text_stub; text[0]=0;
    doc.text=text; doc.cap=0; doc.len=0;
}

// Which record this session reads and writes. Everything that saves goes
// through it, so a lesson can never reach the person's own program.
static unsigned slot=SRC_SLOT_USER;

// What the header calls this session: "JS" for the person's own program, the
// chapter number while a lesson is being worked on, so the two screens of the
// tutorial are never confused for each other.
static char label[4]="JS";

static void open_slot(unsigned which, const char *seed, size_t seed_len) {
    slot=which;
    take_buffer();
    // A document left unsaved when the screen closed is parked in flash, and
    // taking it back is what makes leaving the editor reversible. The draft is
    // read FIRST because both reads land in this one buffer and the one that
    // says "nothing here" empties it. The saved record is left alone in flash:
    // it still holds the last version the person asked to keep, and `changed`
    // below is what puts the draft back on the next close.
    size_t draft=text_live()?srcstore_draft_load(slot,text):0;
    bool restored=draft>0;
    doc.len=draft;
    // `stored` answers "is there a record to reload from", which the run path
    // depends on -- a restored draft is not one, whether or not a record for
    // this slot also exists.
    stored=!restored;
    if(!restored && text_live()) { doc.len=srcstore_load(slot,text); stored=true; }
    if(!doc.len && !restored && seed_len && text_live()) {
        if(seed_len>SRC_MAX) seed_len=SRC_MAX;
        memcpy(text,seed,seed_len);
        doc.len=seed_len;
        stored=false;                   // the seed has never been written
    }
    text[doc.len]=0;
    // Vim opens at the top of the file, and the first key is a command rather
    // than a character, so nothing is typed by accident on arrival.
    doc.cursor=0; doc.changed=restored;
    vim_reset(&vim);
    vim_clamp(&vim,&doc);
    top_line=0; left_px=0; state=CODE_EDIT; code_repaint_all();
    // The footer spends its room teaching how to type, so the two keys that
    // make the Playground worth opening are taught on arrival instead. The
    // first command message replaces this, which is right: it is onboarding,
    // not chrome.
    snprintf(notice,sizeof(notice),"C-R RUN  C-S SAVE");
    if(restored) snprintf(notice,sizeof(notice),"UNSAVED DRAFT %u B",(unsigned)doc.len);
    if(!text_live()) snprintf(notice,sizeof(notice),"NO MEMORY FOR SOURCE");
    ime_wanted=false;
    if(skk_session_ready()) { ime_reset(skk_session()); ime_set_on(skk_session(),false); }
}

void code_open(void) {
#ifdef CODE_DUAL_DISPLAY
    dual_display=msp2807_surface_ready();
    external_valid=false;
#endif
    snprintf(label,sizeof(label),"JS");
    open_slot(SRC_SLOT_USER,TEMPLATE,sizeof(TEMPLATE)-1);
}

void code_open_lesson(unsigned lesson, const char *seed, size_t seed_len) {
#ifdef CODE_DUAL_DISPLAY
    dual_display=false;
#endif
    snprintf(label,sizeof(label),"T%u",(lesson+1)%100u);
    open_slot(SRC_SLOT_LESSON+lesson,seed,seed_len);
    // A chapter tells the learner to type the line and press Ctrl+R, and that
    // sentence has to stay true. Normal mode would read those letters as
    // commands, and the first thing a tutorial must not do is teach a second
    // language before the first one. The Playground still opens in normal mode;
    // this is the one screen where arriving means typing.
    vim_begin_insert(&vim);
}

// Leaving the screen. The buffer is 8 KB that nothing reads again until the
// next open, and the next open reads it out of flash -- so an edit that was
// never saved has to be written somewhere first. It goes to the draft record,
// which is why `:q!` and the force stop no longer cost the work, and why the
// person can run KOBAKO PET in the middle of writing a program and come back
// to the half-written line. A document with no unsaved change drops any draft
// instead: whatever is parked would be older than the record.
void code_close(void) {
    if(text_live()) {
        if(doc.changed) srcstore_draft_save(slot,text,doc.len);
        else srcstore_draft_clear();
    }
    give_buffer();
}

// The guest has finished parsing out of this buffer, so it goes back to the
// heap for the length of the run — which is exactly the stretch in which the
// radio needs about 48 KB free and finds 23. do_run() has written the source to
// flash by now, which is what makes this a release rather than a loss.
void code_run_release(void) { give_buffer(); }

// The run is over and the screen is about to be read again. The document comes
// back byte for byte, so the cursor and the undo ring's offsets still mean what
// they meant.
void code_run_restore(void) {
    take_buffer();
    doc.len=text_live()?srcstore_load(slot,text):0;
    text[doc.len]=0;
    if(doc.cursor>doc.len) doc.cursor=doc.len;
    vim_clamp(&vim,&doc);
    doc.changed=false; stored=true;
    // Nothing was sent to the panel while the guest owned it, so the record of
    // what it is showing is worthless: everything has to go out again.
    code_repaint_all();
}

void code_returned(const char *error) {
    state=CODE_EDIT; code_repaint_all();
    snprintf(notice,sizeof(notice),"%s",error?error:"RETURNED");
}

// ---- text mechanics -------------------------------------------------------
//
// The engine has its own copies of these for the commands; these are the
// drawing side's, which only ever reads.

static size_t line_start(size_t i) {
    while(i && text[i-1]!='\n') i--;
    return i;
}
static size_t line_end(size_t i) {
    while(i<doc.len && text[i]!='\n') i++;
    return i;
}
static size_t cursor_line(void) {
    size_t line=0;
    for(size_t i=0;i<doc.cursor;i++) if(text[i]=='\n') line++;
    return line;
}

static int glyph_width(const char *s, size_t n);

// The width of the cell the caret covers, which is one character in normal
// mode and a bar between characters otherwise. It is part of what has to stay
// on screen: a caret sitting on the last visible glyph is half off the panel.
static int caret_cell(void) {
    if(vim_mode(&vim)!=VIM_NORMAL) return 1;
    if(doc.cursor>=doc.len || text[doc.cursor]=='\n') return 5;
    size_t n=1;
    while(doc.cursor+n<doc.len && utf8_is_cont(text[doc.cursor+n])) n++;
    return glyph_width(text+doc.cursor,n);
}

// Keep the cursor's line inside the window, and the cursor itself inside the
// text column. Both are view properties: vimcmd.c owns the cursor and has no
// screen to keep it on, which is what makes it host-testable.
static void follow_cursor(void) {
    size_t line=cursor_line();
    const size_t rows=source_rows();
    if(line<top_line) top_line=line;
    else if(line>=top_line+rows) top_line=line-rows+1;

    size_t ls=line_start(doc.cursor);
    int cx=glyph_width(text+ls,doc.cursor-ls), cw=caret_cell();
    // Left first, then right: a band is wider than the margin, so the two can
    // never both want to run, and a line shorter than the current offset ends
    // with the first loop walking the view back to the start of the line.
    while(left_px>0 && cx-left_px<HSCROLL_EDGE) {
        left_px-=HSCROLL_BAND;
        if(left_px<0) left_px=0;
    }
    while(cx+cw-left_px>source_width()-source_gutter()-HSCROLL_EDGE) left_px+=HSCROLL_BAND;
}

// ---- keys -----------------------------------------------------------------

static void do_save(void) {
    bool written=srcstore_save(slot,text,doc.len);
    snprintf(notice,sizeof(notice),written?"SAVED %u B":"SAVE FAILED",
             (unsigned)doc.len);
    if(written) {
        doc.changed=false; stored=true;
        srcstore_draft_clear();
    }
    sound_play(1);
}

static void do_run(void) {
    // Saving only what changed keeps a run from erasing three flash sectors,
    // and stalling the UI while it does. `stored` is the second half of that
    // test: the buffer is handed back to the heap for the length of the run and
    // reloaded from flash afterwards, so a seed that was never written would
    // come back as an empty document.
    if(doc.changed || !stored) {
        // The run releases the editor buffer, so a failed save must leave it open.
        if(!srcstore_save(slot,text,doc.len)) {
            snprintf(notice,sizeof(notice),"SAVE FAILED");
            return;
        }
        srcstore_draft_clear();
        doc.changed=false; stored=true;
    }
    state=CODE_RUNNING;
    snprintf(notice,sizeof(notice),"RUNNING");
}

static void do_new(void) {
    // The template is what a first-ever open starts from, not what "new" means
    // afterwards.
    text[0]=0; doc.len=0; doc.cursor=0; doc.changed=true;
    stored=false;
    top_line=0; left_px=0;
    vim_reset(&vim);
    // Emptying the document is followed by typing into it, so it starts typing.
    // A host piping a source in over USB depends on that too: it sends C-n and
    // then the bytes, and in normal mode those bytes would be commands.
    vim_begin_insert(&vim);
    if(skk_session_ready()) ime_set_on(skk_session(),ime_wanted);
    jsconsole_set_error(NULL);
    snprintf(notice,sizeof(notice),"NEW");
}

// One line per command, so a host script can assert on the cursor without a
// screenshot. Insert-mode keystrokes are deliberately silent: a host piping a
// 6 KB source in would otherwise get 6000 log lines through a 1 KB USB buffer,
// and the drawing task would stall behind them.
static void log_state(void) {
    static const char *const NAMES[]={"NORMAL","INSERT","CMD"};
    ESP_LOGI("code","VIM %s L%u C%u B%u",NAMES[vim_mode(&vim)],
             (unsigned)cursor_line()+1,
             (unsigned)(doc.cursor-line_start(doc.cursor)),
             (unsigned)doc.len);
}

bool code_key(const keystroke_t *k) {
    dirty=true;
    if(state==CODE_RUNNING) return true;

    if(k->toggle_ime) {
        ime_wanted=!ime_wanted;
        if(skk_session_ready() && vim_mode(&vim)==VIM_INSERT)
            ime_set_on(skk_session(),ime_wanted);
        snprintf(notice,sizeof(notice),"IME %s",ime_wanted?"ON":"OFF");
        return true;
    }
    if(!k->len) return true;

    // The editor's own three keys, in every mode, because the footer promises
    // them and tools/kobako_bridge.py drives the editor with them. They are
    // taken before the IME so a save is never swallowed by a conversion.
    if(k->text[0]) switch(k->text[0]) {
        case 0x13: do_save(); return true;   // C-s
        case 0x12: do_run();  return true;   // C-r
        case 0x0e: do_new();  return true;   // C-n
    }

    vim_key_t vk={VIM_KEY_TEXT,k->text,k->len};
    if(k->text[0]=='\0') {
        const char *name=k->text+1;
        size_t n=k->len-1;
        if(n==3&&!memcmp(name,"esc",3))        vk.kind=VIM_KEY_ESC;
        else if(n==3&&!memcmp(name,"del",3))   vk.kind=VIM_KEY_BACKSPACE;
        else if(n==4&&!memcmp(name,"left",4))  vk.kind=VIM_KEY_LEFT;
        else if(n==5&&!memcmp(name,"right",5)) vk.kind=VIM_KEY_RIGHT;
        else if(n==2&&!memcmp(name,"up",2))    vk.kind=VIM_KEY_UP;
        else if(n==4&&!memcmp(name,"down",4))  vk.kind=VIM_KEY_DOWN;
        else return true;
        vk.text=NULL; vk.len=0;
    } else if(k->text[0]==0x03) {
        // C-c. This keyboard has no Escape of its own — Fn+` produces the token
        // above and a host sends 0x1b — so leaving a mode has a second surface
        // that needs neither.
        vk.kind=VIM_KEY_ESC; vk.text=NULL; vk.len=0;
    }

    // Only insert mode may reach the IME. In normal mode a key is a command,
    // and handing `d` to a kana engine would make it one half of a reading.
    if(vim_mode(&vim)==VIM_INSERT && vk.kind==VIM_KEY_TEXT && skk_session_ready()) {
        ime_t *im=skk_session();
        ime_disp_t d=ime_feed(im,k->text,k->len);
        if(d==IME_TEXT) {
            size_t n=0;
            const char *committed=ime_text(im,&n);
            vim_key_t t={VIM_KEY_TEXT,committed,n};
            vim_feed(&vim,&doc,t);
            follow_cursor();
            return true;
        }
        if(d==IME_TAKEN) return true;
    }

    bool was_insert = vim_mode(&vim)==VIM_INSERT;
    // Leaving insert drops whatever was being composed rather than committing
    // it: a mode change must not put a half-converted reading in the source.
    if(vk.kind==VIM_KEY_ESC && was_insert && skk_session_ready()) {
        ime_reset(skk_session());
        ime_set_on(skk_session(),false);
    }

    vim_action_t act=vim_feed(&vim,&doc,vk);

    if(!was_insert && vim_mode(&vim)==VIM_INSERT && skk_session_ready())
        ime_set_on(skk_session(),ime_wanted);

    const char *m=vim_message(&vim);
    if(m[0]) snprintf(notice,sizeof(notice),"%s",m);
    follow_cursor();
    if(vim_mode(&vim)!=VIM_INSERT || !was_insert) log_state();

    switch(act) {
        case VIM_ACT_SAVE:       do_save(); break;
        case VIM_ACT_SAVE_QUIT:  do_save(); return false;
        case VIM_ACT_QUIT:
            // `:q` on unsaved work refuses and says which command means it.
            if(doc.changed) { snprintf(notice,sizeof(notice),"NO WRITE (:q! TO DROP)"); break; }
            return false;
        case VIM_ACT_QUIT_FORCE: return false;
        case VIM_ACT_NONE:       break;
    }
    return true;
}

// ---- drawing --------------------------------------------------------------

static uint16_t *strip;
static int strip_y, strip_h;

// Colouring for the visible window only. Runs are contiguous within a line, so
// storing a length and a kind is enough — the offset of each run is the sum of
// the ones before it, and nothing has to hold a byte-per-character map.
// 6 rows x 24 runs x 2 bytes plus bookkeeping: under 400 bytes of BSS.
#define SPANS_PER_ROW 24
// The most bytes one row keeps. It bounds the *window*, not the line: what is
// kept starts at the first chunk the column overlaps, so 218 px of column is
// about 37 latin characters plus however far past the edge the chunk that
// straddles it runs -- 255 bytes in the worst case. Measuring it from the start
// of the line instead is what made a line scrolled past its 256th byte draw
// blank, with only the caret on it; tools/test_codeedit.c asserts the row has
// ink. This is a byte cap, not an array bound: the span table is unchanged, so
// it costs no BSS.
#define ROW_BYTES_MAX 256
static uint8_t span_len[MAX_VIEW_ROWS][SPANS_PER_ROW];
static uint8_t span_kind[MAX_VIEW_ROWS][SPANS_PER_ROW];
static uint8_t span_n[MAX_VIEW_ROWS];
static uint16_t row_off[MAX_VIEW_ROWS];   // SRC_MAX is 8192, so 16 bits reach it
// Where row_off[] sits, in pixels from the start of its line, and how far into
// the line the collector has walked. Both are pixels because the pen is: the
// bytes the collector skipped still moved it right.
static int row_x[MAX_VIEW_ROWS];
static int row_px[MAX_VIEW_ROWS];
static uint16_t row_kept[MAX_VIEW_ROWS];

static void span_reset(void) {
    memset(span_n,0,sizeof(span_n));
    memset(row_x,0,sizeof(row_x));
    memset(row_px,0,sizeof(row_px));
    memset(row_kept,0,sizeof(row_kept));
}

// A chunk boundary that is also a character boundary. Both glyph_width() and
// jpfont_draw_clip() decode from the first byte of what they are handed, so a
// chunk cut through a UTF-8 sequence is U+FFFD to one of them and a different
// number of pixels to the other -- the two would then disagree about where the
// rest of the line starts.
static size_t span_chop(size_t off, size_t take, size_t length) {
    while(take && take<length && utf8_is_cont(text[off+take])) take--;
    return take;
}

// jslex hands back one run at a time, in order within a line; long runs arrive
// split at 255 bytes so a uint8 length is always enough.
//
// Only the runs the text column can actually show are kept. A run wholly left
// of the column advances the pen and is dropped, which is what keeps a deep
// scroll costing the same as a shallow one and lets the span table stay small
// no matter how long the line is.
static void span_collect(void *user_data, unsigned line,
                         size_t off, size_t length, uint8_t kind) {
    unsigned base=*(unsigned*)user_data;
    if(line<base) return;
    unsigned row=line-base;
    if(row>=(unsigned)source_rows()) return;
    while(length) {
        size_t take=span_chop(off,length>255?255:length,length);
        if(!take) return;
        int w=glyph_width(text+off,take);
        if(row_px[row]+w<=left_px) {          // wholly left of the column
            row_px[row]+=w; off+=take; length-=take;
            continue;
        }
        if(row_px[row]-left_px>=source_width()-source_gutter()) return;
        if(row_kept[row]>=ROW_BYTES_MAX) return;
        if(row_kept[row]+take>ROW_BYTES_MAX) {
            take=span_chop(off,ROW_BYTES_MAX-row_kept[row],length);
            if(!take) return;
            w=glyph_width(text+off,take);
        }
        if(!row_kept[row]) {
            if(off>0xffff) return;            // past what row_off can address
            row_off[row]=(uint16_t)off;
            row_x[row]=row_px[row];
        }
        if(span_n[row]<SPANS_PER_ROW) {
            span_len[row][span_n[row]]=(uint8_t)take;
            span_kind[row][span_n[row]]=kind;
            span_n[row]++;
        } else {
            // Out of run slots. Dropping the rest would leave the tail of a
            // busy line — `x=1;y=2;z=3;...` is four runs per four characters —
            // simply unpainted, so it joins the previous run and keeps its
            // colour instead of vanishing.
            unsigned last=SPANS_PER_ROW-1;
            size_t room=255-span_len[row][last];
            if(!room) return;
            if(take>room) {
                take=span_chop(off,room,length);
                if(!take) return;
                w=glyph_width(text+off,take);
            }
            span_len[row][last]=(uint8_t)(span_len[row][last]+take);
        }
        row_kept[row]+=(uint16_t)take; row_px[row]+=w;
        off+=take; length-=take;
    }
}


// The console strip and the error line, where 33 px has to hold several rows.
// Latin keeps the 5x7 face at 6 px — misaki's own is 3 px wide and unreadable
// at this size — and everything above U+007F comes from misaki's 8x8, so both
// sit inside the same 8 px row.
static void small_text(int x,int y,const char *s,size_t len,uint16_t colour) {
    for(size_t i=0;i<len && x<LCD_W;) {
        unsigned char c=(unsigned char)s[i];
        if(c<0x80) {
            char one[2]={(char)c,0};
            paint_ascii(x,y+1,one,colour);   // 7 rows inside the 8 px row
            x+=6; i++;
            continue;
        }
        size_t run=1;
        while(i+run<len && utf8_is_cont(s[i+run])) run++;
        x=jpfont_draw(JPFONT_SMALL,strip,strip_y,strip_h,x,y,s+i,run,colour);
        i+=run;
    }
}

// The bands of the screen. Each is drawn once per strip and clips itself, so
// none of them needs to know which strip is live — paint_begin holds that.
typedef struct {
    uint16_t ink, dim, accent, warn, caret, rule, ground;
    uint16_t span[JSLEX_KINDS];
} palette_t;
static palette_t colour;
static ime_t *ime;                // the session, or NULL when there is no dict
static size_t caret_line;

static void draw_header(void) {
    paint_ascii(4,3,label,colour.dim);
    paint_ascii(20,3,doc.changed?"*":" ",colour.warn);
    char pos[24];
    snprintf(pos,sizeof(pos),"L%u %uB",(unsigned)caret_line+1,(unsigned)doc.len);
    paint_ascii(30,3,pos,colour.dim);
    // The tutorial's verdicts come through here, so this line has to carry
    // Japanese; misaki's 8 px fits the 14 px header.
    if(notice[0]) small_text(104,2,notice,strlen(notice),colour.accent);
    paint_fill(0,13,LCD_W,1,colour.rule);
}

static int glyph_width(const char *s, size_t n) {
    return (int)(jpfont_ready(JPFONT_TEXT) ? jpfont_width(JPFONT_TEXT,s,n) : 6*n);
}

static int draw_source_text(int x, int y, const char *s, size_t n, uint16_t ink) {
#ifdef CODE_DUAL_DISPLAY
    if(dual_display)
        return jpfont_draw_clip_width(JPFONT_TEXT,strip,strip_y,strip_h,x,y,s,n,ink,
                                     EXT_GUTTER,MSP2807_WIDTH,MSP2807_WIDTH);
#endif
    return jpfont_draw_clip(JPFONT_TEXT,strip,strip_y,strip_h,x,y,s,n,ink,GUTTER,LCD_W);
}

// The caret, and over it whatever the IME is composing. A reading being
// converted lives in the engine, not in the buffer, so it has to be drawn
// where it will land: without this the whole of "Kanji" stays invisible until
// it commits and typing looks like it stopped.
static void draw_caret(int x,int y,size_t line_at) {
    size_t plen=0;
    const char *pre=ime?ime_preedit(ime,&plen):NULL;
    int cx=x+glyph_width(text+line_at,doc.cursor-line_at);
    const int width=source_width();
    if(plen && jpfont_ready(JPFONT_TEXT)) {
        int pw=(int)jpfont_width(JPFONT_TEXT,pre,plen);
        paint_fill(cx,y,pw<width-cx?pw:width-cx,LINE_H,board_rgb(18,34,54));
        draw_source_text(cx,y,pre,plen,colour.accent);
        cx+=pw;
    }
    if(vim_mode(&vim)!=VIM_NORMAL || plen) { paint_fill(cx,y,1,LINE_H,colour.caret); return; }
    // Normal mode sits *on* a character, so the caret covers one. The panel has
    // no inverse mode, so the glyph is painted again in the background colour
    // rather than left buried under the block.
    size_t n=0;
    if(doc.cursor<doc.len && text[doc.cursor]!='\n') {
        n=1;
        while(doc.cursor+n<doc.len && utf8_is_cont(text[doc.cursor+n])) n++;
    }
    int w=n?glyph_width(text+doc.cursor,n):5;
    paint_fill(cx,y,w<width-cx?w:width-cx,LINE_H,colour.caret);
    if(n && jpfont_ready(JPFONT_TEXT))
        draw_source_text(cx,y,text+doc.cursor,n,colour.ground);
}

// The six visible rows, worked out once per repaint. This used to be walked
// inside draw_lines(), which the strip loop called seventeen times: the line
// scan, the line_end() of every row and the span bookkeeping all ran once per
// strip to produce the same six answers.
typedef struct {
    bool   used;        // a line reaches this row
    size_t line;        // 0-based line number
    size_t at, end;     // its bytes, without the newline
} vrow_t;
static vrow_t vrow[MAX_VIEW_ROWS];

static void rows_prepare(void) {
    const int rows=source_rows();
    for(int r=0;r<rows;r++) vrow[r].used=false;
    size_t i=0, line=0;
    while(line<top_line && i<doc.len) { if(text[i]=='\n') line++; i++; }
    for(int r=0;r<rows && i<=doc.len;r++,line++) {
        size_t end=line_end(i);
        vrow[r]=(vrow_t){.used=true,.line=line,.at=i,.end=end};
        if(end>=doc.len) break;
        i=end+1;
    }
}

static void draw_row(int row) {
    if(!vrow[row].used) return;
    int y=VIEW_TOP+row*LINE_H;
    const int gutter=source_gutter(), width=source_width();
#ifdef CODE_DUAL_DISPLAY
    if(dual_display) {
        y=row*MSP2807_BAND_H+2;
        if(vrow[row].line==caret_line)
            paint_fill(0,y-2,width,MSP2807_BAND_H,board_rgb(12,22,37));
    }
#endif
    char num[8];
    snprintf(num,sizeof(num),dual_display?"%4u":"%3u",(unsigned)vrow[row].line+1);
    paint_ascii(2,y+2,num,vrow[row].line==caret_line?colour.accent:colour.rule);
    // The one thing that says the line continues off to the left. Without it a
    // scrolled view and a short line are the same picture.
    if(left_px) paint_fill(gutter-2,y,1,LINE_H,colour.accent);

    // Everything below draws with the pen left of the column when scrolled, so
    // the clip is what keeps a half-visible glyph off the line numbers.
    paint_clip(gutter,width);
    // row_x is where the first kept run sits in its line; everything before it
    // was skipped by the collector, not drawn off the left edge, so the pen
    // starts there rather than at the start of the line.
    int x=gutter-left_px+row_x[row];
    size_t at=span_n[row]?row_off[row]:vrow[row].at;
    for(unsigned sp=0;sp<span_n[row] && x<width;sp++) {
        size_t n=span_len[row][sp];
        uint16_t c=colour.span[span_kind[row][sp]];
        if(jpfont_ready(JPFONT_TEXT))
            x=draw_source_text(x,y,text+at,n,c);
        else {
            char flat[ROW_BYTES_MAX+1];
            memcpy(flat,text+at,n); flat[n]=0;
            paint_ascii(x,y+2,flat,c); x+=6*(int)n;
        }
        at+=n;
    }
    if(vrow[row].line==caret_line &&
       doc.cursor>=vrow[row].at && doc.cursor<=vrow[row].end)
        draw_caret(gutter-left_px,y,vrow[row].at);
    paint_clip(0,width);
}

// Candidates while converting, otherwise what the last run said: its exception
// if it threw, else the lines it printed.
static void draw_console(int top, unsigned max_rows) {
    paint_fill(0,top-2,LCD_W,1,colour.rule);
    int ncand=ime?ime_cand_count(ime):0, sel=ime?ime_sel(ime):-1;
    const char *failure=jsconsole_error();
    if(ncand>0 && sel>=0 && jpfont_ready(JPFONT_TEXT)) {
        char tag[16];
        snprintf(tag,sizeof(tag),"%u/%u",
                 (unsigned)(sel+1)%1000u,(unsigned)ncand%1000u);
        paint_ascii(4,top+2,tag,colour.dim);
        int cx=44;
        for(int c=sel;c<ncand && cx<LCD_W-16;c++) {
            size_t clen=0;
            const char *cand=ime_cand(ime,c,&clen);
            if(!cand) break;
            cx=jpfont_draw(JPFONT_TEXT,strip,strip_y,strip_h,cx,top,cand,clen,
                           c==sel?colour.ink:colour.dim);
            cx+=6;
        }
        return;
    }
    if(failure) { small_text(4,top,failure,strlen(failure),colour.warn); return; }
    unsigned n=jsconsole_count(), rows=n<max_rows?n:max_rows;
    for(unsigned r=0;r<rows;r++) {
        const char *line=jsconsole_line(n-rows+r);
        small_text(4,top+(int)r*8,line,strlen(line),colour.dim);
    }
}

// The last row. This is the only thing standing between a modal editor and
// someone writing their first JavaScript on this machine, so it does not
// decorate — it says which mode is on and which key gets out of it.
//
// The mode is a filled badge rather than text among text: the two modes differ
// by hue before they differ by word, so "why are my letters disappearing" is
// answerable at a glance, and the hint next to it names a key that exists on
// this keyboard. Escape is Fn+` here and nowhere in the legend, which is
// exactly the thing a person cannot guess.
#define BADGE_W  42
#define HINT_X   48
#define ECHO_X   160
#define KANA_X   210

static void draw_footer(void) {
    paint_fill(0,LCD_H-11,LCD_W,1,colour.rule);
    size_t clen=0;
    const char *cmd=vim_cmdline(&vim,&clen);
    if(cmd) {
        // The ':' or '/' is its own indicator, so the line takes the whole row.
        char line[VIM_CMD_MAX+2];
        line[0]=vim.cmd_kind;
        size_t n=clen<sizeof(line)-2?clen:sizeof(line)-2;
        memcpy(line+1,cmd,n); line[n+1]=0;
        paint_ascii(4,LCD_H-8,line,colour.ink);
        paint_fill(4+6*(int)(n+1),LCD_H-9,1,9,colour.caret);
        return;
    }

    bool insert=vim_mode(&vim)==VIM_INSERT;
    paint_fill(0,LCD_H-10,BADGE_W,10,insert?colour.warn:colour.accent);
    paint_ascii(3,LCD_H-8,insert?"INSERT":"NORMAL",colour.ground);
    paint_ascii(HINT_X,LCD_H-8,
                insert?"Fn+` = DONE TYPING":"PRESS i TO TYPE",
                insert?colour.ink:colour.dim);

    const char *echo=vim_pending(&vim);
    if(echo[0]) paint_ascii(ECHO_X,LCD_H-8,echo,colour.ink);

    // Four characters, because the badge and the hint now own the room the
    // long form used to have. KANA and KATA still read apart.
    const char *kana="EN";
    if(skk_session_ready() && ime_on(skk_session()))
        kana = ime_mode(skk_session())==SKK_MODE_KATA ? "KATA" : "KANA";
    paint_ascii(KANA_X,LCD_H-8,kana,colour.accent);
}

// ---- what the panel is showing --------------------------------------------
//
// There is no second framebuffer and no read-back: board_capture copies the
// strip before the byte swap and MISO is unwired, so nothing in software can
// see the glass. This table is therefore the *only* record of what is on it,
// and a band left out of it stays wrong until something else redraws that
// strip -- invisibly, because a capture only shows the strips that were sent.
//
// So each band carries a hash of every value its draw_* function reads. Adding
// a value to one of those functions without adding it here is the whole class
// of bug this arrangement can have, and tools/test_codeedit.c exists to catch
// it: it renders every frame twice, once incrementally and once in full, and
// compares the pixels.
enum {
    BAND_HEADER = 0,
    BAND_ROW,                            // ...and VIEW_ROWS-1 more
    BAND_CONSOLE = BAND_ROW+VIEW_ROWS,
    BAND_FOOTER,
    BAND_COUNT
};
#define BAND_ALL ((1u<<BAND_COUNT)-1u)

// Screen rows each band owns, [y0,y1). Rows 14-15 and 88 belong to no band:
// nothing but the ground colour is ever drawn there, so a strip that is never
// sent again cannot make them wrong.
static const uint8_t BAND_Y0[BAND_COUNT]={
    0,
    VIEW_TOP+0*LINE_H, VIEW_TOP+1*LINE_H, VIEW_TOP+2*LINE_H,
    VIEW_TOP+3*LINE_H, VIEW_TOP+4*LINE_H, VIEW_TOP+5*LINE_H,
    CONSOLE_TOP-2, LCD_H-11,
};
static const uint8_t BAND_Y1[BAND_COUNT]={
    14,
    VIEW_TOP+1*LINE_H, VIEW_TOP+2*LINE_H, VIEW_TOP+3*LINE_H,
    VIEW_TOP+4*LINE_H, VIEW_TOP+5*LINE_H, VIEW_TOP+6*LINE_H,
    CONSOLE_TOP+CONSOLE_ROWS*8+1, LCD_H,
};

static uint32_t shown[BAND_COUNT];
static bool     shown_valid;
static unsigned since_full;

// Every so often, send everything whether or not it looks unchanged. This does
// not make a missed input correct -- it makes it temporary, which is the
// difference between a display bug someone can describe and one that survives
// until the screen is left. 120 frames is about two seconds at frame_ms=16 and
// costs 1/120th of the saving.
#define FULL_EVERY 120

void code_repaint_all(void) { shown_valid=false; dirty=true; }

static uint32_t hbytes(uint32_t h, const void *p, size_t n) {
    const unsigned char *b=(const unsigned char*)p;
    while(n--) { h^=*b++; h*=16777619u; }
    return h;
}
static uint32_t hu(uint32_t h, uint32_t v) { return hbytes(h,&v,sizeof v); }
static uint32_t hstr(uint32_t h, const char *t) {
    return t ? hbytes(hu(h,1),t,strlen(t)) : hu(h,0);
}

// Shared by every band: the faces and the dictionary can arrive after the
// first repaint, and each of them changes what all four draw.
static uint32_t hband_env(void) {
    uint32_t h=2166136261u;
    h=hu(h,jpfont_ready(JPFONT_TEXT));
    h=hu(h,jpfont_ready(JPFONT_SMALL));
    return hu(h,ime!=NULL);
}

static uint32_t hband_header(void) {
    uint32_t h=hband_env();
    h=hstr(h,label);
    h=hu(h,doc.changed);
    h=hu(h,(uint32_t)caret_line);
    h=hu(h,(uint32_t)doc.len);
    return hstr(h,notice);
}

static uint32_t hband_row(int row) {
    uint32_t h=hu(hband_env(),vrow[row].used);
    if(!vrow[row].used) return h;
    h=hu(h,(uint32_t)vrow[row].line);
    h=hu(h,(uint32_t)left_px);
    h=hu(h,vrow[row].line==caret_line);      // the gutter's colour
    // The bytes actually painted are the spans, not the whole line: what falls
    // past ROW_BYTES_MAX is not drawn and must not be hashed, or a repaint
    // would be ordered for a change nobody can see.
    size_t at=span_n[row]?row_off[row]:vrow[row].at, n=0;
    h=hu(h,span_n[row]);
    h=hu(h,(uint32_t)row_x[row]);            // where the kept runs start
    for(unsigned sp=0;sp<span_n[row];sp++) {
        h=hu(h,span_len[row][sp]);
        h=hu(h,span_kind[row][sp]);
        n+=span_len[row][sp];
    }
    if(at>doc.len) at=doc.len;
    if(at+n>doc.len) n=doc.len-at;
    h=hbytes(h,text+at,n);
    bool caret = vrow[row].line==caret_line &&
                 doc.cursor>=vrow[row].at && doc.cursor<=vrow[row].end;
    h=hu(h,caret);
    if(caret) {
        size_t plen=0;
        const char *pre=ime?ime_preedit(ime,&plen):NULL;
        h=hu(h,(uint32_t)doc.cursor);
        h=hu(h,vim_mode(&vim));
        h=hu(h,(uint32_t)plen);
        if(plen) h=hbytes(h,pre,plen);
    }
    return h;
}

static uint32_t hband_console(void) {
    uint32_t h=hband_env();
    int ncand=ime?ime_cand_count(ime):0, sel=ime?ime_sel(ime):-1;
    h=hu(h,(uint32_t)ncand); h=hu(h,(uint32_t)sel);
    if(ncand>0 && sel>=0) {
        for(int c=sel;c<ncand;c++) {
            size_t clen=0;
            const char *cand=ime_cand(ime,c,&clen);
            if(!cand) break;
            h=hbytes(hu(h,(uint32_t)clen),cand,clen);
        }
        return h;                     // the candidate line replaces the rest
    }
    h=hstr(h,jsconsole_error());
    unsigned n=jsconsole_count(), rows=n<CONSOLE_ROWS?n:CONSOLE_ROWS;
    h=hu(h,rows);
    for(unsigned r=0;r<rows;r++) h=hstr(h,jsconsole_line(n-rows+r));
    return h;
}

static uint32_t hband_footer(void) {
    uint32_t h=hband_env();
    size_t clen=0;
    const char *cmd=vim_cmdline(&vim,&clen);
    h=hu(h,cmd!=NULL);
    if(cmd) return hbytes(hu(hu(h,(uint32_t)clen),(unsigned char)vim.cmd_kind),cmd,clen);
    h=hu(h,vim_mode(&vim));
    h=hstr(h,vim_pending(&vim));
    bool kana=skk_session_ready() && ime_on(skk_session());
    h=hu(h,kana);
    return hu(h,kana?(uint32_t)ime_mode(skk_session()):0u);
}

static void draw_band(int band) {
    if(band==BAND_HEADER)       draw_header();
    else if(band==BAND_CONSOLE) draw_console(CONSOLE_TOP,CONSOLE_ROWS);
    else if(band==BAND_FOOTER)  draw_footer();
    else                        draw_row(band-BAND_ROW);
}

static void prepare_editor_view(void) {
    ime = skk_session_ready() ? skk_session() : NULL;
    caret_line=cursor_line();
    colour=(palette_t){
        .ink=board_rgb(220,230,242), .dim=board_rgb(92,116,146),
        .accent=board_rgb(120,200,255), .warn=board_rgb(240,180,110),
        .caret=board_rgb(120,200,255), .rule=board_rgb(22,38,58),
        .ground=board_rgb(6,11,20),
        .span={
            [JSLEX_PLAIN]  =board_rgb(220,230,242),
            [JSLEX_KEYWORD]=board_rgb(130,190,255),
            [JSLEX_STRING] =board_rgb(150,220,160),
            [JSLEX_COMMENT]=board_rgb(96,116,140),
            [JSLEX_NUMBER] =board_rgb(240,190,130),
        },
    };

    rows_prepare();
    // Colour the visible window once. Doing it inside the strip loop would
    // scan the source seventeen times for one repaint. It still runs on every
    // repaint: the lexer's state at a line depends on every byte before it, so
    // skipping the scan needs a per-line state cache, which is a separate
    // change with its own measurement.
    span_reset();
    unsigned base=(unsigned)top_line;
    jslex_scan(text,doc.len,base,base+source_rows()-1,span_collect,&base);
}

#ifdef CODE_DUAL_DISPLAY
static void draw_external_strip(uint16_t *pixels, int y, int rows) {
    strip=pixels; strip_y=y; strip_h=rows;
    paint_begin_width(pixels,y,rows,MSP2807_WIDTH);
    for(int i=0;i<MSP2807_WIDTH*rows;i++) pixels[i]=colour.ground;
    draw_row(y/MSP2807_BAND_H);
}

static bool present_external_source(void) {
    uint32_t now[EXT_ROWS], damage=0;
    for(int row=0;row<EXT_ROWS;row++) {
        now[row]=hband_row(row);
        if(!external_valid || now[row]!=external_shown[row]) damage|=1u<<row;
    }
    if(!damage) return true;
    if(!msp2807_present_bands(damage,draw_external_strip)) {
        dual_display=false;
        follow_cursor();
        code_repaint_all();
        return false;
    }
    memcpy(external_shown,now,sizeof now);
    external_valid=true;
    return true;
}

void code_freeze_external(void) {
    if(!dual_display || state!=CODE_RUNNING) return;
    prepare_editor_view();
    if(present_external_source()) ESP_LOGI("code","EXT HOLD");
}

static void draw_input_status(void) {
    paint_ascii(5,4,"PLAYGROUND",colour.accent);
    paint_ascii(155,4,doc.changed||!stored?"UNSAVED":"SAVED",
                doc.changed||!stored?colour.warn:colour.dim);
    paint_fill(0,14,LCD_W,1,colour.rule);

    char position[32];
    unsigned column=1;
    for(size_t at=line_start(doc.cursor);at<doc.cursor;at++)
        column+=!utf8_is_cont(text[at]);
    snprintf(position,sizeof(position),"LINE %u  COL %u  %uB",(unsigned)caret_line+1,column,(unsigned)doc.len);
    paint_ascii(5,22,position,colour.ink);
    if(notice[0]) small_text(5,36,notice,strlen(notice),colour.accent);
    paint_ascii(5,52,ime&&ime_cand_count(ime)>0?"CONVERSION":"CONSOLE",colour.dim);
    draw_console(64,JSC_LINES);
    draw_footer();
}

static void present_input_status(void) {
    strip=board_strip();
    for(strip_y=0;strip_y<LCD_H;strip_y+=STRIP_H) {
        strip_h=LCD_H-strip_y<STRIP_H?LCD_H-strip_y:STRIP_H;
        paint_begin(strip,strip_y,strip_h);
        for(int i=0;i<LCD_W*strip_h;i++) strip[i]=colour.ground;
        draw_input_status();
        ESP_ERROR_CHECK(board_present(strip_y,strip_h,strip));
    }
}
#endif

void code_draw(void) {
    dirty=false;
    prepare_editor_view();
#ifdef CODE_DUAL_DISPLAY
    if(dual_display) {
        if(present_external_source()) {
            present_input_status();
            return;
        }
        prepare_editor_view();
    }
#endif
    strip=board_strip();

    uint32_t now[BAND_COUNT], damage=0;
    now[BAND_HEADER]=hband_header();
    for(int r=0;r<VIEW_ROWS;r++) now[BAND_ROW+r]=hband_row(r);
    now[BAND_CONSOLE]=hband_console();
    now[BAND_FOOTER]=hband_footer();
    if(!shown_valid || ++since_full>=FULL_EVERY) { damage=BAND_ALL; since_full=0; }
    else for(int b=0;b<BAND_COUNT;b++) if(now[b]!=shown[b]) damage|=1u<<b;
    if(!damage) return;

    for(strip_y=0;strip_y<LCD_H;strip_y+=STRIP_H) {
        strip_h=LCD_H-strip_y<STRIP_H?LCD_H-strip_y:STRIP_H;
        uint32_t here=0;
        for(int b=0;b<BAND_COUNT;b++)
            if(BAND_Y0[b]<strip_y+strip_h && BAND_Y1[b]>strip_y) here|=1u<<b;
        if(!(here&damage)) continue;
        paint_begin(strip,strip_y,strip_h);
        for(int i=0;i<LCD_W*strip_h;i++) strip[i]=colour.ground;
        // Every band that touches this strip, not only the damaged ones: the
        // clear above took the whole strip, so a clean band sharing it has to
        // be put back before the strip goes out.
        for(int b=0;b<BAND_COUNT;b++) if(here&(1u<<b)) draw_band(b);
        ESP_ERROR_CHECK(board_present(strip_y,strip_h,strip));
    }
    memcpy(shown,now,sizeof shown);
    shown_valid=true;
}
