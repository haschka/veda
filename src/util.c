/*
 * util.c - palette, drawing helpers, fonts, status bar and prompt,
 * XIM text input and tiny allocator helpers for Veda (style after nebu).
 *
 * MIT License.
 */

#include "veda.h"

#include <ctype.h>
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

/* nebu palette: black UI, white ink, cyan accent */
const Color
  c_bg      = PAL(0x000000),
  c_bg2     = PAL(0x101010),
  c_fg      = PAL(0xffffff),
  c_text    = PAL(0xe6e6e6),
  c_dim     = PAL(0x7a7a7a),
  c_grid    = PAL(0x1c1c1c),
  c_frame   = PAL(0x8c8c8c),
  c_accent  = PAL(0x66ccff),
  c_sel     = PALA(0x66ccff, 0.16),
  c_warn    = PAL(0xffff66),
  c_err     = PAL(0xff6666),
  c_ok      = PAL(0x66ff66),
  c_master  = PAL(0xcc66ff),
  c_guide   = PALA(0xff66cc, 0.9),
  c_slide   = PAL(0x000000);     /* dark deck: white ink on black      */

/* ------------------------------------------------------------ ui metrics */

/*
 * Resolution-independent interface metrics, like nebu's: the UI font is
 * laid out at the screen resolution (Xft.dpi), and everything else is
 * derived from its line height. setup_fonts() recomputes both; the
 * initial values only serve headless mode (--render, --selftest).
 */
double bar_h = 30;   /* toolbar and status bar height        */
double pad   = 8;    /* padding inside bars, boxes and rows  */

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

/*
 * nebu reads its numbers in one monospaced face: the status bars, the
 * prompt and the indicator chips use DejaVu Sans Mono at UI size, so a
 * readout never jitters when a digit changes. Buttons and labels stay
 * proportional.
 */
static PangoFontDescription *mono_font;

static PangoFontDescription *
mono_font_get(void)
{
  if (!mono_font)
    mono_font = pango_font_description_from_string("DejaVu Sans Mono 10");
  return mono_font;
}

/* the same shared layout, mono for this caller (font is set per call) */
static PangoLayout *
ui_layout_mono_get(cairo_t *cr)
{
  PangoLayout *l = ui_layout_get(cr);
  pango_layout_set_font_description(l, mono_font_get());
  return l;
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
  a->pctx = pango_font_map_create_context(a->fontmap);
  pango_cairo_context_set_resolution(a->pctx, a->dpi > 0 ? a->dpi : 96);
  fo = cairo_font_options_create();
  cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
  cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_SLIGHT);
  cairo_font_options_set_hint_metrics(fo, CAIRO_HINT_METRICS_ON);
  pango_cairo_context_set_font_options(a->pctx, fo);
  cairo_font_options_destroy(fo);
  pango_font_description_free(a->ui_font);
  a->ui_font = pango_font_description_from_string("DejaVu Sans 10");

  /* nebu's metric chain: font line height -> pad -> bar height. The
     layout inherits the context resolution, so a bigger Xft.dpi means
     a bigger font and taller bars: the interface keeps its proportions
     on any screen. */
  {
    PangoLayout *l = pango_layout_new(a->pctx);
    double line_h;
    int w, h;
    pango_layout_set_font_description(l, a->ui_font);
    pango_layout_set_text(l, "Hg\n\303\274\302\261", 7);
    pango_layout_get_pixel_size(l, &w, &h);   /* two lines: exact height */
    g_object_unref(l);
    line_h = h > 1 ? (double)h / 2 : 14;
    pad   = line_h / 8;                       /* nebu: line_h / 4, in a  */
    bar_h = line_h + 2 * pad;                 /* row is line_h + pad     */
    if(bar_h < 20) bar_h = 20;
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

/* ------------------------------------------------------------ prompt bar */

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
  l = ui_layout_mono_get(cr);          /* the prompt reads in mono */
  pango_layout_set_text(l, buf, n);
  pango_layout_set_width(l, -1);              /* the prompt does not wrap */
  pango_layout_set_alignment(l, PANGO_ALIGN_LEFT);
  pango_layout_get_cursor_pos(l, n, &pos, NULL);
  return pos.x / (double)PANGO_SCALE;
}

/*
 * Bottom bar of a window: the chrome in c_bg2, then the prompt when one
 * is open (label, value, caret) else the status message, dimmed after
 * six seconds. 1 = a prompt was drawn.
 */
int
msg_bar_draw(App *a, cairo_t *cr, double x, double y, double w)
{
  double cx;
  int valid;
  fill_rect(cr, x, y, w, bar_h, &c_bg2);
  if(a->prompt_on) {
    valid = utf8_len(a->prompt_buf) == strlen(a->prompt_buf);
    cx = x + pad;
    if(*a->prompt_label)
      cx += draw_text_mono(cr, a->prompt_label, cx, y, w - 2 * pad, 0,
                           &c_dim) + pad;
    if(valid)
      cx += draw_text_mono(cr, a->prompt_buf, cx, y, w - (cx - x) - pad, 0,
                           &c_fg);
    {
      double ch = fmax(bar_h - 2 * pad, 6);   /* one line of UI text, not 18 */
      fill_rect(cr, cx + caret_x(cr, a->prompt_buf, a->prompt_sel),
                y + (bar_h - ch) / 2, 1, ch, &c_accent);
    }
    return 1;
  }
  if(!*a->message) return 0;
  draw_text_mono(cr, a->message, x + pad, y, w - 2 * pad, 0,
                 now_s() - a->msg_time < 6 ? &a->msg_color : &c_dim);
  return 0;
}

void
prompt_begin(App *a, int actor, const char *label, const char *init)
{
  a->prompt_on = 1;
  a->prompt_actor = actor;
  snprintf(a->prompt_label, sizeof a->prompt_label, "%s", label ? label : "");
  snprintf(a->prompt_buf, sizeof a->prompt_buf, "%s", init ? init : "");
  a->prompt_sel = (int)strlen(a->prompt_buf);
}

/*
 * Key filter for the prompt. 0 = not ours (no prompt, or a modifier or
 * dead key was pressed), 1 = consumed while editing, 2 = accepted (the
 * value is in a->prompt_buf), 3 = canceled. Typed characters arrive as
 * UTF-8 through im_lookup; everything else is matched by keysym.
 */
int
prompt_key(App *a, XKeyEvent *e)
{
  char buf[64];
  KeySym ks = NoSymbol;
  int is, at, end;
  unsigned ctrl = e->state & ControlMask, alt = e->state & Mod1Mask;

  if(!a->prompt_on) return 0;
  is = im_lookup(a, e, buf, (int)sizeof buf - 1, &ks);
  if(is < 0) is = 0;
  buf[is] = 0;
  switch(ks) { /* pure modifier presses are not ours */
  case XK_Shift_L: case XK_Shift_R: case XK_Control_L: case XK_Control_R:
  case XK_Alt_L: case XK_Alt_R: case XK_Super_L: case XK_Super_R:
  case XK_Hyper_L: case XK_Hyper_R: case XK_ISO_Level3_Shift:
  case XK_Caps_Lock:
    return 0;
  case XK_Return: case XK_KP_Enter:
    return 2;
  case XK_Escape:
    return 3;
  case XK_BackSpace:
    at = utf8_prev(a->prompt_buf, a->prompt_sel);
    memmove(a->prompt_buf + at, a->prompt_buf + a->prompt_sel,
            strlen(a->prompt_buf + a->prompt_sel) + 1);
    a->prompt_sel = at;
    return 1;
  case XK_u: case XK_U:
    if(!ctrl) break; /* a plain "u" falls through to the insertion below */
    a->prompt_buf[0] = a->prompt_sel = 0;
    return 1;
  case XK_Left: case XK_KP_Left:
    a->prompt_sel = utf8_prev(a->prompt_buf, a->prompt_sel);
    return 1;
  case XK_Right: case XK_KP_Right:
    a->prompt_sel = utf8_next(a->prompt_buf, a->prompt_sel);
    return 1;
  case XK_Home: case XK_KP_Home:
    a->prompt_sel = 0;
    return 1;
  case XK_End: case XK_KP_End:
    a->prompt_sel = (int)strlen(a->prompt_buf);
    return 1;
  }
  /* printable text, inserted at the cursor */
  end = (int)strlen(a->prompt_buf);
  if(a->prompt_sel < 0 || a->prompt_sel > end) a->prompt_sel = end;
  if(is > 0 && !ctrl && !alt && (unsigned char)buf[0] >= 0x20 && buf[0] != 0x7f) {
    if(end + is < (int)sizeof a->prompt_buf) { /* full: swallow the key */
      memmove(a->prompt_buf + a->prompt_sel + is, a->prompt_buf + a->prompt_sel,
              end - a->prompt_sel + 1);
      memcpy(a->prompt_buf + a->prompt_sel, buf, (size_t)is);
      a->prompt_sel += is;
    }
    return 1;
  }
  return 0; /* no text and no binding: leave the key to the caller */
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
