/*
 * veda.h - shared definitions for Veda, a minimal presentation tool
 * for X11, drawn with cairo and pango (style inspired by nebu).
 *
 * Slides hold objects (text, images, vector shapes, SVGs) placed at
 * arbitrary positions. Objects that are kept under the same id across
 * two slides morph (position / size / rotation / color) at the slide
 * transition - the difference animates instead of a plain fade.
 *
 * Documents are saved as JSON (.veda). Arabic and other RTL text is
 * shaped and ordered by pango; keyboard input goes through XIM.
 *
 * MIT License.
 */
#ifndef VEDA_H
#define VEDA_H

#define _GNU_SOURCE 1
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xresource.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>
#include <cairo.h>
#include <cairo-xlib.h>
#include <pango/pangocairo.h>

#define APP_NAME    "veda"
#define DOC_EXT     ".veda"
#define DOC_MAGIC   "veda"
#define DOC_VERSION 1

/* ------------------------------------------------------------------ config */

#define SLIDE_W     1280.0    /* default slide size, in slide units        */
#define SLIDE_H     720.0
/*
 * Interface metrics are runtime values, derived from the UI font at the
 * screen resolution (setup_fonts in util.c), like nebu's row_h/bar_h:
 * the interface keeps its proportions on any display. The initial values
 * apply to headless mode (--render, --selftest).
 */
extern double bar_h;          /* top bar / bottom bar height: row_h + pad  */
extern double pad;            /* round(line_h / 4)                         */
extern double line_h;         /* ascent + descent of the interface font    */
extern double char_w;         /* its digit width                           */
extern double ui_row_h;       /* line_h + pad: one row of a list           */
extern double lw;             /* max(1, round(dpi / 96)): every hairline   */
extern double ui_scale;       /* C-x C-= / C-x C--, 1 = DejaVu Sans Mono 8 */
/*
 * Screen-space tolerances also follow the interface font: a handle stays
 * grabbable and a snap stays close on a 4K panel at Xft.dpi 220, where the
 * same 6 device pixels would be a quarter of their size on a laptop.
 */
#define SNAP_TOL    (bar_h * 0.3)   /* snap distance, in screen pixels      */
#define HANDLE_PX   (bar_h * 0.3)   /* side of a selection handle, same rule*/
#define MORPH_DUR   0.6       /* transition time, seconds                  */
#define UNDO_MAX    64
#define MAX_MONS    8

/* handle indexes: 0..3 corners TL TR BR BL, 4..7 edges T R B L, 8 rotate */
#define N_HANDLES   9
#define H_ROTATE    8

/* ------------------------------------------------------------------ color  */

typedef struct { double r, g, b, a; } Color;

#define RGB(hex) (Color){ ((((hex)>>16)&0xff)/255.0), \
                          ((((hex)>>8)&0xff)/255.0), \
                          (((hex)&0xff)/255.0), 1 }
#define RGBA(hex,a) (Color){ ((((hex)>>16)&0xff)/255.0), \
                             ((((hex)>>8)&0xff)/255.0), \
                             (((hex)&0xff)/255.0), (a) }

/* the palette of nebu, pinsel, xfiles, netglobe and ~/.Xresources
   (see INTERFACE.md): black, white ink, #66ccff */
extern const Color c_bg;       /* 0x000000 every background       */
extern const Color c_bg2;      /* 0x101010 a header row, never a bar */
extern const Color c_hdr_sel;  /* 0x0f2a38 current row, chip backing */
extern const Color c_region;   /* 0x245a75 an active text region  */
extern const Color c_fg;       /* 0xffffff ink                    */
extern const Color c_text;     /* 0xe6e6e6 body text              */
extern const Color c_dim;      /* 0x7a7a7a dimmed                 */
extern const Color c_grid;     /* 0x1c1c1c hairlines              */
extern const Color c_frame;    /* slide frames: visible on black   */
extern const Color c_accent;   /* 0x66ccff selection, handles     */
extern const Color c_sel;      /* accent @ 0.16 selection fill    */
extern const Color c_warn;     /* 0xffff66 distances, prompts     */
extern const Color c_err;      /* 0xff6666 errors                 */
extern const Color c_ok;       /* 0x66ff66 done                   */
extern const Color c_master;   /* 0xcc66ff master slide (c_magenta) */
extern const Color c_guide;    /* guide lines while dragging: c_warn */
extern const Color c_slide;    /* 0xffffff slide background       */

/* ------------------------------------------------------------------- types */

typedef enum {
  OBJ_TEXT = 0,   /* text, laid out in the box, pango bidi/RTL        */
  OBJ_IMAGE = 1,  /* bitmap via gdk-pixbuf, scaled to the box         */
  OBJ_SHAPE = 2,  /* vector shape, see ShapeKind                      */
  OBJ_SVG = 3     /* vector svg via librsvg, scales with the box      */
} ObjType;

typedef enum {
  SHAPE_RECT = 0,   /* rectangle, box fill/stroke                     */
  SHAPE_ELLIPSE = 1,/* ellipse in the box                             */
  SHAPE_LINE = 2,   /* corner to corner of the box, see line_up       */
  SHAPE_ARROW = 3,  /* like line but with an arrow head at x2,y2      */
  SHAPE_RRECT = 4,  /* rounded rectangle                              */
  SHAPE_TRI = 5,    /* triangle, apex top center                      */
  SHAPE_STAR = 6    /* five point star in the box                     */
} ShapeKind;

typedef enum {
  ALIGN_LEFT = 0, ALIGN_CENTER = 1, ALIGN_RIGHT = 2
} Align;

typedef enum {
  TOOL_SELECT = 0, TOOL_TEXT, TOOL_RECT, TOOL_RRECT, TOOL_ELLIPSE,
  TOOL_LINE, TOOL_ARROW, TOOL_TRI, TOOL_STAR, TOOL_IMAGE, TOOL_SVG
} Tool;

typedef enum {
  DRAG_NONE = 0, DRAG_MOVE, DRAG_RESIZE, DRAG_ROTATE, DRAG_CREATE, DRAG_PAN,
  DRAG_THUMB,         /* dragging a thumbnail in the panel list        */
  DRAG_TEXTSEL        /* left drag inside edited text selects it        */
} Drag;

typedef enum { MODE_EDIT = 0, MODE_PRESENT = 1 } Mode;

/* window ids; modules pass sets of them to redraw() */
enum { W_EDIT = 0, W_PANEL = 1, W_PRES = 2, W_PRESENTER = 3, W_TOOLS = 4 };

/* prompt recipients: who gets the accepted value */
enum { ACT_NONE = 0, ACT_EDITOR = 1, ACT_PANEL = 2, ACT_PRESENT = 3 };

/* ------------------------------------------------------------------ object */

typedef struct Obj {
  char  id[33];        /* uuid hex; morph matches objects across slides */
  ObjType type;
  ShapeKind shape;     /* OBJ_SHAPE                                     */
  double x, y, w, h;   /* slide units; rotation is around the center    */
  double rot;          /* radians                                       */
  int    line_up;      /* line/arrow: 0 = TL->BR, 1 = BL->TR            */

  char  *text;         /* OBJ_TEXT content, UTF-8                       */
  char  *font;         /* pango description e.g. "Sans 32"              */
  Align  align;
  int    rtl;          /* base paragraph direction RTL (Arabic etc.)    */

  /*
   * A shape draws a fill and an outline, each with its own colour: an
   * ellipse can be a transparent wash with a hard opaque edge, because
   * the fill carries its own alpha (fa). r,g,b,a is the ink - the colour
   * of a text, the outline of a shape - and a is the alpha of the whole
   * object, so the effective fill alpha is fa * a.
   */
  double r, g, b, a;   /* ink colour, 0..1                              */
  double fr, fg, fb;   /* shape fill colour, 0..1                       */
  double fa;           /* shape fill alpha, 0..1; 0 = outline only      */
  double stroke_w;     /* shape outline width, slide units              */

  char  *path;         /* OBJ_IMAGE / OBJ_SVG file path                 */
} Obj;

/* ------------------------------------------------------------------- slide */

typedef struct Slide {
  char   id[33];
  Obj  **objs;
  int    n, cap;
  double bg[3];        /* background, 0..1                              */
  int    has_bg;       /* 0 = use default white                         */
} Slide;

/* ---------------------------------------------------------------- document */

typedef struct Doc {
  double  w, h;        /* slide size, units                             */
  double  duration;    /* talk length in seconds, 0 = off                 */
  Slide **slides;
  int     n, cap;
  Slide  *master;      /* default slide, drawn under every slide        */
  char    path[PATH_MAX];
  int     dirty;
} Doc;

/* ------------------------------------------------------------------ system */

typedef struct { int x, y, w, h; } Monitor;

/* --------------------------------------------------------------------- app */

typedef struct App {
  /* core X (set by main.c; NULL while --render/--selftest) */
  Display     *dpy;
  int          scr;
  Window       win_edit, win_panel, win_tools;
  Window       win_pres, win_presenter;
  int          tools_w, tools_h;   /* tools window client size       */
  int          tools_hover;        /* hovered cell, -1 = none        */
  XIM          xim;
  XIC          xic;
  Atom         wm_delete;
  Window       focus;         /* the window of ours with the keyboard  */
  PangoFontMap    *fontmap;
  PangoContext    *pctx;      /* for UI text (draw_text) */
  PangoFontDescription *ui_font;
  double        dpi;
  int           screen_w, screen_h;   /* current editor window size  */
  int           panel_w, panel_h;
  int           dirty;        /* bitmask of windows to redraw        */

  /* document */
  Doc   doc;
  int   cur;                  /* current slide index                 */
  int   edit_master;          /* editor edits the master slide       */
  int   quit_armed;           /* quit needs a 2nd press when dirty   */
  int   new_armed;            /* so does a new presentation          */

  /* editor view */
  Tool  tool;
  int   sel;                  /* index in current objs, or -1        */
  Drag  drag;
  int   handle;               /* resize handle being dragged         */
  double grabx, graby;        /* drag start, slide units             */
  double orig[5];             /* obj x y w h rot at drag start       */
  int   view_fit;             /* fit slide to window                 */
  double zoom;                /* used when !view_fit                 */
  double panx, pany;          /* slide units shown at top-left       */
  /* smart guides, filled during DRAG_MOVE / DRAG_RESIZE */
  int   n_gx, n_gy;
  double gx[6], gy[6];        /* snap lines, slide units             */
  int   has_dist;
  double dist[4];             /* gap left/right/top/bottom, units;   */
  double dist_ids[4];         /* -1 = slide edge, else obj index     */
  /* inline text editing */
  int   editing;
  int   help;                 /* the help pane of the editor, 0 closed   */
  double help_scroll;         /* its offset, px                          */
  int   caret;                /* byte index into obj->text               */
  int   sel_anchor;           /* other end of the selection, -1 = none   */
  /* panel */
  int   thumb_drag;           /* DRAG_THUMB active                   */
  int   thumb_from, thumb_to; /* reorder indexes                     */
  double thumb_y;             /* pointer y in panel coords           */

  /* prompt (bottom bar of the window that opened it) */
  int   prompt_on;
  int   prompt_actor;         /* ACT_EDITOR / ACT_PANEL / ...        */
  char  prompt_label[64];
  char  prompt_buf[1024];
  int   prompt_sel;           /* cursor byte offset in prompt_buf    */
  int   prompt_win;           /* W_EDIT / W_PANEL: shows completions */
  int   prompt_complete;      /* CMP_NONE / CMP_FILES / CMP_COMMANDS */

  /* status message */
  char  message[512];
  Color msg_color;
  double msg_time;

  /* clipboard / undo */
  Obj  *clip;                 /* deep copy, owned                    */
  char *undos[UNDO_MAX];      /* full document json snapshots        */
  int   undos_n;

  /* presentation */
  Mode  mode;
  Monitor mons[MAX_MONS];
  int   n_mons;
  int   pres_mon;             /* monitor index, projection screen    */
  int   presenter_mon;        /* monitor index, presenter screen     */
  int   pres_index;           /* slide being shown                   */
  double pres_start;          /* clock origin (monotonic seconds)    */
  double duration;            /* talk length in seconds, 0 = off      */

  /* PRIMARY selection (X11 "sel" clipboard) */
  Window sel_owner;           /* who owns PRIMARY, ours = local copy  */
  char  *sel_text;            /* our served selection text            */
  int    sel_xfer;            /* an answer to someone is pending      */
  int    sel_len;             /* -1 = no/empty PRIMARY, else >= 0     */
  char   sel_buf[4096];       /* reply to a request, past NUL         */
  int    paste_pend;          /* middle click waits for a reply       */
  double paste_mx, paste_my;  /* middle button press, window pixels   */
  double trans_t0;            /* transition start; <=0 = none        */
  Slide *trans_from;          /* deep copy of the outgoing slide     */
  int   pres_black;           /* blank projection (key b)            */
  cairo_surface_t *prev_cur, *prev_next;  /* presenter caches        */
  int   presenter_win_plain;  /* 1 = presenter on same monitor       */
} App;

extern App app;

void redraw(int win);             /* set dirty bit; loop flushes     */
void redraw_one(int win);         /* the same, without the pair      */
double now_s(void);               /* CLOCK_MONOTONIC seconds         */

/* ------------------------------------------------------------- util.c */

/*
 * Back buffers. Nothing is painted onto a window directly: a module draws
 * into a buffer the size of its window, and buf_end() puts the finished
 * image on the screen with a single blit. That is what keeps a repaint -
 * a hover, a caret blink, one frame of a morph - from being seen as a
 * flash of half-drawn window. One buffer per window, named by the slot.
 */
enum { WB_EDIT, WB_PANEL, WB_TOOLS, WB_PRES, WB_PRESENTER, WB_N };

cairo_t *buf_begin(App *a, Window win, int slot, int w, int h);
void     buf_end(App *a, int slot);
void     buf_free(int slot);        /* the window died or changed size  */

void set_color(cairo_t *cr, const Color *c);
void fill_rect(cairo_t *cr, double x, double y, double w, double h,
               const Color *c);
void outline(cairo_t *cr, double x, double y, double w, double h,
             double lw, const Color *c, int dashed);
/* one-line UI text; returns advance width */
double draw_text(cairo_t *cr, const char *s, double x, double y, double w,
                 int align, const Color *c);
double text_w(cairo_t *cr, const char *s);
void   setup_fonts(App *a);           /* fontmap, pctx, ui_font      */
double dpi_from_xrm(Display *dpy);    /* Xft.dpi or 96               */

void msg(App *a, const Color *c, const char *fmt, ...)
     __attribute__((format(printf, 3, 4)));

/*
 * The frame of a window (INTERFACE.md section 3): a top bar with the app
 * chip and a c_accent rule (white when the window has no focus), and a
 * bottom bar that is the echo area and the minibuffer.
 */
double chip(cairo_t *cr, const char *s, double x, double y, double h,
            const Color *fg, const Color *bg);
void top_bar_draw(App *a, cairo_t *cr, Window win, double w,
                  const char *thing, int dirty, const char *detail,
                  const Color *detail_c, const char *right);
/* which: W_EDIT / W_PANEL; state may be NULL; right is drawn dim */
void bottom_bar_draw(App *a, cairo_t *cr, int which, double y, double w,
                     const char *state, const Color *state_c,
                     const char *right);
/* the completions above the bottom bar of the window the prompt is in */
void completions_draw(App *a, cairo_t *cr, int which, double bottom,
                      double w);
/* a section heading: dim label, c_grid rule to x + w */
void heading(cairo_t *cr, const char *s, double x, double y, double w);

/* completion kinds of the minibuffer */
enum { CMP_NONE = 0, CMP_FILES = 1, CMP_COMMANDS = 2, CMP_ISEARCH = 3 };
void prompt_begin(App *a, int actor, const char *label, const char *init);
/* returns 0 not ours, 1 consumed, 2 accepted (value in prompt_buf),
   3 canceled */
int  prompt_key(App *a, XKeyEvent *e);
void prompt_refresh(App *a);          /* the candidates follow the text  */

/* the kill ring (16 entries, emacs's): see util.c                    */
void kill_command_begin(void);      /* a command starts: kill/yank boundary */
void kill_push(const char *s, size_t n, int dir); /* dir <0 prepends     */
void kill_set(const char *s, size_t n);           /* kill_push(s, n, 1)  */
int  kill_empty(void);
const char *kill_get(void);         /* the newest kill, "" when none        */
const char *kill_yank(void);        /* C-y: the newest, marks a yank        */
const char *kill_yank_pop(void);    /* M-y: the next older; NULL: no yank   */
int  kill_ring_size(void);
/* utf-8 steps and words, for the text keys of the editor and prompt   */
int  u8_prev(const char *s, int i);
int  u8_next(const char *s, int i);
int  word_fwd(const char *s, int i);
int  word_back(const char *s, int i);

/* XIM text input: utf8 bytes in buf, keysym in ks; return len or -1   */
int  im_lookup(App *a, XKeyEvent *e, char *buf, int n, KeySym *ks);

/* tiny allocator-ish helpers (exit on OOM) */
void  *xmalloc(size_t n);
void  *xrealloc(void *p, size_t n);
char  *xstrdup(const char *s);
char  *xstrndup(const char *s, size_t n);
int   hex_rgb(const char *s, double out[3]);   /* "#rrggbb" -> 0..1 */
char *expand_home(const char *path);           /* heap, "~" etc.    */

/* ------------------------------------------------------------ model.c */

void   new_id(char out[33]);
Obj   *obj_new(ObjType t);              /* sane defaults               */
Obj   *obj_copy(const Obj *o, int keep_id);
void   obj_free(Obj *o);
Slide *slide_new(void);
void   slide_free(Slide *s);
void   slide_add(Slide *s, Obj *o, int at);      /* at -1 = append     */
Obj   *slide_del(Slide *s, int i);               /* detach, not freed  */
Obj   *slide_find_id(Slide *s, const char *id);

void  doc_init(Doc *d);
/* txt + add at byte offset caret -> newly allocated text, caret out.
   0 and a NULL *out mean out of memory. */
int   increase_text(const char *txt, int caret, const char *add, char **out);
void  doc_reset(Doc *d);                 /* clear; one empty slide     */
void  doc_free(Doc *d);
char *doc_to_json(Doc *d);               /* heap string                */
int   doc_from_json(Doc *d, const char *json);   /* 0 ok, else -1      */
int   doc_save(Doc *d, const char *path);        /* atomic; 0 ok       */
int   doc_open(Doc *d, const char *path);
const char *model_err(void);
char *doc_resolve(Doc *d, const char *path);     /* heap; rel to doc   */
/* svg intrinsic size: own tiny parse of width/height/viewBox; 0 ok    */
int   svg_natural_size(const char *path, double *w, double *h);
int   image_natural_size(const char *path, double *w, double *h);

void  undo_push(App *a);                 /* snapshot current doc       */
int   undo_undo(App *a);                 /* restore; 1 when undone     */

/* geometry, slide units (rotated box) */
void  obj_bbox(Obj *o, double out[4]);                  /* x0 y0 x1 y1 */
void  obj_ink_bbox(Obj *o, double out[4]);    /* the ink of text, the box
                                                 of everything else       */
void  obj_wpt(const Obj *o, double lx, double ly,
              double *wx, double *wy);        /* box point -> slide       */
void  obj_handle_pts(const Obj *o, double pts[N_HANDLES][2]);
int   obj_hit_ex(const Obj *o, double x, double y, double slop);
#define obj_hit(o,x,y) obj_hit_ex(o,x,y,4.0)

/* ----------------------------------------------------------- render.c */

/*
 * Object rendering. All coordinates are slide units: the caller sets
 * the cairo matrix first (e.g. cairo_scale for the zoom level). Font
 * sizes in obj->font are slide units and scale with the matrix.
 */
void        render_obj(cairo_t *cr, App *a, Obj *o,
                       const char *text_override, double alpha_mul);
PangoLayout *obj_layout(cairo_t *cr, Obj *o, const char *text);
/* nebu's monospaced face: status bars, prompts and indicator chips */
double draw_text_mono(cairo_t *cr, const char *s, double x, double y,
                      double w, int align, const Color *c);
double text_w_mono(cairo_t *cr, const char *s);
void        obj_path(cairo_t *cr, Obj *o);     /* shape path, no paint */
/* morph: draw from->to at t (0..1); NULL side = pure fade             */
void        render_obj_morph(cairo_t *cr, App *a, Obj *from, Obj *to,
                             double t);
/* whole slide: background, master objects, own objects; fits w x h    */
void        render_slide(App *a, Slide *s, cairo_t *cr, double w, double h);
/* morphed transition frame: outgoing copy vs incoming slide, t eased  */
void        render_slide_morph(App *a, Slide *from, Slide *to,
                               double t, cairo_t *cr, double w, double h);
cairo_surface_t *render_thumb(App *a, Slide *s, int w, int h);
void        render_flush_images(void);       /* after open/new doc     */
/*
 * Objects whose file could not be read: the interface marks them with a
 * placeholder, a script needs the names, so render_missing() reports how many
 * objects failed since it was last called and copies up to `max` of the file
 * names into paths[] (each PATH_MAX bytes, "" when there are fewer).
 */
int         render_missing(char paths[][PATH_MAX], int max);

/* ----------------------------------------------------------- icons.c */

typedef enum {
  IC_SEL = 0, IC_TXT, IC_RECT, IC_RRECT, IC_ELL, IC_LINE, IC_ARROW,
  IC_TRI, IC_STAR, IC_IMG, IC_SVG, IC_DUP, IC_DEL, IC_FR, IC_BK,
  IC_FONT, IC_SIZE, IC_CLR, IC_DIR, IC_FIT,
  IC_ALN_L, IC_ALN_C, IC_ALN_R, IC_NOFILL, IC_STROKE,
  IC_VEDA,                    /* the window icon: a slide on a stand */
  IC_N
} IconId;

/* neon SVG icon rendered at px x px, transparent, tinted by col; the
   result stays owned by the cache, do not destroy it (icons.c) */
cairo_surface_t *icon_surface(int id, int px, const Color *col);

/* ---------------------------------------------------------- editor.c */

void editor_draw(App *a);
void editor_button(App *a, XButtonEvent *e, int press);
void editor_motion(App *a, XMotionEvent *e);
void editor_key(App *a, XKeyEvent *e);  /* typing into a text object  */
/* the commands of the canvas and of the text being typed (keys.c)    */
enum {
  EC_MORPH = 1, EC_NEXT_OBJ, EC_PREV_OBJ, EC_NUDGE_L, EC_NUDGE_R,
  EC_NUDGE_U, EC_NUDGE_D, EC_SIZE_UP, EC_SIZE_DOWN, EC_FLIP_LINE,
  EC_KILL_OBJ, EC_COPY_OBJ, EC_YANK_OBJ, EC_EDIT_TEXT, EC_DESELECT,
  EC_TALK_LENGTH,
  ET_FWD_CHAR, ET_BACK_CHAR, ET_NEXT_LINE, ET_PREV_LINE, ET_FWD_WORD,
  ET_BACK_WORD, ET_BOL, ET_EOL, ET_BOT, ET_EOT, ET_DEL_CHAR, ET_BACK_DEL,
  ET_KILL_WORD, ET_BACK_KILL_WORD, ET_KILL_LINE, ET_KILL_REGION,
  ET_COPY_REGION, ET_YANK, ET_YANK_POP, ET_SET_MARK, ET_MARK_ALL, ET_NEWLINE,
  ET_FINISH, ET_QUIT
};
void editor_cmd(App *a, int op, int arg);
/* C-s / C-r: incremental search of the text of the slides (editor.c)  */
void editor_isearch_begin(App *a, int dir);  /* opens the minibuffer   */
void editor_isearch_update(App *a);          /* the string was edited  */
void editor_isearch_next(App *a, int dir);   /* C-s / C-r again        */
void editor_isearch_done(App *a, int keep);  /* RET: 1, C-g: 0         */
void editor_tool(App *a, int tool, int arg);
const char *editor_tool_name(int tool);
double editor_help_w(App *a);         /* width of the help pane, 0 shut */
void editor_paste_primary(App *a);    /* middle click; main.c calls it */
void primary_request(App *a);         /* ask the PRIMARY owner for text*/
void editor_prompt_accept(App *a, const char *val);
/* commands shared with the tools window (values >= 100 so they cannot
   collide with Tool ids); each one marks what it changed as dirty */
enum { ACT_IMG = 100, ACT_SVG, ACT_DUP, ACT_DEL, ACT_FR, ACT_BK,
       ACT_FONT, ACT_SIZE, ACT_CLR, ACT_DIR, ACT_FIT,
       ACT_ALN_L, ACT_ALN_C, ACT_ALN_R, ACT_NOFILL, ACT_STROKE };
void editor_action(App *a, int act);
Obj  *editor_sel(App *a);                    /* selected obj or NULL   */
Slide *editor_slide(App *a);                 /* slide being edited     */
/* what the pickers do with a chosen value: the selection when there is
   one and it can take it, else the defaults for the next object */
void  editor_apply_font_family(App *a, const char *family);
void  editor_apply_font_size(App *a, double pt);
void  editor_apply_colour(App *a, const char *hex);   /* "rrggbb"      */
/* current values, for what the picker has to highlight */
void  editor_current_font(App *a, char *family, int n, double *pt);
void  editor_current_colour(App *a, char *hex, int n);
/* the free-text prompts, kept for an exact value; the pickers call them */
void  editor_ask_font(App *a);
void  editor_ask_size(App *a);
void  editor_ask_colour(App *a);
/* alignment of the selected text: ALIGN_LEFT / CENTER / RIGHT          */
void  editor_set_align(App *a, int align);
/* the selected shape: no fill / fill, and the outline width            */
void  editor_toggle_fill(App *a);
void  editor_ask_stroke(App *a);
/* current morph time (0 when in edit mode): used for previews */
double editor_effective_zoom(App *a);

/* ---------------------------------------------------------- picker.c */

/*
 * The font and the colour are chosen in a small panel that floats over
 * the editor canvas: a colour grid with the document's own palette plus a
 * free hex entry, and a scrollable family list that shows every name in
 * its own typeface. Only one is up at a time, and it takes the keyboard
 * and the mouse while it is there.
 */
enum { PICK_NONE = 0, PICK_COLOR = 1, PICK_FONT = 2 };

void picker_open(App *a, int which);      /* PICK_COLOR / PICK_FONT    */
void picker_close(App *a);
int  picker_shown(void);                  /* PICK_NONE when nothing    */
void picker_draw(App *a, cairo_t *cr, int w, int h);   /* last of all  */
/* 1 = the event belonged to the panel */
int  picker_button(App *a, XButtonEvent *e, int press);
void picker_motion(App *a, XMotionEvent *e);           /* hover        */
int  picker_key(App *a, XKeyEvent *e);

/* ----------------------------------------------------------- panel.c */
void panel_draw(App *a);
void panel_button(App *a, XButtonEvent *e, int press);
void panel_motion(App *a, XMotionEvent *e);

void panel_prompt_accept(App *a, const char *val);
enum { PC_NEXT = 1, PC_PREV, PC_FIRST, PC_LAST, PC_ADD, PC_DEL, PC_DUP,
       PC_UP, PC_DOWN, PC_MASTER, PC_QUIT };
void panel_cmd(App *a, int op, int arg);
void panel_show_cur(App *a);                 /* scroll to a->cur       */

/* ----------------------------------------------------------- tools.c */

void tools_draw(App *a);
void tools_button(App *a, XButtonEvent *e, int press);
void tools_motion(App *a, XMotionEvent *e);
/* natural window size for buttons of `cell` px (initial geometry) */
void tools_size(int cell, int *w, int *h);

/* --------------------------------------------------------- present.c */

void present_monitors(App *a);               /* via XRandR             */
void present_enter(App *a, int slide_idx);   /* map pres windows       */
void present_exit(App *a);
void present_draw(App *a, int which);        /* W_PRES / W_PRESENTER   */
void present_key(App *a, XKeyEvent *e, int which);
void present_button(App *a, XButtonEvent *e, int which);
void present_tick(App *a, double now);       /* advance anims, expose  */
void present_next(App *a, int dir);          /* morph to slide +- dir  */

/* ------------------------------------------------------------ main.c */

void app_new_doc(App *a);                    /* reset + flush caches   */
int  app_open_path(App *a, const char *path);
int  app_save(App *a, const char *path_or_null);
void app_quit(App *a);                       /* honors quit_armed      */
int  app_focus(Window win);        /* keyboard for win; 0 = it was refused */
/* the prompts main.c answers itself */
enum { MP_NONE = 0, MP_SAVEAS = 1, MP_OPEN = 2, MP_COMMAND = 3,
       MP_DESCRIBE = 4, MP_ISEARCH = 5 };
void app_ask(App *a, int which, const char *label, const char *init,
             int complete);
void app_undo(App *a);
void app_new_cmd(App *a);                    /* asks again when dirty  */
void app_text_scale(App *a, double f);       /* 0 = reset              */

/* ------------------------------------------------------------ keys.c */

/*
 * The keys are emacs's (INTERFACE.md section 5): a table of key
 * sequences and a table of named commands, M-x runs any of them, C-h k
 * and C-h f describe them and the help pane lists them.
 */
enum { CX_CANVAS = 1, CX_TEXT = 2, CX_PANEL = 4, CX_ALL = 7 };
/* a key event in emacs notation ("C-x", "M-<", "S-<left>"); 0 for a
   modifier alone */
int  key_name(XKeyEvent *e, char *out, size_t n);
extern int keys_shift;     /* the key had an S- no entry asked for: extend */
void keys_press(App *a, XKeyEvent *e, Window win);
int  keys_run(App *a, const char *name);   /* 0: no such command     */
void keys_describe_fn(App *a, const char *name);
const char *keys_pending(void);            /* "C-x" while one waits   */
int  keys_describing(void);
/* the keys of a command, "C-x C-s, C-z"; ctx 0 = every context      */
void keys_for(const char *cmd, int ctx, char *out, size_t n);
const char *keys_lookup(const char *seq, int ctx);  /* command or NULL */
int  keys_is_prefix(const char *seq, int ctx);
int  cmd_count(void);
int  keys_selfcheck(void);         /* keys naming no command; 0 = good */
const char *cmd_name(int i);
const char *cmd_doc(const char *name);
void help_draw(App *a, cairo_t *cr, double x, double y, double w, double h);
void help_scroll_by(App *a, double dy);

#endif /* VEDA_H */
