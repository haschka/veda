/*
 * panel.c - the Veda slide navigator: a toolbar, the document title, a
 * pinned master row and a scrollable list of slide thumbnails.
 *
 * Clicking a thumbnail selects its slide; pressing and dragging one
 * reorders (an insertion line marks the drop position, the dragged card
 * follows the pointer as a ghost). The toolbar adds, deletes, duplicates
 * and moves slides, toggles master editing and starts the presentation.
 *
 * Thumbnails are cairo image surfaces cached per slide, keyed by slide
 * identity and a cheap content fingerprint, so plain repaints (resize,
 * expose) never re-render. Every structural change goes through undo_push.
 *
 * MIT License.
 */
#include "veda.h"
#include <ctype.h>

/* ---------------------------------------------------------------- layout */

/* Bands, not pixels: all three follow the UI font (bar_h, pad in util.c),
   so a label never runs into the thumbnail under it on any screen. */
#define TITLE_H  (bar_h)        /* document title line under the toolbar  */
#define ROW_LBL  (bar_h)        /* room for the index label above a thumb */
#define ROW_GAP  (2 * pad)      /* gap below a thumbnail                  */
#define THUMB_MIN (bar_h * 1.2)   /* a thumbnail never gets smaller than this  */
#define DRAG_TOL  (bar_h * 0.3)   /* px a press moves before it becomes a drag */
#define BTN_PAD   (bar_h * 0.28)  /* room left and right of a toolbar label    */
#define CARD_LW   (bar_h / 10)    /* the line around a thumbnail card          */

/* ---------------------------------------------------------------- toolbar */

enum { PB_ADD = 0, PB_DEL, PB_DUP, PB_UP, PB_DN, PB_MASTER, PB_SHOW, PB_N };

static const char *pb_lbl[PB_N] = {
  "+ add", "- del", "dup", "<", ">", "master", "show"
};

typedef struct { int id; double x, y, w, h; } Btn;

static Btn btn[PB_N];
static int n_btn;

/* ------------------------------------------------------------- list state */

static double scroll;                 /* list offset, px, >= 0           */
static double thumb_w, thumb_h;       /* thumbnail box                   */
static double row_h, view_y, view_h;  /* row pitch, viewport             */
static int press_idx = -1;            /* row of the running Button1 press */
static double press_y;
static int panning;                   /* middle-button scroll in flight  */
static double pan_y0, pan_s0;

/* ------------------------------------------------------- thumbnail cache */

typedef struct { Slide *s; unsigned fp; cairo_surface_t *sf; } Thumb;

static Thumb *cache;
static int cache_n;

/*
 * Fingerprint of a slide's look: pointer, object count, geometry, colors,
 * text and path lengths. Enough to catch every editor edit; a miss costs
 * one extra repaint of the card, never a wrong picture.
 */
static unsigned
slide_fp(Slide *s)
{
  unsigned long h = 0;
  unsigned u;
  if (!s) return 0;
  h = (unsigned long)(size_t)s;
  h = h * 131 + (unsigned long)s->n;
  h = h * 131 + (unsigned long)(s->has_bg ? 1000000 +
        (long)(s->bg[0] * 997) * 1009 + (long)(s->bg[1] * 997) * 1013 +
        (long)(s->bg[2] * 997) : 0);
  for (int i = 0; i < s->n; i++) {
    Obj *o = s->objs[i];
    h = h * 1315423911UL;
    h += (unsigned long)(long)(o->x * 8) * 31 + (unsigned long)(long)(o->y * 8);
    h += (unsigned long)(long)(o->w * 8) * 17 + (unsigned long)(long)(o->h * 8);
    h += (unsigned long)(long)(o->rot * 256) * 7 + (unsigned long)o->type +
         (unsigned long)o->shape * 5;
    h += (unsigned long)(long)(o->r * 255) * 3 + (unsigned long)(long)(o->g * 255) * 11
       + (unsigned long)(long)(o->b * 255) * 13
       /* the fill is a colour and an alpha of its own, so a wash that
          turns into an outline repaints the card */
       + (unsigned long)(long)(o->fr * 255) * 61 + (unsigned long)(long)(o->fg * 255) * 67
       + (unsigned long)(long)(o->fb * 255) * 71 + (unsigned long)(long)(o->fa * 255) * 73;
    h += (o->text ? (unsigned long)strlen(o->text) * 19 : 0) +
         (o->font ? (unsigned long)strlen(o->font) * 23 : 0) +
         (o->path ? (unsigned long)strlen(o->path) * 29 +
                    (unsigned long)(unsigned char)o->path[0] * 37 : 0);
    h += (unsigned long)(long)(o->stroke_w * 16) * 41 + (unsigned long)o->align * 43 +
         (unsigned long)o->line_up * 47 + (unsigned long)o->rtl * 53;
    if (o->text)
      for (const unsigned char *p = (const unsigned char *)o->text; *p; p++)
        h = h * 33 + *p;
  }
  u = (unsigned)(h ^ (h >> 32) ^ (h >> 17));
  return u ? u : 1;
}

/* the cached thumbnail of s at w x h, re-rendered when the key changed */
static cairo_surface_t *
thumb(App *a, Slide *s, int w, int h, int slot)
{
  Thumb *t;
  unsigned f;
  if (!s) return NULL;
  if (w < 1) w = 1;
  if (h < 1) h = 1;
  if (slot < 0) slot = 0;
  if (slot >= cache_n) {
    int was = cache_n;
    cache_n = slot + 1;
    cache = xrealloc(cache, (size_t)cache_n * sizeof *cache);
    memset(cache + was, 0, (size_t)(cache_n - was) * sizeof *cache);
  }
  t = &cache[slot];
  f = slide_fp(s);
  if (t->s == s && t->fp == f && t->sf &&
      cairo_image_surface_get_width(t->sf) == w &&
      cairo_image_surface_get_height(t->sf) == h)
    return t->sf;
  if (t->sf) cairo_surface_destroy(t->sf);
  t->s = s; t->fp = f;
  t->sf = render_thumb(a, s, w, h);
  return t->sf;
}

/* -------------------------------------------------------------- geometry */

/* height of one UI row of text, for centring small labels */
static double
ui_h(App *a)
{
  static double hgt;
  PangoLayout *lay;
  int w, h;
  if (hgt > 0) return hgt;
  if (!a->pctx) return bar_h;
  lay = pango_layout_new(a->pctx);
  if (a->ui_font) pango_layout_set_font_description(lay, a->ui_font);
  pango_layout_set_text(lay, "Hgp", -1);
  pango_layout_get_pixel_size(lay, &w, &h);
  g_object_unref(lay);
  hgt = h > 1 ? h : bar_h;
  return hgt;
}

/* draw_text lays out a bar_h-tall box; this puts the text top at y */
static double
lb(App *a, cairo_t *cr, const char *s, double x, double y, double w,
   int align, const Color *c)
{
  return draw_text(cr, s, x, y - (bar_h - ui_h(a)) / 2, w, align, c);
}

/* thumb / row / viewport geometry; the master row costs one row_h */
static void
layout(App *a)
{
  Doc *d = &a->doc;
  double w = a->panel_w, h = a->panel_h, r, avail;
  thumb_w = w - 2 * pad;
  if (thumb_w < THUMB_MIN) thumb_w = THUMB_MIN;
  r = d->w > 0 && d->h > 0 ? d->h / d->w : SLIDE_H / SLIDE_W;
  thumb_h = thumb_w * r;
  if (thumb_h < THUMB_MIN / 2) thumb_h = THUMB_MIN / 2;
  row_h = ROW_LBL + thumb_h + ROW_GAP;

  /*
   * Above the list sit the title line, the toolbar and the pinned master row
   * - one whole row_h. A card as wide as the window is then taller than what
   * is left, and the list shows nothing at all, so the thumbnails give way
   * until the room below really holds one and a half rows. Both edges shrink
   * together, which keeps the slide's proportions.
   */
  avail = h - 2 * bar_h - TITLE_H;               /* master row + the list   */
  if (row_h * 2.5 > avail && thumb_h > THUMB_MIN / 2) {
    thumb_h = avail / 2.5 - ROW_LBL - ROW_GAP;
    if (thumb_h < THUMB_MIN / 2) thumb_h = THUMB_MIN / 2;
    thumb_w = thumb_h / r;
    row_h = ROW_LBL + thumb_h + ROW_GAP;
  }
  view_y = bar_h + TITLE_H + row_h;             /* +1: the master row */
  view_h = avail - row_h;
  if (view_h < 0) view_h = 0;
}

static void
clamp_scroll(App *a)
{
  double maxs = a->doc.n * row_h - view_h;
  if (maxs < 0) maxs = 0;
  if (scroll < 0) scroll = 0;
  if (scroll > maxs) scroll = maxs;
}

/* slide row under a window y, -1 outside the list */
static int
idx_at(double y)
{
  int i;
  if (row_h <= 0 || view_h <= 0 || y < view_y || y >= view_y + view_h)
    return -1;
  i = (int)floor((y - view_y + scroll) / row_h);
  return i;
}

/* make room on screen for the current slide */
static void
scroll_to_cur(App *a)
{
  double top = a->cur * row_h, bot = top + row_h;
  if (view_h <= 0) return;
  if (top < scroll) scroll = top;
  if (bot > scroll + view_h) scroll = bot - view_h;
  clamp_scroll(a);
}

static void
select_slide(App *a, int i)
{
  if (i < 0) i = 0;
  if (i > a->doc.n - 1) i = a->doc.n - 1;
  a->cur = i;
  a->sel = -1;
  a->editing = 0;
  scroll_to_cur(a);
}

/* ------------------------------------------------------- slide structure */

/* the model has no slide-array editor, so the panel owns one */
static void
doc_put(Doc *d, Slide *s, int at)
{
  if (d->n == d->cap) {
    d->cap = d->cap ? d->cap * 2 : 8;
    d->slides = xrealloc(d->slides, (size_t)d->cap * sizeof *d->slides);
  }
  if (at < 0 || at > d->n) at = d->n;
  memmove(d->slides + at + 1, d->slides + at,
          (size_t)(d->n - at) * sizeof *d->slides);
  d->slides[at] = s;
  d->n++;
}

static Slide *
doc_take(Doc *d, int at)
{
  Slide *s;
  if (at < 0 || at >= d->n) return NULL;
  s = d->slides[at];
  memmove(d->slides + at, d->slides + at + 1,
          (size_t)(d->n - at - 1) * sizeof *d->slides);
  d->n--;
  return s;
}

static void
add_slide(App *a)
{
  Doc *d = &a->doc;
  int at = a->cur + 1;
  if (a->edit_master) a->edit_master = 0;
  undo_push(a);
  doc_put(d, slide_new(), at);
  a->doc.dirty = 1;
  select_slide(a, at);
  msg(a, &c_ok, "added slide %d", a->cur + 1);
}

static void
del_slide(App *a)
{
  Doc *d = &a->doc;
  if (d->n <= 1) { msg(a, &c_err, "last slide"); return; }
  if (a->edit_master) { msg(a, &c_err, "editing the master: pick a slide first"); return; }
  undo_push(a);
  slide_free(doc_take(d, a->cur));
  d->dirty = 1;
  select_slide(a, a->cur);
  msg(a, &c_ok, "slide deleted");
}

/* deep copy; the objects keep their ids, so they morph against the origin */
static void
dup_slide(App *a)
{
  Doc *d = &a->doc;
  Slide *s = d->n && a->cur >= 0 && a->cur < d->n ? d->slides[a->cur] : NULL;
  Slide *c;
  int at;
  if (!s) { msg(a, &c_err, "no slide to duplicate"); return; }
  if (a->edit_master) a->edit_master = 0;
  undo_push(a);
  c = slide_new();
  c->has_bg = s->has_bg;
  c->bg[0] = s->bg[0]; c->bg[1] = s->bg[1]; c->bg[2] = s->bg[2];
  for (int i = 0; i < s->n; i++)
    slide_add(c, obj_copy(s->objs[i], 1), -1);
  at = a->cur + 1;
  doc_put(d, c, at);
  d->dirty = 1;
  select_slide(a, at);
  msg(a, &c_ok, "slide duplicated (objects keep ids - move them to morph)");
}

/* swap the current slide with its neighbour (dir -1 / +1) */
static void
move_slide(App *a, int dir)
{
  Doc *d = &a->doc;
  int i = a->cur, j = i + dir;
  Slide *t;
  if (i < 0 || i >= d->n) return;
  if (j < 0 || j >= d->n) { msg(a, &c_dim, "already %s", dir < 0 ? "first" : "last"); return; }
  undo_push(a);
  t = d->slides[i]; d->slides[i] = d->slides[j]; d->slides[j] = t;
  a->doc.dirty = 1;
  a->cur = j;
  scroll_to_cur(a);
  msg(a, &c_ok, "slide moved to %d", j + 1);
}

static void
toggle_master(App *a)
{
  a->edit_master = !a->edit_master;
  msg(a, &c_master, a->edit_master ? "editing the master slide"
                                   : "editing slides");
}

/* ---------------------------------------------------------------- drawing */

static void
draw_toolbar(App *a, cairo_t *cr, double W)
{
  double x = pad, sw, mw, sx, mx, bp = BTN_PAD;
  n_btn = 0;
  fill_rect(cr, 0, 0, W, bar_h, &c_bg2);
  sw = text_w(cr, pb_lbl[PB_SHOW]) + 2 * bp, sx = W - pad - sw;
  mw = text_w(cr, pb_lbl[PB_MASTER]) + 2 * bp, mx = sx - pad - mw;
  /* A narrow panel must not eat buttons: pack them tighter until they
     all fit, and only drop one when even that is too tight. */
  for (;;) {
    double need = 0;
    for (int i = 0; i <= PB_DN; i++)
      need += text_w(cr, pb_lbl[i]) + 2 * bp;
    if (need <= mx - 2 * pad || bp <= bar_h * 0.1)
      break;
    bp *= 0.75;
  }
  for (int i = 0; i <= PB_DN; i++) {
    double bw = text_w(cr, pb_lbl[i]) + 2 * bp;
    if (x + bw > mx - pad) break;                    /* no room left */
    btn[n_btn++] = (Btn){ i, x, 0, bw, bar_h };
    draw_text(cr, pb_lbl[i], x + bp, 0, bw - 2 * bp, 0, &c_text);
    x += bw;
  }
  if (mx > x + pad) {
    btn[n_btn++] = (Btn){ PB_MASTER, mx, 0, mw, bar_h };
    if (a->edit_master) fill_rect(cr, mx, 0, mw, bar_h, &c_sel);
    draw_text(cr, pb_lbl[PB_MASTER], mx + bp, 0, mw - 2 * bp, 0,
              a->edit_master ? &c_master : &c_text);
  }
  if (sx > mx + pad) {
    btn[n_btn++] = (Btn){ PB_SHOW, sx, 0, sw, bar_h };
    draw_text(cr, pb_lbl[PB_SHOW], sx + bp, 0, sw - 2 * bp, 0, &c_text);
  }
}

static void
draw_card(App *a, cairo_t *cr, Slide *s, int i, int slot, double y)
{
  const Color *bd, *lb_c;
  int cur = i >= 0 && i == a->cur;
  cairo_surface_t *sf;
  char num[16];
  if (!s) return;
  if (i < 0) { bd = lb_c = &c_master; snprintf(num, sizeof num, "MASTER"); }
  else if (cur) { bd = &c_accent; lb_c = &c_fg; snprintf(num, sizeof num, "%02d", i + 1); }
  else { bd = &c_frame; lb_c = &c_dim; snprintf(num, sizeof num, "%02d", i + 1); }
  lb(a, cr, num, pad, y, thumb_w, 0, lb_c);
  sf = thumb(a, s, (int)thumb_w, (int)thumb_h, slot < 0 ? 0 : slot);
  if (sf) {
    cairo_save(cr);
    cairo_set_source_surface(cr, sf, floor(pad), floor(y + ROW_LBL));
    cairo_paint(cr);
    cairo_restore(cr);
  }
  outline(cr, pad, y + ROW_LBL, thumb_w, thumb_h, CARD_LW, bd, 0);
}

void
panel_draw(App *a)
{
  Doc *d = &a->doc;
  int W = a->panel_w, H = a->panel_h;
  double lh, ty, rw, lx;
  cairo_t *cr;

  if (!a->dpy || !a->win_panel) return;
  layout(a);
  clamp_scroll(a);
  if (cache_n > d->n + 1) {          /* the doc shrank: free dead slots */
    for (int i = d->n + 1; i < cache_n; i++)
      if (cache[i].sf) cairo_surface_destroy(cache[i].sf), cache[i].sf = NULL;
    cache_n = d->n + 1;
  }

  cr = buf_begin(a, a->win_panel, WB_PANEL, W, H);
  if (!cr) return;
  if (a->pctx) pango_cairo_update_context(cr, a->pctx);
  fill_rect(cr, 0, 0, W, H, &c_bg);

  /* --- master row, pinned below the title line; slot n keeps its card */
  draw_card(a, cr, d->master, -1, d->n, bar_h + TITLE_H);

  /* --- slide list, scrolled and clipped to the viewport */
  cairo_save(cr);
  cairo_rectangle(cr, 0, view_y, W, view_h);
  cairo_clip(cr);
  for (int i = 0; i < d->n; i++) {
    double y = view_y + i * row_h - scroll;
    if (y + row_h < view_y || y > view_y + view_h) continue;
    draw_card(a, cr, d->slides[i], i, i, y);
  }
  if (a->thumb_drag && a->thumb_from >= 0 && a->thumb_from < d->n) {
    double ly = view_y + a->thumb_to * row_h - scroll;   /* drop line */
    cairo_surface_t *ghost = thumb(a, d->slides[a->thumb_from],
                                   (int)thumb_w, (int)thumb_h, a->thumb_from);
    fill_rect(cr, pad, ly - 1, thumb_w, 2, &c_accent);
    if (ghost) {
      ly = a->thumb_y - thumb_h / 2;              /* ghost at the pointer */
      cairo_save(cr);
      cairo_set_source_surface(cr, ghost, floor(pad), floor(ly));
      cairo_paint_with_alpha(cr, 0.7);
      cairo_restore(cr);
      outline(cr, pad, ly, thumb_w, thumb_h, CARD_LW, &c_accent, 0);
    }
  }
  cairo_restore(cr);

  /* --- title line: file name left, slide count right */
  lh = ui_h(a);
  ty = bar_h + (TITLE_H - lh) / 2;
  {
    const char *base = d->path[0] ? strrchr(d->path, '/') : NULL;
    char name[PATH_MAX + 2], cnt[32];
    base = base ? base + 1 : (d->path[0] ? d->path : "untitled");
    snprintf(name, sizeof name, "%s%s", base, d->dirty ? "*" : "");
    if (d->n == 1) snprintf(cnt, sizeof cnt, "%d slide", d->n);
    else snprintf(cnt, sizeof cnt, "%d slides", d->n);
    rw = text_w(cr, cnt);
    lx = W - pad - rw;
    lb(a, cr, name, pad, ty, lx - 2 * pad, 0, &c_dim);
    lb(a, cr, cnt, lx, ty, rw + 1, 0, &c_dim);
  }

  /* --- bars */
  draw_toolbar(a, cr, W);
  msg_bar_draw(a, cr, 0, H - bar_h, W);

  cairo_destroy(cr);
  buf_end(a, WB_PANEL);
}

/* ---------------------------------------------------------------- actions */

static int
btn_at(double x, double y)
{
  for (int i = 0; i < n_btn; i++)
    if (x >= btn[i].x && x < btn[i].x + btn[i].w &&
        y >= btn[i].y && y < btn[i].y + btn[i].h) return btn[i].id;
  return -1;
}

/* ------------------------------------------------------- reorder by drag */

static void
begin_thumb_drag(App *a, double y)
{
  a->thumb_from = press_idx;                      /* first real move */
  a->thumb_to = press_idx;
  a->thumb_drag = 1;
  a->drag = DRAG_THUMB;
  a->thumb_y = y;
}

/* a row press that was never moved selects; a moved one reorders */
static void
end_thumb_drag(App *a)
{
  Doc *d = &a->doc;
  int from = a->thumb_from, at, slot = a->thumb_to;
  Slide *s;

  a->thumb_drag = 0;
  a->thumb_from = a->thumb_to = -1;
  a->drag = DRAG_NONE;
  if (from < 0 || from >= d->n) {                 /* a click: select */
    if (press_idx >= 0 && press_idx < d->n) select_slide(a, press_idx);
    press_idx = -1;
    redraw(W_EDIT | W_PANEL);
    return;
  }
  at = slot > from ? slot - 1 : slot;             /* index after removal */
  press_idx = -1;
  if (at < 0) at = 0;
  if (at > d->n - 1) at = d->n - 1;
  if (at == from) {
    select_slide(a, from);
    redraw(W_EDIT | W_PANEL);
    return;
  }
  undo_push(a);
  s = doc_take(d, from);
  doc_put(d, s, at);
  d->dirty = 1;
  a->sel = -1; a->editing = 0;
  a->cur = at;
  msg(a, &c_ok, "slide moved to %d", at + 1);
  redraw(W_EDIT | W_PANEL);
}

/* ----------------------------------------------------------------- inputs */

void
panel_button(App *a, XButtonEvent *e, int press)
{
  Doc *d = &a->doc;
  int H = a->panel_h;

  layout(a);

  if (!press) {                                   /* finish a drag */
    if (a->thumb_drag) { end_thumb_drag(a); return; }
    if (panning) {
      panning = 0;
      if (a->drag == DRAG_PAN) a->drag = DRAG_NONE;
    }
    return;
  }

  /* wheel: scroll the list */
  if (e->button >= 4 && e->button <= 7) {
    int up = e->button == 4 || e->button == 6;
    scroll += (up ? -1 : 1) * row_h * 0.5;
    clamp_scroll(a);
    redraw(W_PANEL);
    return;
  }

  if (e->y < bar_h) {                             /* toolbar eats presses */
    if (e->button == Button1) {
      int id = btn_at(e->x, e->y);
      if (id < 0) return;
      switch (id) {
      case PB_ADD:    add_slide(a); break;
      case PB_DEL:    del_slide(a); break;
      case PB_DUP:    dup_slide(a); break;
      case PB_UP:     move_slide(a, -1); break;
      case PB_DN:     move_slide(a, 1); break;
      case PB_MASTER: toggle_master(a); break;
      case PB_SHOW:   present_enter(a, a->cur); return;
      default: return;
      }
      redraw(W_EDIT | W_PANEL);
    }
    return;
  }
  if (e->y >= H - bar_h) return;                  /* the message bar */
  if (e->y < bar_h + TITLE_H) return;             /* title line */
  if (e->y < view_y) {                            /* pinned master row */
    if (e->button == Button1 && d->master) {
      toggle_master(a);
      redraw(W_EDIT | W_PANEL);
    }
    return;
  }
  if (e->y >= view_y + view_h) return;             /* below the list */

  if (e->button == Button2) {                     /* middle drags scroll */
    panning = 1;
    a->drag = DRAG_PAN;
    pan_y0 = e->y;
    pan_s0 = scroll;
    return;
  }
  if (e->button == Button1) {
    int i = idx_at(e->y);
    if (i < 0 || i >= d->n) {                     /* empty area: scroll */
      panning = 1;
      a->drag = DRAG_PAN;
      pan_y0 = e->y;
      pan_s0 = scroll;
      return;
    }
    press_idx = i;                                /* arm a thumb drag */
    press_y = e->y;
    a->thumb_drag = 1;
    a->thumb_from = -1;
    a->thumb_to = -1;
    a->thumb_y = e->y;
  }
}

void
panel_motion(App *a, XMotionEvent *e)
{
  Doc *d = &a->doc;
  double y = e->y;

  if (panning) {
    scroll = pan_s0 - (y - pan_y0);
    clamp_scroll(a);
    redraw(W_PANEL);
    return;
  }
  if (!a->thumb_drag) return;
  a->thumb_y = y;
  if (a->thumb_from < 0) {
    if (fabs(y - press_y) < DRAG_TOL) return;     /* still a click */
    begin_thumb_drag(a, y);
    redraw(W_PANEL);
  }
  if (d->n > 0 && row_h > 0 && view_h > 0) {
    double rel = (y - view_y + scroll) / row_h;
    int r = (int)floor(rel);
    if (r < 0) r = 0;
    if (r > d->n - 1) r = d->n - 1;
    a->thumb_to = rel - r < 0.5 ? r : r + 1;      /* insertion slot */
  }
  redraw(W_PANEL);
}

void
panel_key(App *a, XKeyEvent *e)
{
  Doc *d = &a->doc;
  char buf[32];
  KeySym ks = NoSymbol;
  int n, ctrl, k = 0, step = 0;

  if (e->type != KeyPress || a->prompt_on) return;   /* util.c owns it */
  n = im_lookup(a, e, buf, (int)sizeof buf - 1, &ks);
  if (n < 0) { buf[0] = 0; n = 0; }
  if (ks == NoSymbol && n <= 0) return;
  ctrl = e->state & ControlMask;
  k = ks < 128 ? tolower((int)ks) : 0;
  if (ctrl && !k && n > 0 && (unsigned char)buf[0] >= 1 &&
      (unsigned char)buf[0] <= 26)
    k = 'a' + buf[0] - 1;

  switch (ks) {
  case XK_Up:    step = -1; break;
  case XK_Down:  step =  1; break;
  case XK_Prior: step = -3; break;
  case XK_Next:  step =  3; break;
  case XK_Delete: case XK_BackSpace:
    if (d->n) del_slide(a);
    redraw(W_EDIT | W_PANEL);
    return;
  case XK_Return: case XK_KP_Enter:
    present_enter(a, a->cur);
    redraw(W_EDIT | W_PANEL);
    return;
  default:
    break;
  }
  if (step) {
    if (a->edit_master) a->edit_master = 0;       /* arrows pick slides */
    if (a->cur < 0) a->cur = 0;
    if (a->cur > d->n - 1) a->cur = d->n - 1;
    select_slide(a, a->cur + step);
    redraw(W_EDIT | W_PANEL);
    return;
  }

  if (ctrl) {
    if (k == 'd') dup_slide(a);
    else return;          /* Ctrl+N stays the global "new presentation" */
    redraw(W_EDIT | W_PANEL);
    return;
  }
  if (k == 'n') {                       /* a new blank slide */
    add_slide(a);
    redraw(W_EDIT | W_PANEL);
    return;
  }
  if (k == 'm') {
    toggle_master(a);
    redraw(W_EDIT | W_PANEL);
    return;
  }
  /* Escape drops a running thumb drag; anything else is not ours */
  if (ks == XK_Escape && a->thumb_drag) {
    a->thumb_drag = 0;
    a->thumb_from = a->thumb_to = -1;
    press_idx = -1;
    a->drag = DRAG_NONE;
    redraw(W_PANEL);
    return;
  }
}

/*
 * main.c owns the open / save flow and answers its prompts itself; the
 * panel opens none, so an accepted value is simply nothing to report.
 */
void
panel_prompt_accept(App *a, const char *val)
{
  (void)val;
  msg(a, &c_dim, "%s", "");
  redraw(W_PANEL);
}
