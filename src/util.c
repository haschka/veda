/*
 * util.c - palette, drawing helpers, fonts, the top and bottom bars, the
 * minibuffer with its completions,
 * XIM text input and tiny allocator helpers for Veda (style after nebu).
 *
 * MIT License.
 */

#include "veda.h"

#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>

/* ------------------------------------------------------------------ colors */

/*
 * Same values as veda.h's RGB()/RGBA(); kept as correctly parenthesized
 * literals so the palette below stays a compile-time constant.
 */
#define PAL(hex)    { (((hex)>>16)&0xff)/255.0, (((hex)>>8)&0xff)/255.0, \
                      ((hex)&0xff)/255.0, 1 }
#define PALA(hex,a) { (((hex)>>16)&0xff)/255.0, (((hex)>>8)&0xff)/255.0, \
                      ((hex)&0xff)/255.0, (a) }

/* the palette of nebu, pinsel, xfiles, netglobe and ~/.Xresources:
   black, white ink, #66ccff (INTERFACE.md section 1) */
const Color
  c_bg      = PAL(0x000000),
  c_bg2     = PAL(0x101010),
  c_hdr_sel = PAL(0x0f2a38),
  c_region  = PAL(0x245a75),
  c_fg      = PAL(0xffffff),
  c_text    = PAL(0xe6e6e6),
  c_dim     = PAL(0x7a7a7a),
  c_grid    = PAL(0x1c1c1c),
  c_frame   = PAL(0x7a7a7a),
  c_accent  = PAL(0x66ccff),
  c_sel     = PALA(0x66ccff, 0.16),
  c_warn    = PAL(0xffff66),
  c_err     = PAL(0xff6666),
  c_ok      = PAL(0x66ff66),
  c_master  = PAL(0xcc66ff),
  c_guide   = PAL(0xffff66),
  c_slide   = PAL(0x000000);     /* dark deck: white ink on black      */

/* ------------------------------------------------------------ ui metrics */

/*
 * Resolution-independent interface metrics, nebu's: the interface font
 * (DejaVu Sans Mono 8) is laid out at the screen resolution (Xft.dpi) and
 * everything else is derived from its line height. setup_fonts()
 * recomputes them; the initial values only serve headless mode (--render,
 * --selftest).
 */
double line_h = 13;    /* ascent + descent of the interface font  */
double char_w = 7;     /* its digit width                         */
double pad    = 3;     /* round(line_h / 4)                       */
double ui_row_h = 16;  /* line_h + pad: one row of a list         */
double bar_h  = 19;    /* row_h + pad: the top and bottom bars    */
double lw     = 1;     /* max(1, round(dpi / 96))                 */
double ui_scale = 1;   /* C-x C-= and C-x C-- */

/* ---------------------------------------------------------------- buffers */

/*
 * One back buffer per window. A window that is painted directly shows every
 * primitive the moment cairo draws it - the background, then the slide, then
 * the chrome, one after the other - which is a flash for a caret blink and a
 * tear for a morph frame. So the modules draw into an image surface and only
 * the finished picture reaches the screen, in one blit. A buffer belongs to
 * the window it was made for, and a window that changes size keeps its
 * picture: throwing it away shows black for a frame on every ConfigureNotify,
 * which is a resize flickering. Nothing is blitted before it was drawn.
 */
typedef struct {
  Window win;
  int w, h;
  cairo_surface_t *img;    /* what the modules draw into   */
  cairo_surface_t *xlib;   /* the window, for the blit     */
} Buf;

static Buf bufs[WB_N];

static void
buf_drop(Buf *b)
{
  if (b->img) {
    cairo_surface_flush(b->img);
    cairo_surface_destroy(b->img);
  }
  if (b->xlib) {
    cairo_surface_flush(b->xlib);
    cairo_surface_destroy(b->xlib);
  }
  b->img = b->xlib = NULL;
  b->win = 0;
  b->w = b->h = 0;
}

void
buf_free(int slot)
{
  if (slot >= 0 && slot < WB_N) buf_drop(&bufs[slot]);
}

cairo_t *
buf_begin(App *a, Window win, int slot, int w, int h)
{
  Buf *b = &bufs[slot];
  Window old_win = b->win;

  if (!a->dpy || !win || w < 1 || h < 1) return NULL;
  if (b->win != win || b->w != w || b->h != h) {
    cairo_surface_t *old = b->img;
    cairo_t *nc;

    if (b->xlib) {                   /* the window itself is still there,
                                        only its size moved: rewrap it     */
      if (old_win == win) cairo_xlib_surface_set_size(b->xlib, w, h);
      else {
        cairo_surface_flush(b->xlib);
        cairo_surface_destroy(b->xlib);
        b->xlib = NULL;
      }
    }
    b->win = win;
    b->w = w;
    b->h = h;
    b->img = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
    if (cairo_surface_status(b->img) != CAIRO_STATUS_SUCCESS) {
      buf_drop(b);
      if (old) cairo_surface_destroy(old);
      return NULL;
    }
    /*
     * And carry the picture across: a fresh image surface is undefined
     * memory, so a buffer of a new size would show black for the frame it
     * takes to repaint - on every ConfigureNotify, which is a live resize
     * flickering. Where the window has grown there is nothing to keep and
     * black is what the window will get anyway.
     */
    nc = cairo_create(b->img);
    cairo_set_operator(nc, CAIRO_OPERATOR_SOURCE);
    if (old) {
      cairo_surface_flush(old);
      cairo_set_source_surface(nc, old, 0, 0);
    } else
      cairo_set_source_rgb(nc, 0, 0, 0);
    cairo_paint(nc);
    cairo_destroy(nc);
    if (old) cairo_surface_destroy(old);
  }
  return cairo_create(b->img);
}

void
buf_end(App *a, int slot)
{
  Buf *b = &bufs[slot];
  XWindowAttributes wa;
  cairo_t *cr;

  if (!a->dpy || !b->img || !b->win) return;
  cairo_surface_flush(b->img);
  if (!b->xlib) {
    if (!XGetWindowAttributes(a->dpy, b->win, &wa)) return;
    b->xlib = cairo_xlib_surface_create(a->dpy, b->win, wa.visual, b->w, b->h);
    if (cairo_surface_status(b->xlib) != CAIRO_STATUS_SUCCESS) {
      cairo_surface_destroy(b->xlib);
      b->xlib = NULL;
      return;
    }
  }
  cr = cairo_create(b->xlib);
  cairo_set_source_surface(cr, b->img, 0, 0);
  cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_NEAREST);
  cairo_paint(cr);
  cairo_destroy(cr);
  cairo_surface_flush(b->xlib);    /* into libX11's buffer; the event loop
                                      flushes the windows of one round as
                                      one request, then waits           */
}


/* ------------------------------------------------------------------- utf-8 */

/*
 * Length of s in bytes when it is valid UTF-8, else the length of the
 * longest valid prefix: we never feed pango half a character. No glib.
 */
static size_t
utf8_len(const char *s)
{
  const unsigned char *p = (const unsigned char *)s, *e = p + strlen(s);
  while(p < e) {
    int k = *p < 0x80 ? 1 : *p >= 0xc2 && *p <= 0xdf ? 2
          : *p >= 0xe0 && *p <= 0xef ? 3 : *p >= 0xf0 && *p <= 0xf4 ? 4 : 0;
    if(!k || e - p < k) return (size_t)(p - (const unsigned char *)s);
    if((*p == 0xe0 && p[1] < 0xa0) || (*p == 0xed && p[1] >= 0xa0) ||
       (*p == 0xf0 && p[1] < 0x90) || (*p == 0xf4 && p[1] >= 0x90))
      return (size_t)(p - (const unsigned char *)s);
    for(int i = 1; i < k; i++)
      if((p[i] & 0xc0) != 0x80) return (size_t)(p - (const unsigned char *)s);
    p += k;
  }
  return (size_t)(p - (const unsigned char *)s);
}

/* first byte index in s at or after i, strlen(s) when i is past the end */
static int
utf8_next(const char *s, int i)
{
  int n = (int)strlen(s);
  if(i < 0) return 0;
  if(i >= n) return n;
  while(i + 1 < n && (s[i + 1] & 0xc0) == 0x80) i++;
  return i + 1;
}

/* the character boundary at or before i: start of the char preceding i */
static int
utf8_prev(const char *s, int i)
{
  int n = (int)strlen(s);
  if(i > n) i = n;
  if(i > 0) {
    i--;
    while(i > 0 && (s[i] & 0xc0) == 0x80) i--;
  }
  return i;
}

/* --------------------------------------------------------------- drawing */

void
set_color(cairo_t *cr, const Color *c)
{
  cairo_set_source_rgba(cr, c->r, c->g, c->b, c->a);
}

void
fill_rect(cairo_t *cr, double x, double y, double w, double h, const Color *c)
{
  set_color(cr, c);
  cairo_rectangle(cr, x, y, w, h);
  cairo_fill(cr);
}

void
outline(cairo_t *cr, double x, double y, double w, double h,
        double lw, const Color *c, int dashed)
{
  double d = lw * 3;
  set_color(cr, c);
  cairo_set_line_width(cr, lw);
  cairo_set_dash(cr, &d, dashed ? 1 : 0, 0);
  cairo_rectangle(cr, x + lw / 2, y + lw / 2, w - lw, h - lw);
  cairo_stroke(cr);
  cairo_set_dash(cr, NULL, 0, 0);
}

/*
 * The one UI layout, created from app.pctx on first use and kept until
 * exit (pango layouts are freed with g_object_unref; this file uses no
 * glib, and util has no teardown). Recreated when setup_fonts() swaps
 * the context. Every caller sets text, width and alignment before use.
 */
static PangoLayout *ui_layout;
static PangoContext *ui_ctx;

static PangoLayout *
ui_layout_get(cairo_t *cr)
{
  if(!ui_layout || ui_ctx != app.pctx) {
    if (ui_layout) g_object_unref(ui_layout);   /* the font was rescaled */
    ui_layout = pango_layout_new(app.pctx);
    ui_ctx = app.pctx;
    pango_layout_set_single_paragraph_mode(ui_layout, TRUE);
    pango_layout_set_ellipsize(ui_layout, PANGO_ELLIPSIZE_END);
  }
  pango_cairo_update_context(cr, app.pctx);
  pango_layout_context_changed(ui_layout);
  pango_layout_set_font_description(ui_layout, app.ui_font);
  return ui_layout;
}

/* the interface font is monospaced already: the "mono" helpers of the
   modules draw with the same layout */
static PangoLayout *
ui_layout_mono_get(cairo_t *cr)
{
  return ui_layout_get(cr);
}

/*
 * One-line UI text inside (x, y, w, bar_h), vertically centered, single
 * paragraph, ellipsized at the end. align: 0 left, 1 center, 2 right.
 * Returns the advance width in pixels (0 when nothing was drawn).
 *
 * A string that does not fit gets an ellipsis: wrapping it would draw a
 * second line over the canvas, since only bar_h of height belongs to a bar.
 */
/* the layout one draw_text_l call paints with */
static double draw_text_l(cairo_t *cr, PangoLayout *l, const char *s,
                          double x, double y, double w, int align,
                          const Color *c);
static double text_w_l(cairo_t *cr, PangoLayout *l, const char *s);

double
draw_text_mono(cairo_t *cr, const char *s, double x, double y, double w,
               int align, const Color *c)
{
  return draw_text_l(cr, ui_layout_mono_get(cr), s, x, y, w, align, c);
}

double
draw_text(cairo_t *cr, const char *s, double x, double y, double w,
          int align, const Color *c)
{
  return draw_text_l(cr, ui_layout_get(cr), s, x, y, w, align, c);
}

/* the layout one draw_text_l call paints with */
static double
draw_text_l(cairo_t *cr, PangoLayout *l, const char *s, double x, double y,
            double w, int align, const Color *c)
{
  size_t n;
  int tw, th;
  if(!s || !*s || w <= 0) return 0;
  n = utf8_len(s);
  if(!n) return 0;
  pango_layout_set_text(l, s, (int)n);
  /* round, never floor: a box exactly as wide as the text would floor to
     a hair less and Pango would ellipsize the whole label away */
  pango_layout_set_width(l, (int)(fmin(w, 1e5) * PANGO_SCALE + 0.5));
  pango_layout_set_alignment(l, align == 1 ? PANGO_ALIGN_CENTER
                                 : align == 2 ? PANGO_ALIGN_RIGHT
                                              : PANGO_ALIGN_LEFT);
  pango_layout_get_pixel_size(l, &tw, &th);
  set_color(cr, c);
  cairo_move_to(cr, x, y + (bar_h - th) / 2);
  pango_cairo_show_layout(cr, l);
  return tw;
}

/* natural width of s in pixels, unclipped */
double
text_w(cairo_t *cr, const char *s)
{
  return text_w_l(cr, ui_layout_get(cr), s);
}

/* ... measured in the mono face, so a chip fits its mono text */
double
text_w_mono(cairo_t *cr, const char *s)
{
  return text_w_l(cr, ui_layout_mono_get(cr), s);
}

static double
text_w_l(cairo_t *cr, PangoLayout *l, const char *s)
{
  size_t n;
  int tw, th;
  if(!s || !*s) return 0;
  n = utf8_len(s);
  if(!n) return 0;
  pango_layout_set_text(l, s, (int)n);
  pango_layout_set_width(l, -1);
  pango_layout_set_alignment(l, PANGO_ALIGN_LEFT);
  pango_layout_get_pixel_size(l, &tw, &th);
  return tw;
}

/* ------------------------------------------------------------------ fonts */

void
setup_fonts(App *a)
{
  cairo_font_options_t *fo;
  a->fontmap = pango_cairo_font_map_get_default();
  /*
   * Called again for every change of Xft.dpi and of the text scale: the
   * context of the previous call is let go here. A layout made from it
   * (ui_layout, the presenter's, the picker's) holds a reference of its
   * own, so the old context lives exactly until that layout is replaced -
   * which also keeps its address from being reused while a layout still
   * compares against it.
   */
  if (a->pctx) g_object_unref(a->pctx);
  a->pctx = pango_font_map_create_context(a->fontmap);
  pango_cairo_context_set_resolution(a->pctx, a->dpi > 0 ? a->dpi : 96);
  fo = cairo_font_options_create();
  cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
  cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_SLIGHT);
  cairo_font_options_set_hint_metrics(fo, CAIRO_HINT_METRICS_ON);
  pango_cairo_context_set_font_options(a->pctx, fo);
  cairo_font_options_destroy(fo);
  pango_font_description_free(a->ui_font);
  a->ui_font = pango_font_description_from_string("DejaVu Sans Mono 8");
  pango_font_description_set_size(a->ui_font,
                                  (gint)(8 * ui_scale * PANGO_SCALE + 0.5));

  /* nebu's metric chain: font line height -> pad -> row -> bar. The
     context carries the resolution, so a bigger Xft.dpi means a bigger
     font and taller bars: the interface keeps its proportions on any
     screen. */
  {
    PangoFontMetrics *m = pango_context_get_metrics(a->pctx, a->ui_font, NULL);
    line_h = ceil((pango_font_metrics_get_ascent(m) +
                   pango_font_metrics_get_descent(m)) / (double)PANGO_SCALE);
    char_w = pango_font_metrics_get_approximate_digit_width(m) /
             (double)PANGO_SCALE;
    pango_font_metrics_unref(m);
    if(line_h < 1) line_h = 1;           /* a broken font must not break */
    if(char_w < 1) char_w = 1;           /* the layout                   */
    pad = round(line_h / 4);
    ui_row_h = line_h + pad;
    bar_h = ui_row_h + pad;
    lw = fmax(1, round((a->dpi > 0 ? a->dpi : 96) / 96));
  }
}

/* Xft.dpi from the X resource manager, 96 when absent */
double
dpi_from_xrm(Display *dpy)
{
  char *rms, *type;
  XrmValue v;
  XrmDatabase db;
  double d = 0;
  if(!dpy) return 96;
  if(!(rms = XResourceManagerString(dpy)) || !(db = XrmGetStringDatabase(rms)))
    return 96;
  if(XrmGetResource(db, "Xft.dpi", "Xft.Dpi", &type, &v) && v.addr)
    d = atof(v.addr);
  XrmDestroyDatabase(db);
  return d > 0 ? d : 96;
}

/* ------------------------------------------------------------------ clock */

double
now_s(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* --------------------------------------------------------------- messages */

void
msg(App *a, const Color *c, const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(a->message, sizeof a->message, fmt, ap);
  va_end(ap);
  a->msg_color = *c;
  a->msg_time = now_s();
}

/* ------------------------------------------------------------- the frame */

/* a label in a box, the way nebu and pinsel mark a mode; its width */
double
chip(cairo_t *cr, const char *s, double x, double y, double h,
     const Color *fg, const Color *bg)
{
  double w = text_w(cr, s) + 2 * pad;
  fill_rect(cr, x, y, w, h, bg);
  draw_text(cr, s, x + pad, y + (h - bar_h) / 2, w, 0, fg);
  return w;
}

/*
 * The top bar: the app chip, what the window shows, " *" while there are
 * unsaved changes, details in c_dim, numbers on the right. The rule under
 * it is c_accent while the window has the keyboard and white when it has
 * not, as fvwm draws the border and emacs the mode line.
 */
void
top_bar_draw(App *a, cairo_t *cr, Window win, double w, const char *thing,
             int dirty, const char *detail, const Color *detail_c,
             const char *right)
{
  int foc = win && a->focus == win;
  double x, rw = 0;

  fill_rect(cr, 0, 0, w, bar_h, &c_bg);
  x = foc ? chip(cr, APP_NAME, 0, 0, bar_h - lw, &c_bg, &c_accent)
          : chip(cr, APP_NAME, 0, 0, bar_h - lw, &c_fg, &c_bg);
  x += pad;
  if (right && *right) {
    rw = text_w(cr, right);
    if (rw > w / 2) rw = w / 2;
    draw_text(cr, right, w - pad - rw, 0, rw + 1, 0, &c_dim);
    rw += 2 * pad;
  }
  if (thing && *thing)
    x += draw_text(cr, thing, x, 0, w - x - rw - pad, 0, &c_fg);
  if (dirty) x += draw_text(cr, " *", x, 0, w - x - rw, 0, &c_warn);
  if (detail && *detail && x + 2 * pad < w - rw)
    draw_text(cr, detail, x + 2 * pad, 0, w - x - 2 * pad - rw, 0,
              detail_c ? detail_c : &c_dim);
  fill_rect(cr, 0, bar_h - lw, w, lw, foc ? &c_accent : &c_fg);
}

/* a heading inside content: the label dim, a c_grid rule after it */
void
heading(cairo_t *cr, const char *s, double x, double y, double w)
{
  double tw = draw_text(cr, s, x, y, w, 0, &c_dim);
  if (x + tw + pad < x + w)
    fill_rect(cr, x + tw + pad, floor(y + bar_h / 2), w - tw - pad, lw,
              &c_grid);
}

/* ------------------------------------------------------------ kill ring */

/*
 * Emacs's kill ring: the last KILL_MAX kills, newest at `head`. A kill
 * right after a kill joins it (forward kills append, backward kills
 * prepend), so C-k C-k C-k yanks back as one piece. C-y yanks the newest;
 * M-y right after a yank swaps what was yanked for the next older entry,
 * going round. "Right after" is a command boundary: every command the
 * keyboard runs calls kill_command_begin() first, which turns what the
 * previous command did into last_kill / last_yank.
 */
#define KILL_MAX 16
static char *ring[KILL_MAX];
static int ring_n, ring_head, ring_yank;
static int this_kill, last_kill, this_yank, last_yank;

void
kill_command_begin(void)
{
  last_kill = this_kill; this_kill = 0;
  last_yank = this_yank; this_yank = 0;
}

void
kill_push(const char *s, size_t n, int dir)
{
  if (last_kill && ring_n && ring[ring_head]) {
    size_t o = strlen(ring[ring_head]);
    char *j = xmalloc(o + n + 1);
    if (dir < 0) {
      memcpy(j, s, n);
      memcpy(j + n, ring[ring_head], o + 1);
    } else {
      memcpy(j, ring[ring_head], o);
      memcpy(j + o, s, n);
      j[o + n] = 0;
    }
    free(ring[ring_head]);
    ring[ring_head] = j;
  } else if (n) {
    if (ring_n) ring_head = (ring_head + 1) % KILL_MAX;
    free(ring[ring_head]);
    ring[ring_head] = xstrndup(s, n);
    if (ring_n < KILL_MAX) ring_n++;
  } else
    return;                          /* nothing killed: no boundary moved */
  ring_yank = ring_head;
  this_kill = 1;
  last_kill = 1;                     /* several kills in one command join */
}

void
kill_set(const char *s, size_t n)
{
  kill_push(s, n, 1);
}

int
kill_empty(void)
{
  return ring_n == 0;
}

const char *
kill_get(void)
{
  return ring_n ? ring[ring_head] : "";
}

const char *
kill_yank(void)
{
  if (!ring_n) return "";
  ring_yank = ring_head;
  this_yank = 1;
  return ring[ring_head];
}

const char *
kill_yank_pop(void)
{
  int oldest;
  if (!last_yank || !ring_n) return NULL;
  oldest = (ring_head - ring_n + 1 + KILL_MAX) % KILL_MAX;
  ring_yank = ring_yank == oldest ? ring_head
                                  : (ring_yank - 1 + KILL_MAX) % KILL_MAX;
  this_yank = 1;
  return ring[ring_yank];
}

int
kill_ring_size(void)
{
  return ring_n;
}

/* ----------------------------------------------------- characters, words */

int u8_prev(const char *s, int i) { return utf8_prev(s, i); }
int u8_next(const char *s, int i) { return utf8_next(s, i); }

/* a word is letters and digits; anything beyond ASCII counts as a letter,
   which is right for Arabic and for accented latin alike */
static int
wordch(unsigned char c)
{
  return c >= 0x80 || isalnum(c);
}

int
word_fwd(const char *s, int i)
{
  int n = (int)strlen(s);
  if (i < 0) i = 0;
  while (i < n && !wordch((unsigned char)s[i])) i++;
  while (i < n && wordch((unsigned char)s[i])) i++;
  return i > n ? n : i;
}

int
word_back(const char *s, int i)
{
  int n = (int)strlen(s);
  if (i > n) i = n;
  while (i > 0 && !wordch((unsigned char)s[i - 1])) i--;
  while (i > 0 && wordch((unsigned char)s[i - 1])) i--;
  while (i > 0 && ((unsigned char)s[i] & 0xc0) == 0x80) i--;
  return i;
}

/* --------------------------------------------------------- the minibuffer */

/* pixel x of the caret after the first n bytes of buf, relative to 0 */
static double
caret_x(cairo_t *cr, const char *buf, int n)
{
  PangoLayout *l;
  PangoRectangle pos;
  int v = (int)utf8_len(buf);
  if(n > v) n = v;
  if(n > 0 && (buf[n] & 0xc0) == 0x80) n = utf8_prev(buf, n);
  if(n < 0) n = 0;
  l = ui_layout_get(cr);
  pango_layout_set_text(l, buf, n);
  pango_layout_set_width(l, -1);              /* the prompt does not wrap */
  pango_layout_set_alignment(l, PANGO_ALIGN_LEFT);
  pango_layout_get_cursor_pos(l, n, &pos, NULL);
  return pos.x / (double)PANGO_SCALE;
}

/*
 * Completions: the commands for M-x and C-h f, the files of a directory
 * for the file prompts. Listed above the bottom bar, chosen with C-n and
 * C-p, taken with TAB and RET.
 */
typedef struct { char name[PATH_MAX]; char note[96]; } Cand;
#define MAX_CAND 512
#define SHOW_CAND 10
static Cand cand[MAX_CAND];
static int ncand, csel = -1, ctop, cmoved, nomatch;

static int
cand_cmp(const void *x, const void *y)
{
  return strcmp(((const Cand *)x)->name, ((const Cand *)y)->name);
}

/* where the last path component of the prompt text starts */
static int
base_at(const char *t)
{
  const char *sl = strrchr(t, '/');
  return sl ? (int)(sl - t) + 1 : 0;
}

static void
cand_files(const char *text)
{
  char *exp = expand_home(text), dir[PATH_MAX];
  const char *base;
  int b = base_at(exp);
  struct dirent *de;
  DIR *d;

  base = exp + b;
  if (b) snprintf(dir, sizeof dir, "%.*s", b, exp);
  else snprintf(dir, sizeof dir, ".");
  if (!(d = opendir(dir))) { free(exp); return; }
  while ((de = readdir(d)) && ncand < MAX_CAND) {
    char full[PATH_MAX * 2];
    struct stat sb;
    if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
    if (de->d_name[0] == '.' && base[0] != '.') continue;
    if (strncmp(de->d_name, base, strlen(base))) continue;
    snprintf(full, sizeof full, "%s/%s", dir, de->d_name);
    snprintf(cand[ncand].name, sizeof cand[ncand].name, "%s%s", de->d_name,
             stat(full, &sb) == 0 && S_ISDIR(sb.st_mode) ? "/" : "");
    cand[ncand].note[0] = 0;
    ncand++;
  }
  closedir(d);
  free(exp);
  qsort(cand, (size_t)ncand, sizeof *cand, cand_cmp);
}

/* commands that start with the text first, then those that contain it */
static void
cand_commands(const char *text)
{
  size_t tl = strlen(text);
  for (int pass = 0; pass < 2; pass++)
    for (int i = 0; i < cmd_count() && ncand < MAX_CAND; i++) {
      const char *nm = cmd_name(i);
      int pre = !strncmp(nm, text, tl);
      if (pass == 0 ? !pre : (pre || !strstr(nm, text))) continue;
      snprintf(cand[ncand].name, sizeof cand[ncand].name, "%s", nm);
      keys_for(nm, 0, cand[ncand].note, sizeof cand[ncand].note);
      ncand++;
    }
}

void
prompt_refresh(App *a)
{
  ncand = 0;
  csel = -1;
  ctop = 0;
  cmoved = 0;
  if (!a->prompt_on) return;
  if (a->prompt_complete == CMP_FILES) cand_files(a->prompt_buf);
  else if (a->prompt_complete == CMP_COMMANDS) cand_commands(a->prompt_buf);
}

/* the mark of the minibuffer: a byte offset, -1 when not set (C-SPC) */
static int prompt_mark = -1;

void
prompt_begin(App *a, int actor, const char *label, const char *init)
{
  prompt_mark = -1;
  a->prompt_on = 1;
  a->prompt_actor = actor;
  a->prompt_complete = CMP_NONE;
  if (a->prompt_win != W_PANEL) a->prompt_win = W_EDIT;
  snprintf(a->prompt_label, sizeof a->prompt_label, "%s", label ? label : "");
  snprintf(a->prompt_buf, sizeof a->prompt_buf, "%s", init ? init : "");
  a->prompt_sel = (int)strlen(a->prompt_buf);
  nomatch = 0;
  prompt_refresh(a);
}

/* replace bytes [from, caret) ... the whole tail with s */
static void
prompt_set_from(App *a, int from, const char *s)
{
  size_t room = sizeof a->prompt_buf - (size_t)from - 1, l = strlen(s);
  if (l > room) l = room;
  memcpy(a->prompt_buf + from, s, l);
  a->prompt_buf[from + (int)l] = 0;
  a->prompt_sel = (int)strlen(a->prompt_buf);
  prompt_mark = -1;
}

/* TAB: as far as every candidate agrees */
static void
complete(App *a)
{
  int from, k;
  size_t l;
  char lcp[PATH_MAX];

  if (!ncand) { nomatch = 1; return; }
  from = a->prompt_complete == CMP_FILES ? base_at(a->prompt_buf) : 0;
  if (a->prompt_complete == CMP_COMMANDS) {
    /* only the ones that start with the text can be completed to */
    size_t tl = strlen(a->prompt_buf);
    for (k = 0; k < ncand && !strncmp(cand[k].name, a->prompt_buf, tl); k++) ;
    if (!k) {                         /* only "contains" matches: the first */
      if (ncand == 1) prompt_set_from(a, 0, cand[0].name);
      prompt_refresh(a);
      return;
    }
  } else
    k = ncand;
  snprintf(lcp, sizeof lcp, "%s", cand[0].name);
  for (int i = 1; i < k; i++) {
    for (l = 0; lcp[l] && lcp[l] == cand[i].name[l]; l++) ;
    lcp[l] = 0;
  }
  if (strlen(lcp) >= strlen(a->prompt_buf + from)) prompt_set_from(a, from, lcp);
  prompt_refresh(a);
}

/* RET: 2 accepts, 1 keeps the prompt open (a directory was chosen) */
static int
prompt_ret(App *a)
{
  if (cmoved && csel >= 0 && csel < ncand) {
    int from = a->prompt_complete == CMP_FILES ? base_at(a->prompt_buf) : 0;
    char nm[PATH_MAX];
    snprintf(nm, sizeof nm, "%s", cand[csel].name);
    prompt_set_from(a, from, nm);
    if (a->prompt_complete == CMP_FILES && nm[0] && nm[strlen(nm) - 1] == '/') {
      prompt_refresh(a);
      return 1;
    }
    return 2;
  }
  if (a->prompt_complete == CMP_COMMANDS) {
    for (int i = 0; i < ncand; i++)
      if (!strcmp(cand[i].name, a->prompt_buf)) return 2;
    if (!ncand) { nomatch = 1; return 1; }
    prompt_set_from(a, 0, cand[0].name);
  }
  return 2;
}

static void
choose(int d)
{
  if (!ncand) return;
  csel = csel < 0 ? (d > 0 ? 0 : ncand - 1) : (csel + d + ncand) % ncand;
  cmoved = 1;
  if (csel < ctop) ctop = csel;
  if (csel >= ctop + SHOW_CAND) ctop = csel - SHOW_CAND + 1;
}

static void
prompt_insert(App *a, const char *s)
{
  int end = (int)strlen(a->prompt_buf), is = (int)strlen(s);
  if (a->prompt_sel < 0 || a->prompt_sel > end) a->prompt_sel = end;
  if (end + is >= (int)sizeof a->prompt_buf) return;   /* full: swallow */
  memmove(a->prompt_buf + a->prompt_sel + is, a->prompt_buf + a->prompt_sel,
          (size_t)(end - a->prompt_sel + 1));
  memcpy(a->prompt_buf + a->prompt_sel, s, (size_t)is);
  a->prompt_sel += is;
  prompt_mark = -1;                   /* an edit ends the region */
}

/* keep: 0 = deleted, 1 = killed forward (appends), -1 = killed backward */
static int prompt_yank_at;          /* where C-y put the text, for M-y */

static void
prompt_cut(App *a, int from, int to, int keep)
{
  int n = (int)strlen(a->prompt_buf), back = keep < 0 || from > to;
  if (from > to) { int t = from; from = to; to = t; }
  if (from < 0) from = 0;
  if (to > n) to = n;
  if (keep && to > from)
    kill_push(a->prompt_buf + from, (size_t)(to - from), back ? -1 : 1);
  memmove(a->prompt_buf + from, a->prompt_buf + to, (size_t)(n - to + 1));
  a->prompt_sel = from;
  prompt_mark = -1;
}

/* the active region of the minibuffer: 1 and [*from, *to) when there is one */
static int
prompt_region(App *a, int *from, int *to)
{
  int n = (int)strlen(a->prompt_buf), m = prompt_mark;
  if (m < 0 || m > n || m == a->prompt_sel) return 0;
  *from = m < a->prompt_sel ? m : a->prompt_sel;
  *to = m < a->prompt_sel ? a->prompt_sel : m;
  return 1;
}

/*
 * The keys of the minibuffer, emacs's. 0 = not ours (no prompt, or a
 * modifier alone), 1 = consumed, 2 = accepted (the value is in
 * a->prompt_buf), 3 = canceled. The prompt owns the keyboard: a key it has
 * no use for is swallowed rather than run behind its back.
 */
int
prompt_key(App *a, XKeyEvent *e)
{
  char kn[64], buf[64];
  KeySym ks = NoSymbol;
  char *t = a->prompt_buf;
  int is, c = a->prompt_sel, edited = 1;

  if(!a->prompt_on) return 0;
  if(!key_name(e, kn, sizeof kn)) return 0;
  kill_command_begin();
  nomatch = 0;
  if(a->prompt_complete == CMP_ISEARCH) {
    /* C-s / C-r step; a key that is no editing of the string ends the
       search where it is and then does what it does (4), as in emacs */
    if(!strcmp(kn, "C-s")) { editor_isearch_next(a, 1); return 1; }
    if(!strcmp(kn, "C-r")) { editor_isearch_next(a, -1); return 1; }
    if(strcmp(kn, "RET") && strcmp(kn, "C-j") && strcmp(kn, "C-m") &&
       strcmp(kn, "C-g") && strcmp(kn, "ESC") && strcmp(kn, "DEL") &&
       strcmp(kn, "S-DEL") && strcmp(kn, "M-DEL") && strcmp(kn, "C-DEL") &&
       strcmp(kn, "C-y") && strcmp(kn, "M-y") &&
       (!strncmp(kn, "C-", 2) || !strncmp(kn, "M-", 2) || kn[0] == '<' ||
        !strcmp(kn, "TAB")))
      return 4;
  }
  if(!strcmp(kn, "RET") || !strcmp(kn, "C-j") || !strcmp(kn, "C-m"))
    return prompt_ret(a);
  if(!strcmp(kn, "C-g") || !strcmp(kn, "ESC")) {
    /* the first C-g drops an active mark, the next one leaves */
    if(prompt_mark >= 0 && a->prompt_complete != CMP_ISEARCH) {
      prompt_mark = -1;
      return 1;
    }
    return 3;
  }
  if(!strcmp(kn, "C-SPC") || !strcmp(kn, "C-@")) {
    prompt_mark = c;
    msg(a, &c_dim, "mark set");
    return 1;
  }
  if(!strcmp(kn, "TAB")) { complete(a); return 1; }
  if(!strcmp(kn, "C-n") || !strcmp(kn, "<down>") || !strcmp(kn, "M-n")) {
    choose(1); return 1;
  }
  if(!strcmp(kn, "C-p") || !strcmp(kn, "<up>") || !strcmp(kn, "M-p")) {
    choose(-1); return 1;
  }
  int rf, rt, reg = prompt_region(a, &rf, &rt);
  if(reg && (!strcmp(kn, "DEL") || !strcmp(kn, "S-DEL") || !strcmp(kn, "C-d") ||
             !strcmp(kn, "<delete>")))
    prompt_cut(a, rf, rt, 0);             /* delete-active-region */
  else if(!strcmp(kn, "C-w") && reg) prompt_cut(a, rf, rt, 1);
  else if(!strcmp(kn, "M-w") && reg) {
    kill_push(t + rf, (size_t)(rt - rf), 1);
    prompt_mark = -1;
    edited = 0;
  }
  else if(!strcmp(kn, "DEL") || !strcmp(kn, "S-DEL")) prompt_cut(a, utf8_prev(t, c), c, 0);
  else if(!strcmp(kn, "C-d") || !strcmp(kn, "<delete>"))
    prompt_cut(a, c, utf8_next(t, c), 0);
  else if(!strcmp(kn, "M-DEL") || !strcmp(kn, "C-DEL"))
    prompt_cut(a, word_back(t, c), c, -1);
  else if(!strcmp(kn, "M-d")) prompt_cut(a, c, word_fwd(t, c), 1);
  else if(!strcmp(kn, "C-k")) prompt_cut(a, c, (int)strlen(t), 1);
  else if(!strcmp(kn, "C-u")) prompt_cut(a, 0, (int)strlen(t), -1);
  else if(!strcmp(kn, "C-y")) {
    prompt_yank_at = a->prompt_sel;
    prompt_insert(a, kill_yank());
  } else if(!strcmp(kn, "M-y")) {
    const char *k = kill_yank_pop();
    if(!k) { msg(a, &c_dim, "the previous key was not a yank"); edited = 0; }
    else {
      prompt_cut(a, prompt_yank_at, a->prompt_sel, 0);
      prompt_insert(a, k);
    }
  }
  else {
    edited = 0;
    if(!strcmp(kn, "C-a") || !strcmp(kn, "<home>")) a->prompt_sel = 0;
    else if(!strcmp(kn, "C-e") || !strcmp(kn, "<end>"))
      a->prompt_sel = (int)strlen(t);
    else if(!strcmp(kn, "C-f") || !strcmp(kn, "<right>"))
      a->prompt_sel = utf8_next(t, c);
    else if(!strcmp(kn, "C-b") || !strcmp(kn, "<left>"))
      a->prompt_sel = utf8_prev(t, c);
    else if(!strcmp(kn, "M-f")) a->prompt_sel = word_fwd(t, c);
    else if(!strcmp(kn, "M-b")) a->prompt_sel = word_back(t, c);
    else if(strncmp(kn, "C-", 2) && strncmp(kn, "M-", 2)) {
      /* printable text, inserted at the cursor */
      is = im_lookup(a, e, buf, (int)sizeof buf - 1, &ks);
      if(is > 0 && (unsigned char)buf[0] >= 0x20 && buf[0] != 0x7f) {
        buf[is] = 0;
        prompt_insert(a, buf);
        edited = 1;
      }
    }
  }
  if(edited) prompt_refresh(a);
  if(edited && a->prompt_complete == CMP_ISEARCH) editor_isearch_update(a);
  return 1;
}

/*
 * The bottom bar: the echo area, and the minibuffer while a prompt is
 * open in this window. A c_grid hairline at its top, an optional state
 * chip, the message coloured by meaning (or the prefix key waiting, or
 * the default hint once a message is 8 s old), numbers on the right.
 */
void
bottom_bar_draw(App *a, cairo_t *cr, int which, double y, double w,
                const char *state, const Color *state_c, const char *right)
{
  double x = pad, ty = y + lw / 2, rw = 0;

  fill_rect(cr, 0, y, w, bar_h, &c_bg);
  fill_rect(cr, 0, y, w, lw, &c_grid);
  if(a->prompt_on && which == a->prompt_win) {
    const char *hint = a->prompt_complete == CMP_FILES
        ? "TAB completes   C-n C-p choose   ~ is home   C-g quits"
        : a->prompt_complete == CMP_COMMANDS
        ? "TAB completes   C-n C-p choose   RET runs   C-g quits"
        : a->prompt_complete == CMP_ISEARCH
        ? "C-s next   C-r previous   RET stays   C-g goes back"
        : "RET sets   C-g quits";
    double hw, tw, cx;
    int valid = utf8_len(a->prompt_buf) == strlen(a->prompt_buf);

    x = chip(cr, *a->prompt_label ? a->prompt_label : "?", 0, y + lw,
             bar_h - lw, &c_accent, &c_hdr_sel) + pad;
    if(nomatch) hint = "no match";
    hw = text_w(cr, hint) + 2 * pad;
    if(hw > (w - x) / 2) hw = (w - x) / 2;
    {
      int rf, rt;
      if(valid && prompt_region(a, &rf, &rt)) {
        double ax = caret_x(cr, a->prompt_buf, rf), bx = caret_x(cr, a->prompt_buf, rt);
        double lim = w - x - hw;
        if(ax < lim) fill_rect(cr, x + ax, y + pad, fmin(bx, lim) - ax, bar_h - 2 * pad, &c_region);
      }
    }
    tw = valid ? draw_text(cr, a->prompt_buf, x, ty, w - x - hw, 0, &c_fg) : 0;
    cx = x + fmin(caret_x(cr, a->prompt_buf, a->prompt_sel), tw);
    fill_rect(cr, cx, y + pad, lw, bar_h - 2 * pad, &c_accent);
    draw_text(cr, hint, w - hw, ty, hw - pad, 2, nomatch ? &c_err : &c_dim);
    return;
  }
  if(state && *state)
    x = chip(cr, state, 0, y + lw, bar_h - lw, state_c ? state_c : &c_accent,
             &c_hdr_sel) + pad;
  if(right && *right) {
    rw = text_w(cr, right);
    if(rw > (w - x) / 2) rw = (w - x) / 2;
    draw_text(cr, right, w - pad - rw, ty, rw + 1, 0, &c_dim);
    rw += 2 * pad;
  }
  if(*keys_pending() || keys_describing()) {
    char pb[96];
    snprintf(pb, sizeof pb, "%s%s%s", keys_describing() ? "describe key: " : "",
             keys_pending(), *keys_pending() ? "-" : "");
    draw_text(cr, pb, x, ty, w - x - rw, 0, &c_accent);
  } else if(*a->message && now_s() - a->msg_time < 8)
    draw_text(cr, a->message, x, ty, w - x - rw, 0, &a->msg_color);
  else
    draw_text(cr, "F1 help   M-x any command", x, ty, w - x - rw, 0, &c_dim);
}

/* the candidates, in rows above the bottom bar whose top is `bottom` */
void
completions_draw(App *a, cairo_t *cr, int which, double bottom, double w)
{
  int n, i;
  double y0, rh = ui_row_h;

  if(!a->prompt_on || which != a->prompt_win || !ncand) return;
  n = ncand - ctop < SHOW_CAND ? ncand - ctop : SHOW_CAND;
  y0 = bottom - n * rh;
  fill_rect(cr, 0, y0 - lw, w, n * rh + lw, &c_bg);
  fill_rect(cr, 0, y0 - lw, w, lw, &c_grid);
  for(i = 0; i < n; i++) {
    const Cand *k = &cand[ctop + i];
    double y = y0 + i * rh, ty = y - (bar_h - rh) / 2, nw = 0;
    int on = ctop + i == csel;
    if(on) fill_rect(cr, 0, y, w, rh, &c_hdr_sel);
    if(k->note[0]) {
      nw = text_w(cr, k->note);
      if(nw > w / 2) nw = w / 2;
      draw_text(cr, k->note, w - pad - nw, ty, nw + 1, 0, &c_dim);
      nw += 2 * pad;
    }
    draw_text(cr, k->name, pad, ty, w - 2 * pad - nw, 0, on ? &c_accent : &c_text);
  }
}

/* -------------------------------------------------------------- XIM input */

/*
 * The text a keysym stands for, when the input method produced none: the
 * blocks whose keysyms equal their code points (latin-1, Cyrillic, Arabic)
 * plus the Unicode convention 0x01000000 + code point. A bare X server has
 * no XIM server to run compose tables or keyboard layouts through, and this
 * keeps an Arabic XKB layout (or any Unicode keysym) typeable anyway.
 */
static int
keysym_utf8(KeySym ks, char *buf, int n)
{
  unsigned cp = 0;

  if(ks >= 0x01000000 && ks <= 0x0110FFFF) cp = (unsigned)ks - 0x01000000;
  else if((ks >= 0x0020 && ks <= 0x007e) || (ks >= 0x00a0 && ks <= 0x00ff) ||
          (ks >= 0x0400 && ks <= 0x04ff) || (ks >= 0x0600 && ks <= 0x06ff))
    cp = (unsigned)ks;
  if(!cp || cp < 0x20) return -1;

  int l = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
  if(n < l + 1) return -1;
  if(l == 1) buf[0] = (char)cp;
  else if(l == 2) { buf[0] = (char)(0xc0 | cp >> 6);
                    buf[1] = (char)(0x80 | (cp & 0x3f)); }
  else if(l == 3) { buf[0] = (char)(0xe0 | cp >> 12);
                    buf[1] = (char)(0x80 | (cp >> 6 & 0x3f));
                    buf[2] = (char)(0x80 | (cp & 0x3f)); }
  else { buf[0] = (char)(0xf0 | cp >> 18);
         buf[1] = (char)(0x80 | (cp >> 12 & 0x3f));
         buf[2] = (char)(0x80 | (cp >> 6 & 0x3f));
         buf[3] = (char)(0x80 | (cp & 0x3f)); }
  buf[l] = 0;
  return l;
}

/*
 * Text input through the input context: UTF-8 bytes in buf, keysym in ks.
 * Returns the number of bytes, or -1 when the key produced no text.
 */
int
im_lookup(App *a, XKeyEvent *e, char *buf, int n, KeySym *ks)
{
  Status st;
  int len;
  if(n <= 0) return -1;
  buf[0] = 0;
  if(a->xic) {
    len = Xutf8LookupString(a->xic, e, buf, n, ks, &st);
    if(len <= 0 && *ks == NoSymbol) return -1;
    if(len <= 0 && *ks >= 0x100)      /* the built-in local IM answers 0
                                         bytes for keys it cannot compose:
                                         take the keysym itself instead */
      return keysym_utf8(*ks, buf, n);
    if(len < 0) len = 0;
    if(len > n - 1) len = n - 1;
    buf[len] = 0;
    return len;
  }
  len = XLookupString(e, buf, n, ks, NULL);
  if(len < 0) len = 0;
  if(len > n - 1) len = n - 1;
  buf[len] = 0;
  if(!len && *ks >= 0x20)
    return keysym_utf8(*ks, buf, n);   /* no XIM: the keysym is the text */
  return len ? len : -1;
}

/* ------------------------------------------------------------- allocation */

static void
oom(void)
{
  fprintf(stderr, APP_NAME ": out of memory\n");
  exit(1);
}

void *
xmalloc(size_t n)
{
  void *p = malloc(n ? n : 1);
  if(!p) oom();
  return p;
}

void *
xrealloc(void *p, size_t n)
{
  if(!(p = realloc(p, n ? n : 1))) oom();
  return p;
}

char *
xstrdup(const char *s)
{
  size_t n = strlen(s) + 1;
  return memcpy(xmalloc(n), s, n);
}

char *
xstrndup(const char *s, size_t n)
{
  size_t l = strnlen(s, n);
  char *p = xmalloc(l + 1);
  memcpy(p, s, l);
  p[l] = 0;
  return p;
}

/* ------------------------------------------------------------------ color */

/* "#rrggbb" or "#rgb", with or without the '#', any case; 1 when parsed */
int
hex_rgb(const char *s, double out[3])
{
  unsigned v[6];
  int i = 0;
  if(!s) return 0;
  if(*s == '#') s++;
  while(*s && i < 6) {
    if(!isxdigit((unsigned char)*s)) return 0;
    v[i++] = (unsigned)(isdigit((unsigned char)*s) ? *s - '0'
             : tolower((unsigned char)*s) - 'a' + 10);
    s++;
  }
  if(*s || (i != 6 && i != 3)) return 0;
  if(i == 3)
    for(int k = 0; k < 3; k++)
      out[k] = (v[k] * 16 + v[k]) / 255.0;
  else
    for(int k = 0; k < 3; k++)
      out[k] = (v[2 * k] * 16 + v[2 * k + 1]) / 255.0;
  return 1;
}

/* heap copy of path with a leading ~ replaced by $HOME */
char *
expand_home(const char *path)
{
  const char *home;
  size_t hl, pl;
  char *p;
  if(!path) return NULL;
  if(path[0] == '~' && (path[1] == '/' || !path[1]) && (home = getenv("HOME"))) {
    hl = strlen(home), pl = strlen(path + 1);
    p = xmalloc(hl + pl + 2);
    memcpy(p, home, hl);
    memcpy(p + hl, path + 1, pl + 1);
    return p;
  }
  return xstrdup(path);
}

/*
 * increase_text(): add at byte offset caret in txt; returns the new caret
 * and a newly allocated string through out, 0/NULL on out of memory.
 */
int
increase_text(const char *txt, int caret, const char *add, char **out)
{
  size_t n, a;
  char *p;

  *out = NULL;
  n = strlen(txt);
  a = strlen(add);
  if (caret < 0 || (size_t)caret > n) caret = 0;
  p = malloc(n + a + 1);
  if (!p) return 0;
  memcpy(p, txt, (size_t)caret);
  memcpy(p + caret, add, a + 1);
  memcpy(p + caret + a, txt + caret, n - caret + 1);
  *out = p;
  return caret + (int)a;
}
