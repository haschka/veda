/*
 * picker.c - the font and the colour panel: the click-to-choose way of
 * setting what the tools window used to ask for in a text prompt.
 *
 * One panel is up at a time, floating over the editor canvas: a grid of
 * colour chips (the colours the document itself uses, then a fixed neon
 * ramp, then the text prompt for an exact value) or a scrollable, live
 * filtered list of the installed font families - every name shown in its
 * own typeface - with a row of point sizes and the exact-size prompt
 * under it. A click applies and leaves the panel up, so several objects
 * can be done in a row; Escape, a click outside it or one of the prompt
 * rows closes it.
 *
 * Everything about the panel - width, row height, chip size, margins,
 * line widths, the size of the typeface samples - is derived from the two
 * runtime metrics of util.c (bar_h and pad, both from the UI font at the
 * screen resolution), exactly like the rest of the interface: it keeps its
 * proportions from a 96 dpi laptop to a 220 dpi display, where bar_h is
 * more than twice as tall. A static pixel number here is the bug this
 * project is being fixed for. What is left as a literal is a count (chips
 * per group, preset point sizes) and the 1 px floor below which cairo
 * would only antialias a hairline away.
 *
 * The panel is an overlay and not a window: editor.c paints it last and
 * offers it the events first, and it holds the keyboard only while it is
 * there - every key it does not need goes back to the editor.
 *
 * MIT License.
 */
#include "veda.h"

/* ------------------------------------------------------------------ chrome */

/*
 * The panel box: PANEL_W wide, clamped to the canvas, anchored
 * bottom-right above the status bar; PANEL_FH is the height the font
 * panel wants and the colour panel computes from its rows. A row is one
 * bar_h, a chip a row without its padding.
 */
#define PANEL_W   (13 * bar_h)
#define PANEL_FH  (16 * bar_h)      /* wanted height of the font panel    */
#define ROW_H     (bar_h)
#define CHIP      (row_h - pad)     /* a chip inside its row_h cell       */

/*
 * Hairlines: a fraction of the padding, so a rule stays a rule instead of
 * turning into a bar on a HiDPI screen. 1 px is the floor, because a line
 * thinner than that is only blurred away by cairo.
 */
#define HAIR  (pad / 4 > 1 ? pad / 4 : 1)
#define RING  (2 * HAIR)            /* the accent ring on the current one */
#define TRACK (pad / 2 > 1 ? pad / 2 : 1)   /* width of the scroll mark   */

#define MAX_DOC_C 16                /* document colours we make room for  */
#define N_RAMP    24                /* the size of the fixed neon ramp    */
#define N_SIZE    7                 /* the preset point sizes             */
#define ELL       "\xE2\x80\xA6"    /* the "there is more to type" dots   */

/*
 * A bright saturated ramp plus white, three greys and black: hues that
 * read as neon on a black slide, which is what the deck is.
 */
static const unsigned long ramp[N_RAMP] = {
  0xffffff, 0xcccccc, 0x888888, 0x444444, 0x000000,
  0xff3333, 0xff6633, 0xff9933, 0xffcc33, 0xffff33,
  0xccff33, 0x66ff33, 0x33ff66, 0x33ffcc, 0x33ccff,
  0x3399ff, 0x6666ff, 0x9933ff, 0xcc33ff, 0xff33cc,
  0xff66cc, 0xff3366, 0x66ccff, 0xcc66ff
};
static const double size_pt[N_SIZE] = { 12, 18, 24, 32, 48, 64, 96 };

/* ------------------------------------------------------------------- state */

static int shown;                   /* PICK_NONE / PICK_COLOR / PICK_FONT */
static char filt[64];               /* the font filter, typed letters     */
static int hover = -1;              /* item under the pointer, -1 none    */
static int hot;                     /* item the arrow keys move           */
static double scroll;               /* font list offset, px, >= 0         */

/* the families of the fontmap, sorted; vis is the filtered view on top */
static PangoFontFamily **fams;
static int n_fam;
static PangoFontFamily **vis;
static int n_vis;
static int vis_dirty = 1;

/* the document's own colours, rounded to 8 bit and deduplicated */
static unsigned char doc_c[MAX_DOC_C][3];
static int n_doc_c;

/* --------------------------------------------------------- panel geometry */

/*
 * Recomputed for every draw and every event: bar_h and pad are runtime
 * values, so a window resize or a resolution change reflows the panel by
 * itself. An item is one row of the panel: a chip or a family first, then
 * the fixed rows (the sizes, the exact value) at the end of the id space.
 */
static double row_h;                /* one row, == bar_h                  */
static double p_x, p_y, p_w, p_h;   /* the panel box                      */
static double cell_, g_x;           /* chip pitch, left edge of the grid  */
static int cols_;                   /* chips per row, from the width      */
static int n_ramp_c, n_item;        /* chips in the ramp, items in all    */
static double y_lbl1, y_doc;        /* the "document" label and its chips */
static double y_lbl2, y_ramp;       /* the "colors" label and its chips   */
static double y_hex;                /* the exact hex row                  */
static double y_list, h_list;       /* the font list viewport             */
static double y_size, y_exact;      /* the size row, the exact size row   */
static double size_w;               /* width of one size button           */

/* the lists geom() has to size are built further down this file */
static void clamp_list(void);
static void doc_colours(App *a);
static void ensure_list(App *a);

static void
geom(App *a, int w, int h)
{
  double avail = h - 2 * bar_h - 2 * pad;  /* the canvas between the bars */
  int r1, r2, rows;

  row_h = ROW_H;
  p_w = PANEL_W;
  if (p_w > w - 2 * pad) p_w = w - 2 * pad;   /* a narrow window clips it  */
  if (p_w < bar_h) p_w = bar_h;               /* never zero, never flipped */
  p_x = w - pad - p_w;
  if (p_x < 0) p_x = 0;

  if (shown == PICK_COLOR) {
    doc_colours(a);
    n_ramp_c = N_RAMP;
    cols_ = row_h > 0 ? (int)((p_w - 2 * pad) / row_h) : 1;
    if (cols_ < 1) cols_ = 1;
    cell_ = row_h;
    g_x = p_x + (p_w - cols_ * cell_) / 2;
    if (g_x < p_x) g_x = p_x;
    n_item = n_doc_c + n_ramp_c + 1;          /* +1: the exact hex row     */
    r1 = (n_doc_c + cols_ - 1) / cols_;
    r2 = (n_ramp_c + cols_ - 1) / cols_;
    rows = 1 + (n_doc_c ? 1 : 0) + r1 + 1 + r2 + 1;
    p_h = rows * row_h + 2 * pad;
    p_y = h - bar_h - pad - p_h;
    if (p_y < bar_h + pad) {          /* taller than the canvas: clip it   */
      p_y = bar_h + pad;
      p_h = avail > 0 ? avail : 0;
    }
    y_lbl1 = p_y + pad + row_h;
    y_doc = y_lbl1 + (n_doc_c ? row_h : 0);
    y_lbl2 = y_doc + r1 * row_h;
    y_ramp = y_lbl2 + row_h;
    y_hex = y_ramp + r2 * row_h;
  } else {                                          /* PICK_FONT */
    ensure_list(a);
    n_item = n_vis + N_SIZE + 1;            /* +1: the exact size row      */
    p_h = PANEL_FH;
    if (p_h > avail) p_h = avail;
    if (p_h < 0) p_h = 0;
    p_y = h - bar_h - pad - p_h;
    if (p_y < bar_h + pad) {
      p_y = bar_h + pad;
      p_h = avail > 0 ? avail : 0;
    }
    y_list = p_y + pad + row_h;                   /* below the caption     */
    y_size = p_y + p_h - pad - 2 * row_h;
    y_exact = y_size + row_h;
    h_list = y_size - y_list;
    if (h_list < 0) h_list = 0;
    size_w = (p_w - 2 * pad) / N_SIZE;
    clamp_list();
  }
  if (hover >= n_item) hover = -1;
  if (hot > n_item - 1) hot = n_item - 1;
  if (hot < 0) hot = 0;
}

/* keep the list inside its own content */
static void
clamp_list(void)
{
  double maxs = n_vis * row_h - h_list;

  if (maxs < 0) maxs = 0;
  if (scroll < 0) scroll = 0;
  if (scroll > maxs) scroll = maxs;
}

static int
in_panel(double x, double y)
{
  return p_w > 0 && p_h > 0 && x >= p_x && x < p_x + p_w &&
         y >= p_y && y < p_y + p_h;
}

/* chip of a grid of n of them under (x, y), the grid starting at gy */
static int
grid_hit(int n, double gy, double x, double y)
{
  int r, c, k;

  if (n <= 0 || cell_ <= 0 || row_h <= 0 || x < g_x || y < gy) return -1;
  c = (int)((x - g_x) / cell_);
  r = (int)((y - gy) / row_h);
  if (c < 0 || c >= cols_ || r < 0) return -1;
  k = r * cols_ + c;
  return k < n ? k : -1;
}

/* the item under a window point, -1 on the padding or outside the panel */
static int
item_at(double x, double y)
{
  int i;

  if (shown == PICK_COLOR) {
    if (y >= y_hex && y < y_hex + row_h) return n_item - 1;
    i = grid_hit(n_doc_c, y_doc, x, y);
    if (i >= 0) return i;
    i = grid_hit(n_ramp_c, y_ramp, x, y);
    return i >= 0 ? n_doc_c + i : -1;
  }
  if (h_list > 0 && y >= y_list && y < y_list + h_list) {
    if (row_h <= 0) return -1;
    i = (int)floor((y - y_list + scroll) / row_h);
    return i >= 0 && i < n_vis ? i : -1;
  }
  if (y >= y_size && y < y_size + row_h) {
    i = size_w > 0 ? (int)((x - p_x - pad) / size_w) : -1;
    return i >= 0 && i < N_SIZE ? n_vis + i : -1;
  }
  if (y >= y_exact && y < y_exact + row_h) return n_vis + N_SIZE;
  return -1;
}

static void
scroll_to_hot(void)
{
  double top, bot;

  if (shown != PICK_FONT || hot >= n_vis || row_h <= 0 || h_list <= 0) return;
  top = hot * row_h;
  bot = top + row_h;
  if (top < scroll) scroll = top;
  if (bot > scroll + h_list) scroll = bot - h_list;
  clamp_list();
}

static void
set_hot(int i)
{
  if (i < 0) i = 0;
  if (i > n_item - 1) i = n_item - 1;
  hot = i;
  scroll_to_hot();
}

/* ---------------------------------------------------------------- colours */

static int
col_add(int n, const Obj *o)
{
  unsigned char r = (unsigned char)(o->r * 255 + .5);
  unsigned char g = (unsigned char)(o->g * 255 + .5);
  unsigned char b = (unsigned char)(o->b * 255 + .5);

  for (int i = 0; i < n; i++)
    if (doc_c[i][0] == r && doc_c[i][1] == g && doc_c[i][2] == b) return n;
  if (n >= MAX_DOC_C) return n;
  doc_c[n][0] = r; doc_c[n][1] = g; doc_c[n][2] = b;
  return n + 1;
}

/* every colour the document paints with: all its slides, then the master */
static void
doc_colours(App *a)
{
  const Doc *d = &a->doc;
  int n = 0;

  for (int s = 0; d->slides && s < d->n; s++)
    if (d->slides[s])
      for (int i = 0; i < d->slides[s]->n; i++)
        if (d->slides[s]->objs[i]) n = col_add(n, d->slides[s]->objs[i]);
  if (d->master)
    for (int i = 0; i < d->master->n; i++)
      if (d->master->objs[i]) n = col_add(n, d->master->objs[i]);
  n_doc_c = n;
}

static void
chip_rgb(int i, unsigned char out[3])
{
  unsigned long v;

  if (i < n_doc_c) {
    out[0] = doc_c[i][0]; out[1] = doc_c[i][1]; out[2] = doc_c[i][2];
    return;
  }
  v = ramp[i - n_doc_c];
  out[0] = (unsigned char)((v >> 16) & 0xff);
  out[1] = (unsigned char)((v >> 8) & 0xff);
  out[2] = (unsigned char)(v & 0xff);
}

static void
chip_hex(int i, char out[8])
{
  unsigned char v[3];

  chip_rgb(i, v);
  snprintf(out, 8, "%02x%02x%02x", v[0], v[1], v[2]);
}

/* "#rrggbb" or "rrggbb" as 8 bit, the same rounding the chips use */
static void
hex_rgb8(const char *hex, unsigned char out[3])
{
  double v[3] = { 1, 1, 1 };

  out[0] = out[1] = out[2] = 255;
  if (hex_rgb(hex, v))
    for (int k = 0; k < 3; k++)
      out[k] = (unsigned char)(v[k] * 255 + .5);
}

/* ------------------------------------------------------------------ fonts */

static int
cmp_fam(const void *pa, const void *pb)
{
  PangoFontFamily *fa = *(PangoFontFamily * const *)pa;
  PangoFontFamily *fb = *(PangoFontFamily * const *)pb;
  const char *na = pango_font_family_get_name(fa);
  const char *nb = pango_font_family_get_name(fb);
  char *ca = g_utf8_casefold(na, -1), *cb = g_utf8_casefold(nb, -1);
  int r = g_utf8_collate(ca ? ca : na, cb ? cb : nb);

  g_free(ca);
  g_free(cb);
  return r;
}

static void
ensure_families(App *a)
{
  if (fams || !a || !a->fontmap) return;
  pango_font_map_list_families(a->fontmap, &fams, &n_fam);  /* freed on close */
  if (!fams) { n_fam = 0; return; }
  if (n_fam > 1) qsort(fams, (size_t)n_fam, sizeof *fams, cmp_fam);
}

/* the families the filter lets through, in the sorted order */
static void
build_vis(void)
{
  char *f = filt[0] ? g_utf8_casefold(filt, -1) : NULL;

  vis = xrealloc(vis, (size_t)(n_fam > 0 ? n_fam : 1) * sizeof *vis);
  n_vis = 0;
  for (int i = 0; i < n_fam; i++) {
    const char *nm = pango_font_family_get_name(fams[i]);
    if (f) {
      char *c = g_utf8_casefold(nm, -1);
      int keep = c && strstr(c, f);
      g_free(c);
      if (!keep) continue;
    }
    vis[n_vis++] = fams[i];
  }
  if (f) g_free(f);
  vis_dirty = 0;
}

static void
ensure_list(App *a)
{
  ensure_families(a);
  if (vis_dirty) build_vis();
}

static const char *
fam_name(int i)
{
  return i >= 0 && i < n_vis ? pango_font_family_get_name(vis[i]) : "";
}

/* both names casefolded before they are compared: they are UTF-8 */
static int
same_fam(const char *x, const char *y)
{
  char *a, *b;
  int r;

  if (!x || !*x || !y || !*y) return 0;
  a = g_utf8_casefold(x, -1);
  b = g_utf8_casefold(y, -1);
  r = a && b && !strcmp(a, b);
  g_free(a);
  g_free(b);
  return r;
}

/* ------------------------------------------------------------------- open */

void
picker_open(App *a, int which)
{
  char cur[160];

  if (which != PICK_COLOR && which != PICK_FONT) return;
  if (a->drag != DRAG_NONE) return;      /* a drag owns the pointer now  */
  shown = which;
  filt[0] = 0;
  hover = -1;
  hot = 0;
  scroll = 0;
  vis_dirty = 1;
  geom(a, a->screen_w, a->screen_h);        /* the list and the row boxes  */

  if (which == PICK_COLOR) {
    unsigned char want[3], v[3];
    editor_current_colour(a, cur, (int)sizeof cur);
    hex_rgb8(cur, want);
    for (int i = 0; i < n_item - 1; i++) {
      chip_rgb(i, v);
      if (v[0] == want[0] && v[1] == want[1] && v[2] == want[2]) {
        hot = i;
        break;
      }
    }
    msg(a, &c_dim, "pick a color - it stays up, C-g closes it");
  } else {
    editor_current_font(a, cur, (int)sizeof cur, NULL);
    for (int i = 0; i < n_vis; i++)
      if (same_fam(fam_name(i), cur)) { hot = i; break; }
    scroll_to_hot();
    msg(a, &c_dim, "type to filter - RET applies the font, C-g closes");
  }
  redraw(W_EDIT);
}

void
picker_close(App *a)
{
  (void)a;
  if (!shown) return;
  shown = PICK_NONE;
  filt[0] = 0;
  hover = -1;
  hot = 0;
  scroll = 0;
  vis_dirty = 1;
  g_free(fams);                        /* the array list_families handed us */
  fams = NULL;
  n_fam = 0;
  free(vis);
  vis = NULL;
  n_vis = 0;
  redraw(W_EDIT);
}

int
picker_shown(void)
{
  return shown;
}

/* ----------------------------------------------------------------- chosen */

static void
pick_item(App *a, int id)
{
  char hex[8];

  if (id < 0 || id >= n_item) return;
  if (shown == PICK_COLOR) {
    if (id >= n_item - 1) {                /* the text prompt ends the panel */
      picker_close(a);
      editor_ask_colour(a);
      return;
    }
    chip_hex(id, hex);
    editor_apply_colour(a, hex);           /* up stays up: on to the next    */
  } else if (shown == PICK_FONT) {
    if (id >= n_item - 1) {
      picker_close(a);
      editor_ask_size(a);
      return;
    }
    if (id < n_vis) editor_apply_font_family(a, fam_name(id));
    else editor_apply_font_size(a, size_pt[id - n_vis]);
  } else return;
  redraw(W_EDIT);
}

/* ------------------------------------------------------------------ input */

int
picker_button(App *a, XButtonEvent *e, int press)
{
  if (!shown) return 0;                    /* nothing up: not our business   */
  geom(a, a->screen_w, a->screen_h);
  if (!press) return 1;                    /* the panel starts no drag       */

  if (e->button >= 4 && e->button <= 7) {              /* the mouse wheel   */
    if (shown == PICK_FONT && (e->button == 4 || e->button == 5)) {
      scroll += (e->button == 4 ? -3.0 : 3.0) * row_h;
      clamp_list();
      redraw(W_EDIT);
    }
    return 1;
  }
  if (!in_panel(e->x, e->y)) {             /* what is behind it is not there */
    picker_close(a);
    return 1;
  }
  if (e->button == Button1) pick_item(a, item_at(e->x, e->y));
  return 1;                                /* the padding: ours, and nothing */
}

void
picker_motion(App *a, XMotionEvent *e)
{
  int id;

  if (!shown) return;
  geom(a, a->screen_w, a->screen_h);
  id = in_panel(e->x, e->y) ? item_at(e->x, e->y) : -1;
  if (id == hover) return;
  hover = id;
  redraw(W_EDIT);
}

/* one character back in the filter: never half a UTF-8 sequence */
static int
prev_ch(const char *s, int i)
{
  int n = (int)strlen(s);

  if (i > n) i = n;
  if (i > 0) {
    i--;
    while (i > 0 && ((unsigned char)s[i] & 0xc0) == 0x80) i--;
  }
  return i;
}

/* one PageUp / PageDown step, counted in items */
static int
page_step(void)
{
  int n;

  if (shown == PICK_COLOR) return 2 * (cols_ > 0 ? cols_ : 1);
  n = row_h > 0 ? (int)(h_list / row_h) : 1;
  return n > 1 ? n - 1 : 1;
}

int
picker_key(App *a, XKeyEvent *e)
{
  char buf[64];
  KeySym ks = NoSymbol;
  int is, d = 0;

  if (!shown) return 0;                    /* the editor keeps its keys      */
  geom(a, a->screen_w, a->screen_h);
  is = im_lookup(a, e, buf, (int)sizeof buf - 1, &ks);
  if (is < 0) is = 0;
  buf[is] = 0;
  /* emacs's keys move in the panel too: C-g leaves it */
  if (e->state & ControlMask)
    switch (ks) {
    case XK_g: ks = XK_Escape; break;
    case XK_n: ks = XK_Down; break;
    case XK_p: ks = XK_Up; break;
    case XK_f: ks = XK_Right; break;
    case XK_b: ks = XK_Left; break;
    case XK_v: ks = XK_Next; break;
    case XK_a: ks = XK_Home; break;
    case XK_e: ks = XK_End; break;
    case XK_m: case XK_j: ks = XK_Return; break;
    default: break;
    }
  else if ((e->state & (Mod1Mask | Mod4Mask)) && ks == XK_v) ks = XK_Prior;

  switch (ks) {
  /* a bare modifier press is not a key of ours */
  case XK_Shift_L: case XK_Shift_R: case XK_Control_L: case XK_Control_R:
  case XK_Alt_L: case XK_Alt_R: case XK_Super_L: case XK_Super_R:
  case XK_Hyper_L: case XK_Hyper_R: case XK_ISO_Level3_Shift:
  case XK_Caps_Lock:
    return 0;
  case XK_Escape:
    picker_close(a);
    return 1;
  case XK_Return: case XK_KP_Enter:
    pick_item(a, hot);
    return 1;
  case XK_Left:  case XK_KP_Left:  d = shown == PICK_COLOR ? -1 : 0; break;
  case XK_Right: case XK_KP_Right: d = shown == PICK_COLOR ?  1 : 0; break;
  case XK_Up:    case XK_KP_Up:    d = shown == PICK_COLOR ? -cols_ : -1; break;
  case XK_Down:  case XK_KP_Down:  d = shown == PICK_COLOR ?  cols_ :  1; break;
  case XK_Prior: case XK_KP_Prior: d = -page_step(); break;
  case XK_Next:  case XK_KP_Next:  d =  page_step(); break;
  case XK_Home:  case XK_KP_Home:  set_hot(0); return 1;
  case XK_End:   case XK_KP_End:   set_hot(n_item - 1); return 1;
  case XK_BackSpace:
    if (shown != PICK_FONT) return 0;
    if (filt[0]) {
      filt[prev_ch(filt, (int)strlen(filt))] = 0;
      hover = -1;                          /* the rows below it moved        */
      vis_dirty = 1;
      geom(a, a->screen_w, a->screen_h);
      set_hot(0);
      redraw(W_EDIT);
    }
    return 1;
  default: break;
  }
  if (d) { set_hot(hot + d); return 1; }

  /* typed characters filter the list; a character is wanted even when the
     filter is full, so that it never reaches the editor as a command */
  if (shown == PICK_FONT && is > 0 && !(e->state & (ControlMask | Mod1Mask)) &&
      (unsigned char)buf[0] >= 0x20 && buf[0] != 0x7f) {
    size_t fl = strlen(filt), l = strlen(buf);
    if (fl + l < sizeof filt) {
      memcpy(filt + fl, buf, l);
      filt[fl + l] = 0;
      hover = -1;
      vis_dirty = 1;
      geom(a, a->screen_w, a->screen_h);
      set_hot(0);
    }
    redraw(W_EDIT);
    return 1;
  }
  return 0;
}

/* --------------------------------------------------------------- drawing */

/* the backing of a row whose item is marked; drawn before its content.
   hover is -1 while the pointer is off an item, so an unmarked row is -1 */
static void
row_back(cairo_t *cr, double y, int id)
{
  if (id >= 0 && (id == hot || id == hover))
    fill_rect(cr, p_x, y, p_w, row_h, &c_hdr_sel);
}

/* the caption line: the panel's name left, its value or hint right */
static void
caption(cairo_t *cr, const char *title, const char *right, const Color *rc,
        const char *hint)
{
  const char *s = right && *right ? right : hint;
  const Color *c = right && *right ? rc : &c_dim;
  double rw;

  draw_text(cr, title, p_x + pad, p_y, p_w - 2 * pad, 0, &c_dim);
  if (!s || !*s) return;
  rw = text_w(cr, s);
  if (rw > p_w - 3 * pad) rw = p_w - 3 * pad;
  draw_text(cr, s, p_x + p_w - pad - rw, p_y, rw + 1, 0, c);
}

/* a group of n chips, its top-left cell at (g_x, gy); `base` is the id of
   the first one and `cur` the id of the one that is in use */
static void
draw_grid(cairo_t *cr, int n, double gy, int base, int cur)
{
  double sw = CHIP;
  unsigned char v[3];

  if (sw <= 2 * HAIR) return;              /* too small to be clickable    */
  for (int i = 0; i < n; i++) {
    double x = g_x + (i % cols_) * cell_ + pad / 2;
    double y = gy + (i / cols_) * row_h + pad / 2;
    int id = base + i;
    Color c;

    if (y + sw < p_y || y > p_y + p_h || x + sw < p_x || x > p_x + p_w)
      continue;                            /* off the panel, so: skip it   */
    chip_rgb(id, v);
    c = (Color){ v[0] / 255.0, v[1] / 255.0, v[2] / 255.0, 1 };
    fill_rect(cr, x, y, sw, sw, &c);
    outline(cr, x, y, sw, sw, HAIR, &c_grid, 0);      /* black on black    */
    if (id == cur)
      outline(cr, x, y, sw, sw, RING, &c_accent, 0);  /* what is in use    */
    if (id == hot)
      outline(cr, x - pad / 2, y - pad / 2, sw + pad, sw + pad,
              HAIR, &c_fg, 0);                        /* where the keys are */
    if (id == hover)
      outline(cr, x - pad / 2, y - pad / 2, sw + pad, sw + pad,
              HAIR, &c_dim, 0);
  }
}

static void
draw_colour(App *a, cairo_t *cr)
{
  unsigned char cur[3], v[3];
  char hex[8], shown_hex[10];
  int cur_id = -1;
  Color cc;

  editor_current_colour(a, hex, (int)sizeof hex);
  hex_rgb8(hex, cur);
  for (int i = 0; i < n_item - 1; i++) {
    chip_rgb(i, v);
    if (v[0] == cur[0] && v[1] == cur[1] && v[2] == cur[2]) {
      cur_id = i;
      break;
    }
  }
  cc = (Color){ cur[0] / 255.0, cur[1] / 255.0, cur[2] / 255.0, 1 };
  snprintf(shown_hex, sizeof shown_hex, "#%s", hex);
  caption(cr, "color", shown_hex, &cc, NULL);

  if (n_doc_c)
    draw_text(cr, "in this document", p_x + pad, y_lbl1, p_w - 2 * pad,
              0, &c_dim);
  draw_grid(cr, n_doc_c, y_doc, 0, cur_id);
  draw_text(cr, "colors", p_x + pad, y_lbl2, p_w - 2 * pad, 0, &c_dim);
  draw_grid(cr, n_ramp_c, y_ramp, n_doc_c, cur_id);

  /* the way to a value that is none of these: the text prompt */
  row_back(cr, y_hex, n_item - 1);
  draw_text(cr, "exact hex value" ELL, p_x + pad, y_hex, p_w - 2 * pad, 0,
            n_item - 1 == hover ? &c_warn : &c_dim);
}

/* one family, set in its own typeface; the UI labels use draw_text() */
static void
draw_fam(App *a, cairo_t *cr, const char *nm, double x, double y, double w,
         int accent)
{
  PangoLayout *l;
  PangoFontDescription *fd;
  int tw, th;

  if (w <= 0 || row_h <= 0) return;
  if (!a->pctx) { draw_text(cr, nm, x, y, w, 0, &c_text); return; }
  l = pango_layout_new(a->pctx);
  fd = pango_font_description_new();
  pango_font_description_set_family(fd, nm);
  pango_font_description_set_absolute_size(fd, 0.62 * row_h * PANGO_SCALE);
  pango_layout_set_font_description(l, fd);
  pango_layout_set_single_paragraph_mode(l, TRUE);
  pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
  pango_layout_set_width(l, (int)(w * PANGO_SCALE + 0.5));  /* round, as in draw_text */
  pango_layout_set_text(l, nm, -1);
  pango_layout_get_pixel_size(l, &tw, &th);
  set_color(cr, accent ? &c_accent : &c_text);
  cairo_move_to(cr, x, y + (row_h - th) / 2);
  pango_cairo_show_layout(cr, l);
  pango_font_description_free(fd);
  g_object_unref(l);                       /* ours; the context is not      */
}

static void
draw_font(App *a, cairo_t *cr)
{
  double total = n_vis * row_h, th, ty;
  char cur[160];
  double pt = 0;
  int first, last;

  editor_current_font(a, cur, (int)sizeof cur, &pt);
  caption(cr, "font", filt, &c_warn, "type to filter");

  /* --- the list, scrolled and clipped to its viewport */
  if (h_list > 0 && row_h > 0) {
    cairo_save(cr);
    cairo_rectangle(cr, p_x, y_list, p_w, h_list);
    cairo_clip(cr);
    first = (int)(scroll / row_h);
    if (first < 0) first = 0;
    last = (int)((scroll + h_list) / row_h) + 1;
    for (int i = first; i <= last && i < n_vis; i++) {
      double y = y_list + i * row_h - scroll;
      int is_cur = same_fam(fam_name(i), cur);
      if (i == hot || i == hover || is_cur)
        fill_rect(cr, p_x, y, p_w, row_h, &c_sel);
      /* a family may be taller than the row it is shown in: the sample
         stays inside its own row and never writes over its neighbours */
      cairo_save(cr);
      cairo_rectangle(cr, p_x, y, p_w, row_h);
      cairo_clip(cr);
      draw_fam(a, cr, fam_name(i), p_x + pad, y, p_w - 2 * pad - TRACK, is_cur);
      cairo_restore(cr);
      if (i == hot) outline(cr, p_x, y, p_w, row_h, HAIR, &c_accent, 0);
    }
    if (!n_vis)
      draw_text(cr, "no font matches", p_x + pad, y_list, p_w - 2 * pad,
                0, &c_err);
    if (total > h_list) {                  /* where in the list we are */
      th = h_list * h_list / total;
      if (th < row_h / 2) th = row_h / 2;
      ty = y_list + (h_list - th) * (scroll / (total - h_list));
      fill_rect(cr, p_x + p_w - pad - TRACK, ty, TRACK, th, &c_dim);
    }
    cairo_restore(cr);
  }

  /* --- the sizes: a size in points, and the prompt for an exact one */
  fill_rect(cr, p_x + pad, y_size - pad / 2, p_w - 2 * pad, HAIR, &c_grid);
  for (int i = 0; i < N_SIZE; i++) {
    char t[16];
    int id = n_vis + i;
    if (id == hot || id == hover)
      fill_rect(cr, p_x + pad + i * size_w, y_size, size_w, row_h, &c_sel);
    snprintf(t, sizeof t, "%.0f", size_pt[i]);
    draw_text(cr, t, p_x + pad + i * size_w, y_size, size_w, 1,
              fabs(size_pt[i] - pt) < 0.51 ? &c_accent : &c_text);
  }
  row_back(cr, y_exact, n_item - 1);
  draw_text(cr, "exact size" ELL, p_x + pad, y_exact, p_w - 2 * pad, 0,
            n_item - 1 == hover ? &c_warn : &c_dim);
}

void
picker_draw(App *a, cairo_t *cr, int w, int h)
{
  if (!shown || !cr || !a || !a->dpy || !a->pctx) return;
  geom(a, w, h);
  if (p_w <= 0 || p_h <= 0) return;
  pango_cairo_update_context(cr, a->pctx);

  /* opaque: no part of the slide may show through the panel */
  fill_rect(cr, p_x, p_y, p_w, p_h, &c_bg);

  cairo_save(cr);
  cairo_rectangle(cr, p_x, p_y, p_w, p_h);
  cairo_clip(cr);                       /* a window smaller than the panel */
  if (shown == PICK_COLOR) draw_colour(a, cr);
  else draw_font(a, cr);
  cairo_restore(cr);

  outline(cr, p_x, p_y, p_w, p_h, lw, &c_accent, 0);   /* fvwm's menus */
}
