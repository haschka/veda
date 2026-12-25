/*
 * editor.c - the Veda canvas window: tools, selection, move / resize /
 * rotate with snapping smart guides, inline text editing, zoom, pan.
 *
 * Coordinates: the model and render.c work in slide units; window pixels
 * are slide units scaled by the view factor k and offset by the slide box
 * (view / s2w / w2s). Overlays are converted back to window pixels, so
 * guides, handles and labels keep a constant size on screen.
 *
 * a->orig holds the geometry snapshot of the dragged object
 * (x y w h rot) for DRAG_MOVE / DRAG_RESIZE / DRAG_ROTATE and the
 * (panx pany) pair for DRAG_PAN; the origin of DRAG_CREATE lives in
 * create_x0 / create_y0.
 *
 * MIT License.
 */
#include "veda.h"
#include <ctype.h>

#define N_GUIDE  6        /* width of App.gx / App.gy        */
#define N_TGT    96       /* snap targets collected per axis */
#define DBL_MS   400      /* double click window, ms         */

/* mouse wheel buttons: 4 up 5 down 6 left 7 right */
#define WHEEL_MIN 4
#define WHEEL_MAX 7

/* ---------------------------------------------------------------- toolbar */

/* the buttons themselves live in the tools window (tools.c); the editor
   only maps commands (editor_action) and the tool -> shape table below */

/* tool -> shape; only TOOL_RECT .. TOOL_STAR are read */
static const ShapeKind tool_shape[] = {
  [TOOL_RECT] = SHAPE_RECT, [TOOL_RRECT] = SHAPE_RRECT,
  [TOOL_ELLIPSE] = SHAPE_ELLIPSE, [TOOL_LINE] = SHAPE_LINE,
  [TOOL_ARROW] = SHAPE_ARROW, [TOOL_TRI] = SHAPE_TRI, [TOOL_STAR] = SHAPE_STAR
};
static const char *shape_nm[] = { "rect", "ellipse", "line", "arrow",
  "rounded rect", "triangle", "star" };

/* what the running prompt feeds when it is accepted */
enum { PM_NONE = 0, PM_IMG, PM_SVG, PM_FONT, PM_SIZE, PM_CLR, PM_STROKE,
       PM_DURATION };

static int pending;                   /* PM_*, set at prompt_begin time   */
static double create_x0, create_y0;   /* DRAG_CREATE origin, slide units  */
static double pan_px, pan_py;         /* DRAG_PAN origin, window pixels   */
static double rz_lx, rz_ly;           /* DRAG_RESIZE press point, local   */
static double rot_a0;                 /* DRAG_ROTATE press angle          */
static int undo_live;                 /* undo already taken for the drag  */
static Time dbl_t;                    /* last click, for double clicks    */
static double dbl_x, dbl_y;

/* the picker defaults for the next object, see the end of this file */
static void use_defaults(Obj *o);

/* ------------------------------------------------------------------ model */

Slide *
editor_slide(App *a)
{
  if (a->edit_master) return a->doc.master;
  if (a->cur < 0 || a->cur >= a->doc.n) return NULL;
  return a->doc.slides[a->cur];
}

/* the slide the cursor is on, also while the master is being edited */
static Slide *
cur_slide(App *a)
{
  if (a->cur < 0 || a->cur >= a->doc.n) return NULL;
  return a->doc.slides[a->cur];
}

Obj *
editor_sel(App *a)
{
  Slide *s = editor_slide(a);
  if (a->sel < 0 || !s) return NULL;
  if (a->sel >= s->n) { a->sel = -1; return NULL; }
  return s->objs[a->sel];
}

/* ------------------------------------------------------------------- view */

/* the help pane on the right of the canvas: about 46 characters */
double
editor_help_w(App *a)
{
  return a->help ? round(fmin(fmax(char_w * 46, a->screen_w * 0.3),
                              a->screen_w * 0.45)) : 0;
}

/* scale k plus the window position of the slide origin. The canvas runs
   from the top bar to the bottom bar, and to the help pane when it is
   open. The slide is always centered in it: free view and zooming start
   from there and move it away again. */
static void
view(App *a, double *ox, double *oy, double *k)
{
  Doc *d = &a->doc;
  double ch = a->screen_h - 2 * bar_h, cw = a->screen_w - editor_help_w(a);
  double kw, kh;

  *k = a->zoom > 0 ? a->zoom : 0.5;
  if (d->w > 0 && d->h > 0) {
    if (a->view_fit) {
      double m = bar_h * 2.25;      /* breathing room, in lines of UI text  */
      kw = (cw - m) / d->w;
      kh = (ch - m) / d->h;
      *k = kw < kh ? kw : kh;
      if (*k <= 0) *k = 0.05;
    }
    *ox = (cw - d->w * *k) / 2;
    *oy = bar_h + (ch - d->h * *k) / 2;
    return;
  }
  *ox = 0; *oy = 0;
}

double
editor_effective_zoom(App *a)
{
  double ox, oy, k;
  view(a, &ox, &oy, &k);
  return k;
}

static void
s2w(App *a, double sx, double sy, double *wx, double *wy)
{
  double ox, oy, k, px = 0, py = 0;
  view(a, &ox, &oy, &k);
  if (!a->view_fit) { px = a->panx; py = a->pany; }
  *wx = ox + (sx - px) * k;
  *wy = oy + (sy - py) * k;
}

static void
w2s(App *a, double wx, double wy, double *sx, double *sy)
{
  double ox, oy, k, px = 0, py = 0;
  view(a, &ox, &oy, &k);
  if (!a->view_fit) { px = a->panx; py = a->pany; }
  *sx = (wx - ox) / k + px;
  *sy = (wy - oy) / k + py;
}

static int
in_slide(App *a, double x, double y)
{
  return x >= 0 && y >= 0 && x <= a->doc.w && y <= a->doc.h;
}

/* leave fit mode without moving the slide: free panning needs it */
static void
unfit(App *a)
{
  double ox, oy, k, ox2, oy2;

  if (!a->view_fit) return;
  view(a, &ox, &oy, &k);
  a->zoom = k;
  a->view_fit = 0;
  view(a, &ox2, &oy2, &k);           /* the origin of the free view */
  a->panx = (ox2 - ox) / k;          /* pan counts from there on    */
  a->pany = (oy2 - oy) / k;
}

/* zoom so that the slide point under the pointer stays put */
static void
zoom_at(App *a, double wx, double wy, double f)
{
  double ox, oy, k, nk, sx, sy, ox2, oy2;

  view(a, &ox, &oy, &k);
  nk = k * f;
  if (nk < 0.05) nk = 0.05;
  if (nk > 8) nk = 8;
  if (nk == k) return;
  sx = (wx - ox) / k + (a->view_fit ? 0 : a->panx);
  sy = (wy - oy) / k + (a->view_fit ? 0 : a->pany);
  a->view_fit = 0;
  a->zoom = nk;
  view(a, &ox2, &oy2, &nk);          /* centered origin at the new zoom */
  a->panx = sx - (wx - ox2) / nk;    /* the point under the pointer stays */
  a->pany = sy - (wy - oy2) / nk;
}

/* ---------------------------------------------------------------- geometry */

/* box-local point -> slide units (rotation is around the box center) */
static void
to_slide(Obj *o, double lx, double ly, double *sx, double *sy)
{
  double cx = o->x + o->w / 2, cy = o->y + o->h / 2;
  double c = cos(o->rot), s = sin(o->rot);
  double dx = lx - cx, dy = ly - cy;
  *sx = cx + dx * c - dy * s;
  *sy = cy + dx * s + dy * c;
}

/* slide units -> the same point in the unrotated box frame */
static void
to_local(Obj *o, double sx, double sy, double *lx, double *ly)
{
  double cx = o->x + o->w / 2, cy = o->y + o->h / 2;
  double c = cos(o->rot), s = sin(o->rot);
  double dx = sx - cx, dy = sy - cy;
  *lx = cx + dx * c + dy * s;
  *ly = cy - dx * s + dy * c;
}

static void
guide_add(double *g, int *n, double v)
{
  for (int i = 0; i < *n; i++)
    if (fabs(g[i] - v) < 0.25) return;
  if (*n < N_GUIDE) g[(*n)++] = v;
}

/* slide edges, the slide center and the edges of every other object; the
   edges are the ones you SEE, so a text object contributes its letters */
static void
snap_targets(App *a, Slide *s, Obj *self, double *tx, double *ty,
             int *nx, int *ny)
{
  double bb[4];
  *nx = *ny = 0;
  tx[(*nx)++] = 0; tx[(*nx)++] = a->doc.w / 2; tx[(*nx)++] = a->doc.w;
  ty[(*ny)++] = 0; ty[(*ny)++] = a->doc.h / 2; ty[(*ny)++] = a->doc.h;
  for (int i = 0; i < s->n && *nx + 3 <= N_TGT && *ny + 3 <= N_TGT; i++) {
    if (s->objs[i] == self) continue;
    obj_ink_bbox(s->objs[i], bb);
    tx[(*nx)++] = bb[0]; tx[(*nx)++] = (bb[0] + bb[2]) / 2; tx[(*nx)++] = bb[2];
    ty[(*ny)++] = bb[1]; ty[(*ny)++] = (bb[1] + bb[3]) / 2; ty[(*ny)++] = bb[3];
  }
}

/* snap the three candidate edges (near / center / far) of one axis */
static int
snap_axis(const double *t, int n, double e0, double ec, double e1,
          double tol, double *adj, double *line)
{
  double c[3] = { e0, ec, e1 }, best = tol + 1, d, pick = 0, at = 0;
  *adj = 0;
  for (int j = 0; j < 3; j++)
    for (int i = 0; i < n; i++) {
      d = t[i] - c[j];
      if (fabs(d) < best) best = fabs(d), pick = d, at = t[i];
    }
  if (best > tol) return 0;
  *adj = pick; *line = at;
  return 1;
}

/* snap a single edge (resize) */
static int
snap_one(const double *t, int n, double e, double tol, double *adj, double *line)
{
  double best = tol + 1, d, pick = 0, at = 0;
  *adj = 0;
  for (int i = 0; i < n; i++) {
    d = t[i] - e;
    if (fabs(d) < best) best = fabs(d), pick = d, at = t[i];
  }
  if (best > tol) return 0;
  *adj = pick; *line = at;
  return 1;
}

/*
 * Gaps to the nearest neighbour on each side: 0 left, 1 right, 2 above,
 * 3 below. want is a mask of the sides to measure (the axis that did not
 * snap). dist < 0 means nothing to show, dist_ids -1 = slide edge.
 *
 * A neighbour only counts when it faces us: it has to overlap the selection
 * on the axis we measure across. Measuring to whatever object happens to be
 * nearest made the number say something about two objects that were nowhere
 * near each other, which is exactly what a read-out must not do.
 */
static void
measure_gaps(App *a, Slide *s, Obj *self, int want)
{
  double bb[4], nb[4];
  obj_ink_bbox(self, bb);
  for (int k = 0; k < 4; k++) {
    int left = k == 0 || k == 2, id = -2;
    double se = k == 0 ? bb[0] : k == 1 ? bb[2] : k == 2 ? bb[1] : bb[3];
    double best = left ? -1e18 : 1e18, slid;
    double lo = k < 2 ? bb[1] : bb[0], hi = k < 2 ? bb[3] : bb[2];
    double face = (lo < hi ? hi - lo : 1) * 0.02;   /* touching is facing */
    if (!(want & (1 << k))) { a->dist[k] = -1; a->dist_ids[k] = -2; continue; }
    for (int i = 0; i < s->n; i++) {
      double v, o0, o1;
      if (s->objs[i] == self) continue;
      obj_ink_bbox(s->objs[i], nb);
      o0 = k < 2 ? nb[1] : nb[0];
      o1 = k < 2 ? nb[3] : nb[2];
      if (o1 < lo - face || o0 > hi + face) continue;
      v = k < 2 ? (left ? nb[2] : nb[0]) : (left ? nb[3] : nb[1]);
      if (left ? (v <= se && v > best) : (v >= se && v < best)) best = v, id = i;
    }
    slid = k == 0 || k == 2 ? 0 : k == 1 ? a->doc.w : a->doc.h;
    if (id == -2 && (left ? slid <= se : slid >= se)) best = slid, id = -1;
    /* under one slide unit the two are against each other: printing "0"
       for 0.4 and for 0.0 the same way made the number look broken */
    a->dist[k] = id == -2 || fabs(se - best) < 1.0 ? -1 : fabs(se - best);
    a->dist_ids[k] = id;
    if (a->dist[k] >= 0) a->has_dist = 1;
  }
}

/* topmost object under a slide point, -1 for none */
static int
hit_top(Slide *s, double x, double y)
{
  for (int i = s->n - 1; i >= 0; i--)
    if (obj_hit(s->objs[i], x, y)) return i;
  return -1;
}

/* handle of o close to a window point, rotate first; -1 for none */
static int
handle_at(App *a, Obj *o, double wx, double wy)
{
  double p[N_HANDLES][2], qx, qy, d, best = HANDLE_PX + pad;
  int i, hit = -1;
  obj_handle_pts(o, p);
  s2w(a, p[H_ROTATE][0], p[H_ROTATE][1], &qx, &qy);
  if (hypot(wx - qx, wy - qy) <= HANDLE_PX + pad) return H_ROTATE;
  for (i = 0; i < 8; i++) {
    s2w(a, p[i][0], p[i][1], &qx, &qy);
    d = hypot(wx - qx, wy - qy);
    if (d <= HANDLE_PX + pad && d < best) best = d, hit = i;
  }
  return hit;
}

/* 1em of a font description, in slide units */
static double
em_hint(const char *font)
{
  PangoFontDescription *fd =
    pango_font_description_from_string(font ? font : "Sans 24");
  double sz = pango_font_description_get_size(fd) / (double)PANGO_SCALE;
  pango_font_description_free(fd);
  return sz > 0 ? sz : 24;
}

/* -------------------------------------------------------------- mutations */

static void
ask(App *a, int kind, const char *label, const char *init)
{
  pending = kind;
  a->prompt_win = W_EDIT;
  prompt_begin(a, ACT_EDITOR, label, init ? init : "");
  if (kind == PM_IMG || kind == PM_SVG) {
    a->prompt_complete = CMP_FILES;
    prompt_refresh(a);
  }
}

/* prompt for a font / size / color / outline width of the selection */
static void
ask_obj(App *a, int kind)
{
  Obj *o = editor_sel(a);
  char init[256] = "";
  if (!o) { msg(a, &c_err, "nothing selected"); return; }
  if (kind != PM_CLR && kind != PM_STROKE && o->type != OBJ_TEXT) {
    msg(a, &c_err, "select a text object");
    return;
  }
  if (kind == PM_STROKE && o->type != OBJ_SHAPE) {
    msg(a, &c_err, "select a shape");
    return;
  }
  if (kind == PM_FONT && o->font) snprintf(init, sizeof init, "%s", o->font);
  if (kind == PM_SIZE) snprintf(init, sizeof init, "%g", em_hint(o->font));
  if (kind == PM_STROKE) snprintf(init, sizeof init, "%g", o->stroke_w);
  if (kind == PM_CLR)
    snprintf(init, sizeof init, "#%02x%02x%02x",
             (int)(o->r * 255), (int)(o->g * 255), (int)(o->b * 255));
  ask(a, kind, kind == PM_FONT ? "font" : kind == PM_SIZE ? "size"
      : kind == PM_STROKE ? "outline width" : "color #rrggbb", init);
}

static void
del_sel(App *a)
{
  Slide *s = editor_slide(a);
  if (!s || !editor_sel(a)) { msg(a, &c_err, "nothing selected"); return; }
  undo_push(a);
  obj_free(slide_del(s, a->sel));
  a->sel = -1; a->editing = 0; a->drag = DRAG_NONE;
  a->doc.dirty = 1;
  msg(a, &c_ok, "deleted");
}

/* duplicate on the same slide, nudged by 16 units */
static void
dup_sel(App *a)
{
  Slide *s = editor_slide(a);
  Obj *o = editor_sel(a), *c;
  if (!s || !o) { msg(a, &c_err, "nothing selected"); return; }
  undo_push(a);
  c = obj_copy(o, 0);
  c->x += 16; c->y += 16;
  slide_add(s, c, a->sel + 1);
  a->sel++;
  a->doc.dirty = 1;
  msg(a, &c_ok, "duplicated");
}

/*
 * Morph copy: the same id on the next slide. Morphing matches objects by
 * id, so a copy that keeps its id animates between the two slides.
 */
static void
morph_copy(App *a)
{
  Slide *s = editor_slide(a), *t;
  Obj *o = editor_sel(a), *c;
  Doc *d = &a->doc;
  int at;
  if (a->edit_master) { msg(a, &c_err, "the master has no next slide"); return; }
  if (!s || !o) { msg(a, &c_err, "nothing selected"); return; }
  undo_push(a);
  if (a->cur + 1 >= d->n) {                     /* no next slide: add one */
    if (d->n == d->cap) {
      d->cap = d->cap ? d->cap * 2 : 8;
      d->slides = xrealloc(d->slides, d->cap * sizeof *d->slides);
    }
    at = d->n;
    t = d->slides[at] = slide_new();
    d->n++;
    a->cur++;
  } else {
    at = a->cur + 1;
    t = d->slides[at];
  }
  c = obj_copy(o, 1);
  slide_add(t, c, -1);
  a->doc.dirty = 1;
  msg(a, &c_ok, "copied to slide %d - same id, will morph", at + 1);
}

/* move the selection one step up (1) or down (-1) in the stack */
static void
reorder(App *a, int dir)
{
  Slide *s = editor_slide(a);
  int i = a->sel, j = i + dir;
  Obj *o;
  if (!s || i < 0 || j < 0 || j >= s->n) return;
  o = s->objs[i];
  s->objs[i] = s->objs[j]; s->objs[j] = o;
  a->sel = j;
  a->doc.dirty = 1;
  redraw(W_PANEL);
}

static void
cycle_sel(App *a, int dir)
{
  Slide *s = editor_slide(a);
  a->editing = 0;
  if (!s || !s->n) { a->sel = -1; return; }
  a->sel = a->sel < 0 ? (dir > 0 ? 0 : s->n - 1) : (a->sel + dir + s->n) % s->n;
}

static void
toggle_rtl(App *a)
{
  Obj *o = editor_sel(a);
  if (!o || o->type != OBJ_TEXT) { msg(a, &c_err, "select a text object"); return; }
  o->rtl = !o->rtl;
  a->doc.dirty = 1;
  msg(a, &c_ok, o->rtl ? "right-to-left" : "left-to-right");
}

/*
 * Text alignment: the box stays where it is and the text moves inside it,
 * the way an align box should behave. Also reachable while typing (Ctrl+L /
 * Ctrl+E / Ctrl+R), which is when it is wanted most.
 */
void
editor_set_align(App *a, int align)
{
  static const char *nm[] = { "aligned left", "centered", "aligned right" };
  Obj *o = editor_sel(a);

  if (!o || o->type != OBJ_TEXT) { msg(a, &c_err, "select a text object"); return; }
  if (align < ALIGN_LEFT || align > ALIGN_RIGHT) return;
  if ((int)o->align == align) { msg(a, &c_dim, "already %s", nm[align]); return; }
  undo_push(a);
  o->align = (Align)align;
  a->doc.dirty = 1;
  msg(a, &c_ok, "%s", nm[align]);
  redraw(W_EDIT | W_PANEL);
}

/*
 * Fill of a shape, kept apart from its outline: this switches the fill
 * alpha only, so the fill colour a shape had is there again the next time
 * it is filled, and the outline is never touched.
 */
void
editor_toggle_fill(App *a)
{
  Obj *o = editor_sel(a);

  if (!o || o->type != OBJ_SHAPE) { msg(a, &c_err, "select a shape"); return; }
  if (o->shape == SHAPE_LINE || o->shape == SHAPE_ARROW) {
    msg(a, &c_err, "a line has only an outline");
    return;
  }
  undo_push(a);
  o->fa = o->fa > 0 ? 0 : 1;
  a->doc.dirty = 1;
  msg(a, &c_ok, o->fa > 0 ? "filled" : "outline only");
  redraw(W_EDIT | W_PANEL);        /* one pair ... */
  redraw(W_TOOLS);                 /* ... plus the strip, which pairs too */
}

void
editor_ask_stroke(App *a)
{
  ask_obj(a, PM_STROKE);
}

/*
 * A text box grows to what you type in it: the
 * height follows the laid-out text. The alternative that draw_text_obj()
 * still falls back to - scaling the text down until it fits - means the font
 * you picked is not the font on the slide, and it leaves the box that the
 * hit test, the guides and the distance numbers talk about where it was.
 */
static void
text_grow(Obj *o)
{
  cairo_surface_t *sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
  cairo_t *cr = cairo_create(sf);
  PangoLayout *l = obj_layout(cr, o, o->text);
  int pw = 0, ph = 0;

  pango_layout_get_pixel_size(l, &pw, &ph);       /* layout knows o->w */
  if (ph > 1 && (double)ph > o->h) {
    o->y -= (ph - o->h) / 2;    /* the text is centered in the box: keep
                                   the ink where it was as the box grows */
    o->h = ph;
  }
  g_object_unref(l);
  cairo_destroy(cr);
  cairo_surface_destroy(sf);
}

/* rewrite obj->font with a new size, keeping family, weight and slant */
static void
font_set_size(App *a, Obj *o, double sz)
{
  PangoFontDescription *fd;
  char *str;
  if (!o || o->type != OBJ_TEXT) return;
  if (sz < 4) sz = 4;
  if (sz > 2000) sz = 2000;
  fd = pango_font_description_from_string(o->font ? o->font : "Sans 24");
  if (pango_font_description_get_size_is_absolute(fd))
    pango_font_description_set_absolute_size(fd, sz * PANGO_SCALE);
  else
    pango_font_description_set_size(fd, (int)(sz * PANGO_SCALE));
  str = pango_font_description_to_string(fd);
  free(o->font);
  o->font = xstrdup(str);
  g_free(str);
  pango_font_description_free(fd);
  a->doc.dirty = 1;
  text_grow(o);                  /* a bigger font needs more box, not
                                    smaller letters */
  msg(a, &c_ok, "size %.1f", sz);
}

/* insert an image or an svg at the slide center, at its own aspect */
static void
insert_media(App *a, int svg, const char *path)
{
  Slide *s = editor_slide(a);
  char *p = expand_home(path);
  char *rp;
  Obj *o;
  double w = 0, h = 0;
  if (!s) { free(p); return; }
  /*
   * The file is looked for exactly where it will be looked for when the
   * document is opened again: a relative path belongs to the document's
   * directory (doc_resolve), not to whatever directory Veda happened to be
   * started from. What the object stores is what the user typed, so the
   * document keeps working when the whole folder moves.
   */
  rp = doc_resolve(&a->doc, p);
  /* an .svg named at the image prompt is still an svg: keep it vector */
  if (!svg) {
    const char *dot = strrchr(path, '.');
    if (dot && !g_ascii_strcasecmp(dot, ".svg"))
      svg = 1;
  }
  if ((svg ? svg_natural_size(rp, &w, &h) : image_natural_size(rp, &w, &h))) {
    if (model_err()[0]) msg(a, &c_err, "%s: %s", p, model_err());
    else                msg(a, &c_err, "cannot read %s", p);
    free(rp);
    free(p);
    return;
  }
  free(rp);
  if (w <= 0) w = a->doc.w / 4;
  if (h <= 0) h = w;
  /* a 24 unit icon on a 1280 unit slide is a speck: give it a floor. That
     is only said of a picture that is small in both directions - a rule, a
     hairline, a banner is wide on purpose and must not be resized. */
  if (w > 0 && h > 0 && w < a->doc.w / 8 && h < a->doc.h / 8) {
    double k = fmax(a->doc.w / 8 / w, a->doc.h / 8 / h);
    w *= k; h *= k;
  }
  if (w > a->doc.w * 0.7) h *= a->doc.w * 0.7 / w, w = a->doc.w * 0.7;
  if (h > a->doc.h * 0.7) w *= a->doc.h * 0.7 / h, h = a->doc.h * 0.7;
  undo_push(a);
  o = obj_new(svg ? OBJ_SVG : OBJ_IMAGE);
  /* a chosen colour means nothing for a picture, so only the font and
     the size are of use here - use_defaults() knows that itself */
  free(o->path);
  o->path = p;                          /* owned by the object now   */
  o->w = w; o->h = h;
  o->x = (a->doc.w - w) / 2; o->y = (a->doc.h - h) / 2;
  slide_add(s, o, -1);
  a->sel = s->n - 1;
  a->tool = TOOL_SELECT;
  a->doc.dirty = 1;
  msg(a, &c_ok, "%s %dx%d", svg ? "svg" : "image", (int)w, (int)h);
}

/* ------------------------------------------------------------------- text */

/* obj_layout wants a cairo_t; input paths measure on a 1x1 image surface */
static PangoLayout *
layout_of(Obj *o, const char *text)
{
  cairo_surface_t *sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
  cairo_t *cr = cairo_create(sf);
  PangoLayout *lay = obj_layout(cr, o, text);
  cairo_destroy(cr);
  cairo_surface_destroy(sf);
  return lay;
}

static int
u_prev(const char *s, int i)
{
  if (i <= 0) return 0;
  do i--; while (i && ((unsigned char)s[i] & 0xc0) == 0x80);
  return i;
}

static int
u_next(const char *s, int i)
{
  int n = (int)strlen(s);
  if (i >= n) return n;
  do i++; while (i < n && ((unsigned char)s[i] & 0xc0) == 0x80);
  return i > n ? n : i;
}

static int
caret_clamp(Obj *o, int c)
{
  int n = o->text ? (int)strlen(o->text) : 0;
  return c < 0 ? 0 : c > n ? n : c;
}

static void
text_insert(Obj *o, const char *ins, int *caret)
{
  int n, m, c;
  char *t;
  if (!o->text) o->text = xstrdup("");
  n = (int)strlen(o->text);
  m = (int)strlen(ins);
  c = caret_clamp(o, *caret);
  t = xmalloc(n + m + 1);
  memcpy(t, o->text, c);
  memcpy(t + c, ins, m);
  memcpy(t + c + m, o->text + c, n - c + 1);
  free(o->text);
  o->text = t;
  *caret = c + m;
  text_grow(o);
}

/* dir < 0 removes the character before the caret, > 0 the one after it */
static void
text_delete(Obj *o, int *caret, int dir)
{
  int n, c, j;
  if (!o->text) return;
  n = (int)strlen(o->text);
  c = caret_clamp(o, *caret);
  j = dir < 0 ? u_prev(o->text, c) : u_next(o->text, c);
  if (j == c) return;
  if (dir < 0) memmove(o->text + j, o->text + c, n - c + 1), *caret = j;
  else memmove(o->text + c, o->text + j, n - j + 1);
}


/* up / down: keep the caret x and step one line */
static void
caret_line(App *a, Obj *o, int dir)
{
  PangoLayout *lay = layout_of(o, o->text ? o->text : "");
  PangoRectangle pos, ext;
  PangoLayoutLine *ln;
  double ty;
  int idx, line = 0, ni, tr;
  if (!lay || !o->text) { if (lay) g_object_unref(lay); return; }
  idx = caret_clamp(o, a->caret);
  pango_layout_index_to_pos(lay, idx, &pos);
  pango_layout_index_to_line_x(lay, idx, 0, &line, NULL);
  ln = pango_layout_get_line_readonly(lay, dir > 0 ? line : line > 0 ? line - 1 : 0);
  ext.height = 0;
  if (ln) pango_layout_line_get_extents(ln, NULL, &ext);
  ty = pos.y + dir * (ext.height + PANGO_SCALE / 2);
  if (ty < 0) ty = 0;
  pango_layout_xy_to_index(lay, pos.x, (int)ty, &ni, &tr);
  a->caret = ni;
  g_object_unref(lay);
}

/*
 * render.c shrinks a layout that overflows the box and centres the text
 * block vertically; the caret and the click to caret mapping have to undo
 * the same translate and scale. (bx, by) is where the layout origin lands
 * in box coordinates.
 */
static void
text_place(PangoLayout *lay, Obj *o, double *s, double *bx, double *by)
{
  PangoRectangle lo;
  int pw = 0, ph = 0;
  double sc;
  *s = 1; *bx = 0; *by = 0;
  pango_layout_get_pixel_size(lay, &pw, &ph);
  if (pw <= 0 || ph <= 0) return;
  pango_layout_get_pixel_extents(lay, NULL, &lo);
  if (pw > o->w + 0.5 || ph > o->h + 0.5) {
    sc = o->w / pw < o->h / ph ? o->w / pw : o->h / ph;
    if (sc > 0.001) *s = sc;
  }
  if (o->align == ALIGN_CENTER) *bx = (o->w - pw * *s) / 2;
  else if (o->align == ALIGN_RIGHT) *bx = o->w - pw * *s;
  *bx -= lo.x * *s;
  *by = (o->h - ph * *s) / 2 - lo.y * *s;
}


/* typing, deleting or pasting over a selection removes it first */
static void
kill_sel(App *a, Obj *o)
{
  int lo, hi, n;
  if (a->sel_anchor < 0 || a->sel_anchor == a->caret || !o->text) return;
  lo = a->caret < a->sel_anchor ? a->caret : a->sel_anchor;
  hi = a->caret < a->sel_anchor ? a->sel_anchor : a->caret;
  n = (int)strlen(o->text);
  memmove(o->text + lo, o->text + hi, (size_t)(n - hi + 1));
  a->caret = lo;
  a->sel_anchor = -1;
  a->doc.dirty = 1;
}

/* stop editing; an empty text box is dropped */
static void
commit_edit(App *a)
{
  Slide *s = editor_slide(a);
  Obj *o = editor_sel(a);
  a->editing = 0;
  a->sel_anchor = -1;
  if (s && o && o->type == OBJ_TEXT && (!o->text || !*o->text)) {
    obj_free(slide_del(s, a->sel));
    a->sel = -1;
    a->doc.dirty = 1;
  }
}

/*
 * caret_at(): the byte offset in o->text closest to a point of the slide -
 * the inverse of where the text is drawn, rotation included.
 */
static int
caret_at(Obj *o, double p[2])
{
  PangoLayout *lay = layout_of(o, o->text ? o->text : "");
  double lx, ly, s, bx, by;
  int idx = 0, tr = 0;
  if (lay) {
    to_local(o, p[0], p[1], &lx, &ly);
    lx -= o->x; ly -= o->y;                   /* box local, origin top-left */
    text_place(lay, o, &s, &bx, &by);
    pango_layout_xy_to_index(lay, (int)((lx - bx) / s * PANGO_SCALE),
                             (int)((ly - by) / s * PANGO_SCALE), &idx, &tr);
    g_object_unref(lay);
  }
  return caret_clamp(o, idx);
}

/* edit an existing text object, caret placed at the click */
static void
start_edit(App *a, Obj *o, double p[2])
{
  if (!o->text) o->text = xstrdup("");
  a->caret = caret_at(o, p);
  a->sel_anchor = -1;
  undo_push(a);
  a->editing = 1;
  a->drag = DRAG_NONE;
  msg(a, &c_ok, "typing - ESC or C-g finishes");
}

static void
new_text(App *a, double x, double y)
{
  Slide *s = editor_slide(a);
  Obj *o = obj_new(OBJ_TEXT);
  if (!o->text) o->text = xstrdup("");
  if (!o->font) o->font = xstrdup("Sans 48");
  use_defaults(o);
  /* a quarter of the slide to write in: a fixed pixel box would mean a
     different box on a 4:3 document than on a 16:9 one */
  o->w = a->doc.w * 0.375; o->h = a->doc.h * 0.14;
  o->x = x; o->y = y - o->h / 2;
  undo_push(a);
  slide_add(s, o, -1);
  a->sel = s->n - 1;
  a->editing = 1;
  a->caret = (int)strlen(o->text);
  a->sel_anchor = -1;
  a->tool = TOOL_SELECT;
  a->doc.dirty = 1;
  msg(a, &c_ok, "typing - ESC or C-g finishes");
}

/* ---------------------------------------------------------------- actions */

/*
 * Commands triggered from the tools window (tools.c) or the keyboard.
 * The ACT_* values live in veda.h (>= 100 so they cannot collide with
 * Tool ids). Everything they touch is marked dirty; the tools window
 * repaints itself.
 */
void
editor_action(App *a, int act)
{
  switch (act) {
  case ACT_IMG:  ask(a, PM_IMG, "insert image", ""); break;
  case ACT_SVG:  ask(a, PM_SVG, "insert svg", ""); break;
  case ACT_DUP:  dup_sel(a); break;
  case ACT_DEL:  del_sel(a); break;
  case ACT_FR:   reorder(a, 1); break;
  case ACT_BK:   reorder(a, -1); break;
  case ACT_FONT: picker_open(a, PICK_FONT); break;
  case ACT_SIZE: picker_open(a, PICK_FONT); break;
  case ACT_CLR:  picker_open(a, PICK_COLOR); break;
  case ACT_DIR:  toggle_rtl(a); break;
  case ACT_ALN_L: editor_set_align(a, ALIGN_LEFT); break;
  case ACT_ALN_C: editor_set_align(a, ALIGN_CENTER); break;
  case ACT_ALN_R: editor_set_align(a, ALIGN_RIGHT); break;
  case ACT_NOFILL: editor_toggle_fill(a); break;
  case ACT_STROKE: editor_ask_stroke(a); break;
  case ACT_FIT:
    if (a->view_fit) unfit(a);           /* keeps the scale, no jump */
    else a->view_fit = 1;
    msg(a, &c_dim, a->view_fit ? "the slide fits the window"
        : "free view - the wheel zooms, the middle button pans");
    break;
  default: break;
  }
  redraw(W_EDIT | W_PANEL);
}

/* ------------------------------------------------------------ bottom bar */

/*
 * The right end of the status bar carries the selection: font and
 * geometry. The message keeps the rest of the bar. draw_text centres
 * its string inside bar_h below y, so bar labels pass the bar's y.
 */
static double
bottom_info(App *a, cairo_t *cr, Obj *sel, char *line, size_t n)
{
  double w;

  if (!sel || a->prompt_on) return 0;
  if (sel->type == OBJ_TEXT && sel->font && *sel->font)
    snprintf(line, n, "%s   %.0f,%.0f %.0fx%.0f %.0f\xC2\xB0", sel->font,
             sel->x, sel->y, sel->w, sel->h, sel->rot * 180 / M_PI);
  else
    snprintf(line, n, "%.0f,%.0f %.0fx%.0f %.0f\xC2\xB0",
             sel->x, sel->y, sel->w, sel->h, sel->rot * 180 / M_PI);
  w = text_w_mono(cr, line) + 2 * pad;
  return w;
}

/* ---------------------------------------------------------------- drawing */

/* selection: dashed rotated outline, handles, rotate stalk */
static void
draw_selection(App *a, cairo_t *cr, Obj *o)
{
  double p[N_HANDLES][2], q[N_HANDLES][2];
  double dash[2] = { bar_h / 5, bar_h / 7 };
  int i;
  obj_handle_pts(o, p);
  for (i = 0; i < N_HANDLES; i++) s2w(a, p[i][0], p[i][1], &q[i][0], &q[i][1]);
  set_color(cr, &c_accent);
  cairo_set_line_width(cr, bar_h / 14);
  cairo_move_to(cr, q[4][0], q[4][1]);
  cairo_line_to(cr, q[8][0], q[8][1]);
  cairo_stroke(cr);
  cairo_set_dash(cr, dash, 2, 0);
  cairo_move_to(cr, q[0][0], q[0][1]);
  for (i = 1; i < 4; i++) cairo_line_to(cr, q[i][0], q[i][1]);
  cairo_close_path(cr);
  cairo_stroke(cr);
  cairo_set_dash(cr, NULL, 0, 0);
  for (i = 0; i < 8; i++) {
    double hx = q[i][0] - HANDLE_PX / 2, hy = q[i][1] - HANDLE_PX / 2;
    fill_rect(cr, hx, hy, HANDLE_PX, HANDLE_PX, &c_slide);
    outline(cr, hx, hy, HANDLE_PX, HANDLE_PX, 1, &c_accent, 0);
  }
  cairo_arc(cr, q[H_ROTATE][0], q[H_ROTATE][1], HANDLE_PX / 2 + pad / 2, 0, 2 * M_PI);
  set_color(cr, &c_slide);
  cairo_fill_preserve(cr);
  set_color(cr, &c_accent);
  cairo_set_line_width(cr, 1);
  cairo_stroke(cr);
}

/*
 * Is the gap we just measured full of something? A number printed on top of
 * the object it does not talk about reads as a broken read-out, and that is
 * what the user saw. Only an object that really sits across the corridor
 * hides the chip - one that merely grazes its corner does not.
 */
static int
gap_blocked(App *a, Slide *s, Obj *self, int id, const double bb[4],
            double e, int side)
{
  double cx0 = side == 0 ? e : side == 1 ? bb[2] : bb[0];
  double cy0 = side == 2 ? e : side == 3 ? bb[3] : bb[1];
  double cx1 = side == 0 ? bb[0] : side == 1 ? e : bb[2];
  double cy1 = side == 2 ? bb[1] : side == 3 ? e : bb[3];
  double cw = cx1 - cx0, ch = cy1 - cy0;

  if (cw < 1 || ch < 1 || !s) return 0;
  for (int i = 0; i < s->n; i++) {
    double nb[4];
    if (s->objs[i] == self || i == id) continue;
    obj_ink_bbox(s->objs[i], nb);
    double ox = fmin(cx1, nb[2]) - fmax(cx0, nb[0]);
    double oy = fmin(cy1, nb[3]) - fmax(cy0, nb[1]);
    if (ox > cw / 2 && oy > ch / 2) return 1;
  }
  (void)a;
  return 0;
}

/*
 * One numeric chip, centred on (cx, cy) and kept inside the slide box. The
 * chip is one line of UI text tall, derived from bar_h like the rest of the
 * interface: a fixed pixel height made the text grow out of its own box on
 * a high resolution screen, and a chip at the edge of the slide has to say
 * what it is instead of disappearing behind it.
 */
static void
guide_chip(App *a, cairo_t *cr, const char *s, double cx, double cy,
           double x0, double y0, double sw, double sh)
{
  double half = fmax(bar_h - 2 * pad, 8) / 2 + pad * 0.5;   /* chip height  */
  double w = text_w_mono(cr, s), cw = w + pad * 1.2;

  (void)a;
  cx = fmin(fmax(cx, x0 + cw / 2), x0 + sw - cw / 2);
  cy = fmin(fmax(cy, y0 + half), y0 + sh - half);
  fill_rect(cr, cx - cw / 2, cy - half, cw, 2 * half, &c_bg);
  outline(cr, cx - cw / 2, cy - half, cw, 2 * half, lw, &c_dim, 0);
  draw_text_mono(cr, s, cx - w / 2, cy - bar_h / 2, w + 1, 0, &c_warn);
}

/*
 * Smart guides: full slide lines with a constant screen width plus the
 * gap read-outs between the selection and its neighbours, plus alignment
 * hints, and one chip that says where the object is.
 */
static void
draw_guides(App *a, cairo_t *cr, Obj *sel, double x0, double y0,
            double sw, double sh)
{
  double bb[4], tx, ty;
  int i;
  cairo_save(cr);
  cairo_rectangle(cr, x0, y0, sw, sh);
  cairo_clip(cr);
  set_color(cr, &c_guide);
  cairo_set_line_width(cr, 1);
  /*
   * On a half pixel: a 1 unit line straddling a pixel boundary is two grey
   * rows, and a guide that you cannot tell apart from the grid is no guide.
   */
  for (i = 0; i < a->n_gx; i++) {
    s2w(a, a->gx[i], 0, &tx, &ty);
    tx = floor(tx) + 0.5;
    cairo_move_to(cr, tx, y0);
    cairo_line_to(cr, tx, y0 + sh);
  }
  for (i = 0; i < a->n_gy; i++) {
    s2w(a, 0, a->gy[i], &tx, &ty);
    ty = floor(ty) + 0.5;
    cairo_move_to(cr, x0, ty);
    cairo_line_to(cr, x0 + sw, ty);
  }
  cairo_stroke(cr);
  cairo_restore(cr);
  if (!sel) return;
  obj_ink_bbox(sel, bb);
  for (i = 0; i < 4; i++) {
    int id = (int)a->dist_ids[i], near = i == 0 || i == 2;
    Slide *sl = editor_slide(a);
    double e, mx, my;
    char s[32];
    if (a->dist[i] < 0) continue;
    if (id >= 0) {
      double nb[4];
      if (!sl || id >= sl->n) continue;
      obj_ink_bbox(sl->objs[id], nb);
      e = i == 0 ? nb[2] : i == 1 ? nb[0] : i == 2 ? nb[3] : nb[1];
    } else
      e = i == 0 || i == 2 ? 0 : i == 1 ? a->doc.w : a->doc.h;
    /* the number sits in the middle of the gap it measures - unless
       something is standing in that gap */
    if (gap_blocked(a, sl, sel, id, bb, e, i)) continue;
    mx = i < 2 ? (near ? (bb[0] + e) / 2 : (bb[2] + e) / 2)
               : (bb[0] + bb[2]) / 2;
    my = i < 2 ? (bb[1] + bb[3]) / 2
               : (near ? (bb[1] + e) / 2 : (bb[3] + e) / 2);
    snprintf(s, sizeof s, "%.0f", a->dist[i]);
    s2w(a, mx, my, &tx, &ty);
    guide_chip(a, cr, s, tx, ty, x0, y0, sw, sh);
  }
  /*
   * And where we are: the box of the object under the pointer, in slide
   * units - while moving it its position, while making or resizing it its
   * size. The gaps only say something about the neighbours; this is the
   * number that says what the object itself is doing.
   */
  if (a->drag == DRAG_MOVE || a->drag == DRAG_RESIZE ||
      a->drag == DRAG_CREATE) {
    double bx, by, wx0, wy0, wx1, lsb = fmax(bar_h - 2 * pad, 8);
    char s[48];
    /* the numbers of the object itself, not of its rotated bounding box:
       these are the ones the document stores */
    if (a->drag == DRAG_MOVE)
      snprintf(s, sizeof s, "%.0f, %.0f", sel->x, sel->y);
    else
      snprintf(s, sizeof s, "%.0f x %.0f", sel->w, sel->h);
    s2w(a, bb[0], bb[3], &wx0, &wy0);         /* below the object, centred */
    s2w(a, bb[2], bb[3], &wx1, &wy0);
    bx = (wx0 + wx1) / 2;
    by = wy0 + lsb + pad;
    if (by > y0 + sh - pad) by = wy0 - pad;   /* no room: keep it inside  */
    guide_chip(a, cr, s, bx, by, x0, y0, sw, sh);
  }
}

void
editor_draw(App *a)
{
  Slide *s = editor_slide(a);
  Obj *o = editor_sel(a);
  Color bg;
  cairo_t *cr;
  double ox, oy, k, x0, y0, sw, sh, ch;
  double cxu = 0, cyu = 0, chh = 0;                 /* caret, slide units */
  int i, caret = 0;

  if (!a->dpy || !a->win_edit) return;
  ch = a->screen_h - bar_h;
  view(a, &ox, &oy, &k);
  s2w(a, 0, 0, &x0, &y0);
  sw = a->doc.w * k;
  sh = a->doc.h * k;
  bg = c_slide;
  {
    /* the background of the slide we are looking at: in master mode the
       master is edited over the slide it belongs to, in context */
    Slide *bgs = cur_slide(a);
    if (bgs && bgs->has_bg)
      bg = (Color){ bgs->bg[0], bgs->bg[1], bgs->bg[2], 1 };
  }

  cr = buf_begin(a, a->win_edit, WB_EDIT, a->screen_w, a->screen_h);
  if (!cr) return;                       /* nothing to draw into yet     */
  if (a->pctx) pango_cairo_update_context(cr, a->pctx);
  fill_rect(cr, 0, 0, a->screen_w, a->screen_h, &c_bg);

  /* --- slide (master below it), clipped to the canvas */
  cairo_save(cr);
  cairo_rectangle(cr, 0, bar_h, a->screen_w - editor_help_w(a), ch - bar_h);
  cairo_clip(cr);
  {
    /* the frame around the slide has to survive a black slide: a dark
       1 px line disappears into it, so a real band in a light gray */
    double fw = bar_h / 12.0;
    if (fw < 1.0) fw = 1.0;
    fill_rect(cr, x0 - fw, y0 - fw, sw + 2 * fw, sh + 2 * fw, &c_frame);
  }
  fill_rect(cr, x0, y0, sw, sh, &bg);
  cairo_save(cr);
  cairo_rectangle(cr, x0, y0, sw, sh);
  cairo_clip(cr);
  cairo_translate(cr, x0, y0);
  cairo_scale(cr, k, k);
  /* the text being selected is highlighted under its own glyphs */
  if (o && a->editing && o->type == OBJ_TEXT && o->text &&
      a->sel_anchor >= 0 && a->sel_anchor != a->caret)
  {
    PangoLayout *slay = obj_layout(cr, o, o->text);
    double ss, sbx, sby;
    int lo = a->caret < a->sel_anchor ? a->caret : a->sel_anchor;
    int hi = a->caret < a->sel_anchor ? a->sel_anchor : a->caret;
    int li;
    if (slay) {
      text_place(slay, o, &ss, &sbx, &sby);
      cairo_save(cr);
      cairo_translate(cr, o->x + o->w / 2, o->y + o->h / 2);
      cairo_rotate(cr, o->rot);
      cairo_translate(cr, -o->w / 2, -o->h / 2);
      cairo_set_source_rgba(cr, 0x66 / 255.0, 0xcc / 255.0, 1.0, 0.28);
      for (li = 0; li < pango_layout_get_line_count(slay); li++) {
        PangoLayoutLine *sln = pango_layout_get_line_readonly(slay, li);
        int ls = sln->start_index, le = ls + (int)sln->length;
        int a0 = lo > ls ? lo : ls, a1 = hi < le ? hi : le;
        PangoRectangle r0, r1;
        double rx, ry, rw, rh;
        if (a1 <= a0) continue;
        pango_layout_get_cursor_pos(slay, a0, &r0, NULL);
        pango_layout_get_cursor_pos(slay, a1, &r1, NULL);
        rx = (r0.x < r1.x ? r0.x : r1.x) / (double)PANGO_SCALE;
        rw = fabs((double)(r1.x - r0.x)) / PANGO_SCALE;
        ry = r0.y / (double)PANGO_SCALE;
        rh = r0.height / (double)PANGO_SCALE;
        if (rw < 0.5) rw = 1.0;
        if (rh <= 0) rh = em_hint(o->font);
        cairo_rectangle(cr, sbx + rx * ss, sby + ry * ss, rw * ss, rh * ss);
      }
      cairo_fill(cr);
      cairo_restore(cr);
      g_object_unref(slay);
    }
  }
  if (a->doc.master && s != a->doc.master)
    for (i = 0; i < a->doc.master->n; i++)
      render_obj(cr, a, a->doc.master->objs[i], NULL, 1);
  if (s)
    for (i = 0; i < s->n; i++)
      render_obj(cr, a, s->objs[i], NULL, 1);
  /* master mode: the slide's own objects stay visible, but ghosted, so
     that the master is placed with its slide in mind */
  if (a->edit_master && cur_slide(a))
    for (i = 0; i < cur_slide(a)->n; i++)
      render_obj(cr, a, cur_slide(a)->objs[i], NULL, 0.22);
  /* caret geometry, measured inside the slide transform */
  if (o && a->editing && o->type == OBJ_TEXT) {
    PangoLayout *lay = obj_layout(cr, o, o->text ? o->text : "");
    PangoRectangle pos, ext;
    PangoLayoutLine *ln;
    double s, bx, by, lx, ly;
    int line = 0;
    if (lay) {
      pango_layout_index_to_line_x(lay, caret_clamp(o, a->caret), 0, &line, NULL);
      pango_layout_index_to_pos(lay, caret_clamp(o, a->caret), &pos);
      ln = pango_layout_get_line_readonly(lay, line);
      ext.height = 0;
      if (ln) pango_layout_line_get_extents(ln, NULL, &ext);
      text_place(lay, o, &s, &bx, &by);            /* layout -> box frame */
      lx = o->x + bx + pos.x / (double)PANGO_SCALE * s;
      ly = o->y + by + pos.y / (double)PANGO_SCALE * s;
      to_slide(o, lx, ly, &cxu, &cyu);             /* box frame -> slide */
      chh = ext.height / (double)PANGO_SCALE * s;
      if (chh <= 0) chh = em_hint(o->font) * 1.2;
      caret = 1;
      g_object_unref(lay);
    }
  }
  cairo_restore(cr);

  /* --- overlays, constant screen size, in window pixels */
  if (a->n_gx || a->n_gy || a->has_dist || a->drag == DRAG_MOVE ||
      a->drag == DRAG_RESIZE || a->drag == DRAG_CREATE)
    draw_guides(a, cr, o, x0, y0, sw, sh);
  if (o) draw_selection(a, cr, o);
  if (caret && fmod(now_s(), 1.0) < 0.65) {
    double wx, wy, cw = bar_h / 10;          /* a caret is a hair of UI width */
    s2w(a, cxu, cyu, &wx, &wy);
    fill_rect(cr, wx - cw / 2, wy, cw,
              chh * k > cw ? chh * k : bar_h / 7, &c_accent);
  }
  cairo_restore(cr);

  /* --- the frame: top bar, help pane, completions, bottom bar */
  {
    const char *p = a->doc.path, *base = strrchr(p, '/');
    char detail[64], right[192], line[192];
    double hw = editor_help_w(a);

    base = base ? base + 1 : (*p ? p : "untitled");
    if (a->edit_master) snprintf(detail, sizeof detail, "master");
    else snprintf(detail, sizeof detail, "slide %d/%d", a->cur + 1, a->doc.n);
    snprintf(right, sizeof right, "%s   %.0f%%", editor_tool_name(a->tool),
             k * 100);
    top_bar_draw(a, cr, a->win_edit, a->screen_w, base, a->doc.dirty, detail,
                 a->edit_master ? &c_master : &c_dim, right);
    if (hw > 0) help_draw(a, cr, a->screen_w - hw, bar_h, hw, ch - bar_h);
    completions_draw(a, cr, W_EDIT, a->screen_h - bar_h, a->screen_w);
    line[0] = 0;
    bottom_info(a, cr, o, line, sizeof line);
    bottom_bar_draw(a, cr, W_EDIT, a->screen_h - bar_h, a->screen_w,
                    a->editing ? "text" : a->edit_master ? "master" : "edit",
                    a->editing ? &c_ok : a->edit_master ? &c_master : &c_accent,
                    line);
  }

  /* the font / colour panel floats over the canvas and is the last thing
     painted, so nothing can draw over it */
  picker_draw(a, cr, a->screen_w, a->screen_h);

  cairo_destroy(cr);
  buf_end(a, WB_EDIT);
}

/* ----------------------------------------------------------------- inputs */

static void
start_pan(App *a, XButtonEvent *e)
{
  unfit(a);
  a->drag = DRAG_PAN;
  pan_px = e->x; pan_py = e->y;
  a->orig[0] = a->panx; a->orig[1] = a->pany;
}

/*
 * own_primary(): a selection made by dragging becomes the X PRIMARY
 * selection, the one terminals and xterm-like pastes use. Veda answers
 * requests for it (main.c) from the copy in App->sel_text.
 */
static void
own_primary(App *a, Obj *o)
{
  int lo = a->caret < a->sel_anchor ? a->caret : a->sel_anchor;
  int hi = a->caret < a->sel_anchor ? a->sel_anchor : a->caret;
  char *t;

  if (!a->dpy || !a->win_edit || hi <= lo || !o->text) return;
  if (a->sel_owner != a->win_edit) {
    XSetSelectionOwner(a->dpy, XA_PRIMARY, a->win_edit, CurrentTime);
    a->sel_owner = a->win_edit;
  }
  t = malloc((size_t)(hi - lo) + 1);
  if (!t) return;
  memcpy(t, o->text + lo, (size_t)(hi - lo));
  t[hi - lo] = 0;
  free(a->sel_text);
  a->sel_text = t;
  a->sel_len = hi - lo;
  XFlush(a->dpy);
}

/*
 * Middle click paste: the reply to the PRIMARY request main.c made. The
 * text lands at the caret of the box being edited, like a type-in.
 */
void
editor_paste_primary(App *a)
{
  Obj *o = editor_sel(a);
  char *t2 = NULL;
  int c2;

  if (!a->paste_pend) return;
  a->paste_pend = 0;
  if (a->sel_len <= 1) {
    msg(a, &c_err, "no PRIMARY selection outside Veda");
    redraw(W_EDIT);
    return;
  }
  if (!a->editing || !o || o->type != OBJ_TEXT) return;
  undo_push(a);
  kill_sel(a, o);                   /* a paste replaces a selection */
  c2 = increase_text(o->text, a->caret, a->sel_buf, &t2);
  if (!t2) { msg(a, &c_err, "out of memory"); return; }
  free(o->text);
  o->text = t2;
  a->caret = c2;
  text_grow(o);
  a->doc.dirty = 1;
  msg(a, &c_ok, "pasted at the caret");
  redraw(W_EDIT);
}

static void
start_drag(App *a, Obj *o)
{
  a->orig[0] = o->x; a->orig[1] = o->y;
  a->orig[2] = o->w; a->orig[3] = o->h; a->orig[4] = o->rot;
  undo_live = 0;
}

/* the snapshot has to be taken before the first change of the object */
static void
undo_once(App *a)
{
  if (!undo_live) undo_push(a), undo_live = 1;
}

/* Xlib has no click counter: recognise a second click near the first one */
static int
double_click(XButtonEvent *e)
{
  int two = dbl_t && e->time >= dbl_t && e->time - dbl_t < DBL_MS &&
            fabs(e->x - dbl_x) < 4 * pad && fabs(e->y - dbl_y) < 4 * pad;
  if (two) dbl_t = 0;                  /* consume, so a triple click is not 1 */
  else dbl_t = e->time, dbl_x = e->x, dbl_y = e->y;
  return two;
}

static void
release_create(App *a, XButtonEvent *e)
{
  Obj *o = editor_sel(a);
  double p[2], w, h;
  if (!o) return;
  w2s(a, e->x, e->y, &p[0], &p[1]);
  if (o->w < 4 && o->h < 4)            /* a click: take a default box */
    o->w = w = a->doc.w / 4, o->h = h = a->doc.h / 4,
    o->x = p[0] - w / 2, o->y = p[1] - h / 2;
  else w = o->w, h = o->h;
  if (o->shape == SHAPE_LINE || o->shape == SHAPE_ARROW)
    o->line_up = p[1] < create_y0;
  a->tool = TOOL_SELECT;                      /* back to the select tool */
  a->doc.dirty = 1;
  msg(a, &c_ok, "%s %dx%d", o->shape <= SHAPE_STAR ? shape_nm[o->shape] : "shape",
      (int)w, (int)h);
  redraw(W_PANEL);
}

void
editor_button(App *a, XButtonEvent *e, int press)
{
  Slide *s = editor_slide(a);
  double sp[2], H = a->screen_h;
  Obj *o;
  int i, hi;

  if (picker_button(a, e, press)) return;    /* the panel owns the click */
  if (a->help && e->x >= a->screen_w - editor_help_w(a)) {  /* the pane */
    if (press && (e->button == 4 || e->button == 5)) {
      help_scroll_by(a, (e->button == 4 ? -3 : 3) * ui_row_h);
      redraw(W_EDIT);
    }
    return;
  }
  if (press && e->y < bar_h && a->drag == DRAG_NONE) return;  /* top bar */
  if (!s) return;
  undo_live = 0;

  if (!press) {                            /* finish the running drag */
    o = editor_sel(a);
    if (e->button == Button2 && a->drag == DRAG_PAN && a->paste_pend) {
      /* the button 2 press started a pan; if it never moved it was a
         click, and a click asks the PRIMARY owner for its text */
      double mx = e->x - a->paste_mx, my = e->y - a->paste_my;
      if (mx * mx + my * my <= 25) primary_request(a);
      else a->paste_pend = 0;
    }
    if (a->drag == DRAG_CREATE) release_create(a, e);
    else if (a->drag == DRAG_MOVE || a->drag == DRAG_RESIZE ||
             a->drag == DRAG_ROTATE) {
      if (o && (o->x != a->orig[0] || o->y != a->orig[1] ||
                o->w != a->orig[2] || o->h != a->orig[3] ||
                o->rot != a->orig[4])) a->doc.dirty = 1;
    }
    a->drag = DRAG_NONE;
    a->n_gx = a->n_gy = 0;
    a->has_dist = 0;
    redraw(W_EDIT);
    return;
  }

  /* wheel: zoom at the pointer, ctrl = fine steps; a plain wheel outside
     the slide pans instead */
  if (e->button >= WHEEL_MIN && e->button <= WHEEL_MAX) {
    int up = e->button == 4 || e->button == 6;
    int horiz = e->button >= 6;
    double f = (e->state & ControlMask) ? 1.04 : 1.15, k, px, py, d;
    w2s(a, e->x, e->y, &px, &py);
    if (!(e->state & ControlMask) && !in_slide(a, px, py)) {
      k = editor_effective_zoom(a);
      d = (up ? -bar_h : bar_h) * 1.13 / k;   /* one notch = one line of UI */
      unfit(a);
      if (horiz) a->panx += d; else a->pany += d;
    } else
      zoom_at(a, e->x, e->y, up ? f : 1 / f);
    redraw(W_EDIT);
    return;
  }

  if (e->y >= H - bar_h) return;                      /* the status bar */

  if (e->button == Button2) {        /* pans; a click (not a drag) pastes */
    Obj *po = editor_sel(a);
    a->paste_pend = a->editing && po && po->type == OBJ_TEXT;
    a->paste_mx = e->x; a->paste_my = e->y;
    start_pan(a, e);
    return;
  }
  w2s(a, e->x, e->y, &sp[0], &sp[1]);

  if (e->button == Button3) {              /* right click just selects */
    i = hit_top(s, sp[0], sp[1]);
    if (i >= 0) {
      if (a->editing) commit_edit(a);
      a->sel = i;
      redraw(W_EDIT);
    }
    return;
  }
  if (e->button != Button1) return;

  if (a->tool == TOOL_SELECT && !in_slide(a, sp[0], sp[1])) {
    if (a->editing) commit_edit(a);
    a->drag = DRAG_NONE;
    start_pan(a, e);
    return;
  }

  if (a->tool == TOOL_SELECT) {
    if (double_click(e)) {                 /* double click edits text */
      i = hit_top(s, sp[0], sp[1]);
      if (i >= 0 && s->objs[i]->type == OBJ_TEXT) {
        if (a->editing && a->sel != i) commit_edit(a);
        a->sel = i;
        start_edit(a, s->objs[i], sp);
        redraw(W_EDIT);
        return;
      }
    }
    o = editor_sel(a);
    if (o && !a->editing && a->drag == DRAG_NONE &&
        (hi = handle_at(a, o, e->x, e->y)) >= 0) {
      double cx = o->x + o->w / 2, cy = o->y + o->h / 2;
      start_drag(a, o);
      a->handle = hi;
      if (hi == H_ROTATE) {
        a->drag = DRAG_ROTATE;
        rot_a0 = atan2(sp[1] - cy, sp[0] - cx);
      } else {
        double c = cos(o->rot), sn = sin(o->rot);
        double dx = sp[0] - cx, dy = sp[1] - cy;
        a->drag = DRAG_RESIZE;
        rz_lx = dx * c + dy * sn;          /* press point in the box frame */
        rz_ly = -dx * sn + dy * c;
      }
      return;
    }
    i = hit_top(s, sp[0], sp[1]);
    if (a->editing && o && o->type == OBJ_TEXT && i == a->sel) {
      /* a left drag inside the text being edited selects, it does not
         move the box: press sets the anchor, motion the caret */
      a->caret = a->sel_anchor = caret_at(o, sp);
      a->drag = DRAG_TEXTSEL;
      redraw(W_EDIT);
      return;
    }
    if (i >= 0) {
      if (a->editing && a->sel != i) commit_edit(a);
      a->sel = i;
      o = s->objs[i];
      start_drag(a, o);
      a->drag = DRAG_MOVE;
      a->grabx = sp[0] - o->x;
      a->graby = sp[1] - o->y;
      redraw(W_EDIT);
      return;
    }
    if (a->editing) commit_edit(a);
    a->sel = -1;
    redraw(W_EDIT);
    return;
  }

  if (a->tool == TOOL_TEXT) {
    new_text(a, sp[0], sp[1]);
    redraw(W_EDIT | W_PANEL);
    return;
  }

  if (a->tool >= TOOL_RECT && a->tool <= TOOL_STAR) {
    o = obj_new(OBJ_SHAPE);
    use_defaults(o);
    o->shape = tool_shape[a->tool];
    /* obj_new() cannot know which shape this becomes: a line or an arrow
       is a stroke, it starts without a fill */
    o->fa = (o->shape == SHAPE_LINE || o->shape == SHAPE_ARROW) ? 0 : 1;
    o->x = sp[0]; o->y = sp[1]; o->w = 0; o->h = 0;
    undo_push(a);                   /* one snapshot covers create and drag */
    undo_live = 1;
    slide_add(s, o, -1);
    a->sel = s->n - 1;
    create_x0 = sp[0]; create_y0 = sp[1];
    a->drag = DRAG_CREATE;
    return;
  }
}

/* ------------------------------------------------------------------ drags */

static void
drag_move(App *a, Slide *s, Obj *o, double p[2], double k)
{
  double tx[N_TGT], ty[N_TGT], bb[4];
  double tol = SNAP_TOL / k, adj = 0, line = 0;
  int ntx, nty, want = 15;

  o->x = p[0] - a->grabx;
  o->y = p[1] - a->graby;
  obj_ink_bbox(o, bb);
  snap_targets(a, s, o, tx, ty, &ntx, &nty);
  a->n_gx = a->n_gy = 0;
  a->has_dist = 0;

  if (snap_axis(tx, ntx, bb[0], (bb[0] + bb[2]) / 2, bb[2], tol, &adj, &line)) {
    o->x += adj;
    guide_add(a->gx, &a->n_gx, line);
    want &= ~3;                            /* snapped: no x gaps to show */
  }
  obj_ink_bbox(o, bb);
  if (snap_axis(ty, nty, bb[1], (bb[1] + bb[3]) / 2, bb[3], tol, &adj, &line)) {
    o->y += adj;
    guide_add(a->gy, &a->n_gy, line);
    want &= ~12;
  }
  measure_gaps(a, s, o, want);
  a->doc.dirty = 1;
}

/*
 * Resize in the local (unrotated) frame of the box: the edges owned by the
 * handle follow the pointer, the opposite corner stays fixed in world
 * space, so C_new = fixed + R * (center - fixed). Snapping uses the moving
 * edge and works for unrotated boxes, where the local and the slide axes
 * agree. Shift keeps the original ratio.
 */
static void
drag_resize(App *a, Slide *s, Obj *o, double p[2], double k, int shift)
{
  double ox = a->orig[0], oy = a->orig[1], ow = a->orig[2], oh = a->orig[3];
  double orot = a->orig[4], cx = ox + ow / 2, cy = oy + oh / 2;
  double c = cos(orot), sn = sin(orot);
  double dx = p[0] - cx, dy = p[1] - cy;
  double lx = dx * c + dy * sn, ly = -dx * sn + dy * c;
  double x0 = -ow / 2, y0 = -oh / 2, x1 = ow / 2, y1 = oh / 2;
  double fx, fy, mx, my, w, h, ncx, ncy;
  double tx[N_TGT], ty[N_TGT], tol = SNAP_TOL / k, adj, line;
  int ntx, nty, hh = a->handle;
  int ml = hh == 0 || hh == 3 || hh == 7, mr = hh == 1 || hh == 2 || hh == 5;
  int mt = hh == 0 || hh == 1 || hh == 4, mb = hh == 2 || hh == 3 || hh == 6;

  a->n_gx = a->n_gy = 0;
  a->has_dist = 0;
  if (ml) x0 += lx - rz_lx;
  if (mr) x1 += lx - rz_lx;
  if (mt) y0 += ly - rz_ly;
  if (mb) y1 += ly - rz_ly;

  if (shift && ow > 0 && oh > 0) {               /* keep the original ratio */
    double r = ow / oh, m, v;
    if (mt || mb) {                              /* height drives the width */
      v = (y1 - y0) * r;
      if (ml) x0 = x1 - v;
      else if (mr) x1 = x0 + v;
      else m = (x0 + x1) / 2, x0 = m - v / 2, x1 = m + v / 2;
    } else if (ml || mr) {                       /* width drives the height */
      v = (x1 - x0) / r;
      if (mt) y0 = y1 - v;
      else if (mb) y1 = y0 + v;
      else m = (y0 + y1) / 2, y0 = m - v / 2, y1 = m + v / 2;
    }
  }
  if (x1 - x0 < 4) { if (ml) x0 = x1 - 4; else x1 = x0 + 4; }
  if (y1 - y0 < 4) { if (mt) y0 = y1 - 4; else y1 = y0 + 4; }

  if (fabs(orot) < 1e-9) {                       /* snap the moving edges */
    snap_targets(a, s, o, tx, ty, &ntx, &nty);
    if ((ml || mr) && snap_one(tx, ntx, cx + (ml ? x0 : x1), tol, &adj, &line)) {
      if (ml) x0 += adj; else x1 += adj;
      guide_add(a->gx, &a->n_gx, line);
    }
    if ((mt || mb) && snap_one(ty, nty, cy + (mt ? y0 : y1), tol, &adj, &line)) {
      if (mt) y0 += adj; else y1 += adj;
      guide_add(a->gy, &a->n_gy, line);
    }
    if (x1 - x0 < 4) { if (ml) x0 = x1 - 4; else x1 = x0 + 4; }
    if (y1 - y0 < 4) { if (mt) y0 = y1 - 4; else y1 = y0 + 4; }
  }

  w = x1 - x0;
  h = y1 - y0;
  fx = ml ? ow / 2 : mr ? -ow / 2 : 0;           /* the edge that did not move */
  fy = mt ? oh / 2 : mb ? -oh / 2 : 0;
  mx = (x0 + x1) / 2;
  my = (y0 + y1) / 2;
  ncx = cx + fx * c - fy * sn + (mx - fx) * c - (my - fy) * sn;
  ncy = cy + fx * sn + fy * c + (mx - fx) * sn + (my - fy) * c;
  o->w = w; o->h = h;
  o->x = ncx - w / 2;
  o->y = ncy - h / 2;
  o->rot = orot;
  a->doc.dirty = 1;
}

static void
drag_rotate(App *a, Obj *o, double p[2], int shift)
{
  double cx = a->orig[0] + a->orig[2] / 2, cy = a->orig[1] + a->orig[3] / 2;
  double r = a->orig[4] + atan2(p[1] - cy, p[0] - cx) - rot_a0;
  if (shift) r = floor(r / (M_PI / 12) + 0.5) * (M_PI / 12);
  o->rot = r;
  a->doc.dirty = 1;
}

static void
drag_create(App *a, Obj *o, double p[2])
{
  o->x = create_x0 < p[0] ? create_x0 : p[0];
  o->y = create_y0 < p[1] ? create_y0 : p[1];
  o->w = fabs(p[0] - create_x0);
  o->h = fabs(p[1] - create_y0);
  if (o->shape == SHAPE_LINE || o->shape == SHAPE_ARROW)
    o->line_up = p[1] < create_y0;
  a->doc.dirty = 1;
}

void
editor_motion(App *a, XMotionEvent *e)
{
  Slide *s = editor_slide(a);
  Obj *o = editor_sel(a);
  double sp[2], ox, oy, k;

  if (picker_shown()) {
    picker_motion(a, e);
    if (a->drag == DRAG_NONE) return;        /* the panel has the pointer */
  }
  if (a->drag == DRAG_NONE || !s) return;
  view(a, &ox, &oy, &k);

  if (a->drag == DRAG_TEXTSEL && a->editing) {
    Obj *eo = editor_sel(a);
    if (eo && eo->type == OBJ_TEXT) {
      double tp[2], nc;
      w2s(a, e->x, e->y, &tp[0], &tp[1]);
      nc = caret_at(eo, tp);
      if ((int)nc != a->caret) {
        a->caret = (int)nc;
        own_primary(a, eo);
        redraw(W_EDIT);
      }
    }
    return;
  }
  if (a->drag == DRAG_PAN) {
    a->panx = a->orig[0] - (e->x - pan_px) / k;
    a->pany = a->orig[1] - (e->y - pan_py) / k;
    {
      double mx = e->x - a->paste_mx, my = e->y - a->paste_my;
      if (mx * mx + my * my > 25) a->paste_pend = 0;  /* a pan, not a click */
    }
    redraw(W_EDIT);
    return;
  }
  if (!o) { a->drag = DRAG_NONE; return; }
  w2s(a, e->x, e->y, &sp[0], &sp[1]);
  undo_once(a);
  switch (a->drag) {
  case DRAG_MOVE:   drag_move(a, s, o, sp, k); break;
  case DRAG_RESIZE: drag_resize(a, s, o, sp, k, e->state & ShiftMask); break;
  case DRAG_ROTATE: drag_rotate(a, o, sp, e->state & ShiftMask); break;
  case DRAG_CREATE: drag_create(a, o, sp); break;
  default: break;
  }
  redraw(W_EDIT);
}

/* -------------------------------------------------------------------- keys */

static void
step_size(App *a, double f)
{
  Obj *o = editor_sel(a);
  if (!o || o->type != OBJ_TEXT) { msg(a, &c_err, "select a text object"); return; }
  font_set_size(a, o, em_hint(o->font) * f);
}

static void
nudge(App *a, int dx, int dy, int step)
{
  Obj *o = editor_sel(a);
  if (!o) return;
  o->x += dx * step;
  o->y += dy * step;
  a->doc.dirty = 1;
}

/*
 * A key that is text, typed into the text box being edited; keys.c sends
 * only those here, every command goes through the keymap.
 */
void
editor_key(App *a, XKeyEvent *e)
{
  Obj *o = editor_sel(a);
  char buf[64], *cp;
  KeySym ks = NoSymbol;
  int n;

  if (e->type != KeyPress || !a->editing) return;
  if (!o || o->type != OBJ_TEXT) { a->editing = 0; redraw(W_EDIT); return; }
  n = im_lookup(a, e, buf, sizeof buf - 1, &ks);
  if (n <= 0) return;                      /* the IME is not done        */
  buf[n] = 0;
  if ((unsigned char)buf[0] < 0x20 || buf[0] == 0x7f) return;
  kill_sel(a, o);
  for (cp = buf; *cp; cp++)
    if (*cp == '\r') *cp = '\n';
  text_insert(o, buf, &a->caret);
  a->doc.dirty = 1;
  redraw(W_EDIT);
}

static const char *tool_nm[] = {
  [TOOL_SELECT] = "select", [TOOL_TEXT] = "text", [TOOL_RECT] = "rectangle",
  [TOOL_RRECT] = "rounded rectangle", [TOOL_ELLIPSE] = "ellipse",
  [TOOL_LINE] = "line", [TOOL_ARROW] = "arrow", [TOOL_TRI] = "triangle",
  [TOOL_STAR] = "star", [TOOL_IMAGE] = "image", [TOOL_SVG] = "svg"
};

const char *
editor_tool_name(int tool)
{
  return tool >= 0 && tool < (int)(sizeof tool_nm / sizeof *tool_nm) &&
         tool_nm[tool] ? tool_nm[tool] : "";
}

void
editor_tool(App *a, int tool, int arg)
{
  (void)arg;
  if (a->editing) commit_edit(a);
  a->tool = (Tool)tool;
  msg(a, &c_dim, "tool: %s", editor_tool_name(tool));
}

/* the start of the line the caret is on, and its end */
static int
line_start(const char *t, int c)
{
  while (c > 0 && t[c - 1] != '\n') c--;
  return c;
}

static int
line_end(const char *t, int c)
{
  int n = (int)strlen(t);
  while (c < n && t[c] != '\n') c++;
  return c;
}

/*
 * cut the bytes [from, to) of a text; keep: also into the kill ring, 1 a
 * kill forward (joins after the previous kill), -1 a kill backward (joins
 * before it). from > to is a kill backward too, as kill-region with the
 * caret before the mark.
 */
static void
text_cut(App *a, Obj *o, int from, int to, int keep)
{
  int n = (int)strlen(o->text), back = keep < 0 || from > to;
  if (from > to) { int t = from; from = to; to = t; }
  if (from < 0) from = 0;
  if (to > n) to = n;
  if (to <= from) return;
  if (keep) kill_push(o->text + from, (size_t)(to - from), back ? -1 : 1);
  memmove(o->text + from, o->text + to, (size_t)(n - to + 1));
  a->caret = from;
  a->sel_anchor = -1;
  a->doc.dirty = 1;
}

/* ---------------------------------------------------------------- isearch */

/*
 * C-s / C-r, emacs's incremental search, over the text of every slide: the
 * string is typed in the minibuffer, and each change jumps to the first
 * text box at or after the match shown (before it, for C-r), across the
 * slides. The match is shown as the region of that text box: the editor
 * types into it while the search is open, so RET leaves the caret at the
 * end of the match, ready to type, and C-g goes back to where the search
 * started. Lower case matches both cases, as emacs's case-fold-search.
 */
static struct {
  int dir;                      /* 1 C-s, -1 C-r                          */
  int ms, mo, moff, mlen;       /* the match shown: slide, object, byte;  */
                                /* ms < 0: none yet                       */
  int failing, wrapped;
  int cur0, sel0, master0;      /* where it started                       */
  char last[256];               /* the previous search: C-s C-s takes it  */
} isr = { .ms = -1 };

static int
is_fold(const char *pat)
{
  for (const char *p = pat; *p; p++) if (isupper((unsigned char)*p)) return 0;
  return 1;
}

static int
is_match(const char *t, const char *pat, int fold)
{
  for (; *pat; t++, pat++) {
    if (!*t) return 0;
    if (fold ? tolower((unsigned char)*t) != tolower((unsigned char)*pat)
             : *t != *pat) return 0;
  }
  return 1;
}

/* the text of object o of slide s, NULL when it has none */
static const char *
is_text(App *a, int s, int o)
{
  Slide *sl;
  if (s < 0 || s >= a->doc.n) return NULL;
  sl = a->doc.slides[s];
  if (o < 0 || o >= sl->n) return NULL;
  if (sl->objs[o]->type != OBJ_TEXT || !sl->objs[o]->text) return NULL;
  return sl->objs[o]->text;
}

/*
 * The first match at or after (s, o, off) going forward, the last one at or
 * before it going back; 1 and the match in isr when found.
 */
static int
is_find(App *a, const char *pat, int s, int o, int off, int dir)
{
  int fold = is_fold(pat), plen = (int)strlen(pat);
  if (!plen) return 0;
  for (; dir > 0 ? s < a->doc.n : s >= 0; s += dir) {
    Slide *sl = s >= 0 && s < a->doc.n ? a->doc.slides[s] : NULL;
    if (!sl) continue;
    if (o == INT_MAX) o = sl->n - 1;
    for (; dir > 0 ? o < sl->n : o >= 0; o += dir) {
      const char *t = is_text(a, s, o);
      int n = t ? (int)strlen(t) : 0, i;
      if (t) {
        if (off == INT_MAX) off = n;
        if (dir > 0) {
          for (i = off < 0 ? 0 : off; i + plen <= n; i++)
            if ((t[i] & 0xc0) != 0x80 && is_match(t + i, pat, fold)) goto hit;
        } else {
          for (i = off > n - plen ? n - plen : off; i >= 0; i--)
            if ((t[i] & 0xc0) != 0x80 && is_match(t + i, pat, fold)) goto hit;
        }
      }
      off = dir > 0 ? 0 : INT_MAX;
      continue;
    hit:
      isr.ms = s; isr.mo = o; isr.moff = i; isr.mlen = plen;
      return 1;
    }
    o = dir > 0 ? 0 : INT_MAX;
  }
  return 0;
}

/* put the slide, the text box and the region of the match on screen */
static void
is_show(App *a)
{
  if (isr.ms < 0) return;
  a->edit_master = 0;
  a->cur = isr.ms;
  a->sel = isr.mo;
  a->editing = 1;
  a->sel_anchor = isr.moff;
  a->caret = isr.moff + isr.mlen;
  a->drag = DRAG_NONE;
  panel_show_cur(a);
}

static void
is_origin(App *a)
{
  a->editing = 0;
  a->sel_anchor = -1;
  a->edit_master = isr.master0;
  a->cur = isr.cur0 < a->doc.n ? isr.cur0 : a->doc.n - 1;
  a->sel = isr.sel0;
  panel_show_cur(a);
}

static void
is_label(App *a)
{
  snprintf(a->prompt_label, sizeof a->prompt_label, "%s%s%s",
           isr.failing ? "failing " : "", isr.wrapped ? "wrapped " : "",
           isr.dir > 0 ? "i-search" : "i-search backward");
}

void
editor_isearch_begin(App *a, int dir)
{
  if (!a->doc.n) { msg(a, &c_dim, "no slides to search"); return; }
  if (a->editing) commit_edit(a);
  isr.dir = dir;
  isr.ms = -1;
  isr.failing = isr.wrapped = 0;
  isr.cur0 = a->cur;
  isr.sel0 = a->sel;
  isr.master0 = a->edit_master;
  a->prompt_win = W_EDIT;
  app_ask(a, MP_ISEARCH, "i-search", "", CMP_ISEARCH);
  is_label(a);
}

/* the string changed: the match shown, or the place it started, onwards */
void
editor_isearch_update(App *a)
{
  const char *pat = a->prompt_buf;
  int s, o, off;
  if (!*pat) {
    isr.ms = -1;
    isr.failing = 0;
    is_origin(a);
  } else {
    if (isr.ms >= 0) s = isr.ms, o = isr.mo, off = isr.moff;
    else if (isr.dir > 0) s = isr.cur0, o = isr.sel0 > 0 ? isr.sel0 : 0, off = 0;
    else s = isr.cur0, o = isr.sel0 >= 0 ? isr.sel0 : INT_MAX, off = INT_MAX;
    isr.failing = !is_find(a, pat, s, o, off, isr.dir);
    if (!isr.failing) is_show(a);
    else if (isr.ms < 0) is_origin(a);
  }
  is_label(a);
  redraw(W_EDIT | W_PANEL);
}

/* C-s / C-r once more: the next match that way, round the deck once */
void
editor_isearch_next(App *a, int dir)
{
  const char *pat = a->prompt_buf;
  int found;
  if (!*pat) {                              /* C-s C-s: the last search */
    if (!isr.last[0]) { msg(a, &c_dim, "no previous search"); return; }
    snprintf(a->prompt_buf, sizeof a->prompt_buf, "%s", isr.last);
    a->prompt_sel = (int)strlen(a->prompt_buf);
    isr.dir = dir;
    editor_isearch_update(a);
    return;
  }
  if (dir != isr.dir) {                     /* turning round stays put */
    isr.dir = dir;
    is_label(a);
    redraw(W_EDIT | W_PANEL);
    return;
  }
  if (isr.failing) {                        /* again at the end: wrap */
    found = dir > 0 ? is_find(a, pat, 0, 0, 0, 1)
                    : is_find(a, pat, a->doc.n - 1, INT_MAX, INT_MAX, -1);
    if (found) isr.wrapped = 1, msg(a, &c_warn, "wrapped");
  } else if (isr.ms < 0)
    found = 0;
  else
    found = is_find(a, pat, isr.ms, isr.mo, isr.moff + dir, dir);
  isr.failing = !found;
  if (found) is_show(a);
  else msg(a, &c_err, "failing i-search: %s - C-%c again wraps", pat,
           dir > 0 ? 's' : 'r');
  is_label(a);
  redraw(W_EDIT | W_PANEL);
}

void
editor_isearch_done(App *a, int keep)
{
  if (*a->prompt_buf)
    snprintf(isr.last, sizeof isr.last, "%.255s", a->prompt_buf);
  if (keep && isr.ms >= 0 && is_text(a, isr.ms, isr.mo)) {
    is_show(a);
    undo_push(a);                    /* typing starts here, as start_edit */
    a->sel_anchor = -1;
    msg(a, &c_dim, "found - typing at the match, C-g finishes");
  } else {
    is_origin(a);
    if (!keep) msg(a, &c_dim, "quit");
  }
  isr.ms = -1;
  redraw(W_EDIT | W_PANEL);
}

/* where the last C-y put its text, for M-y to replace it */
static Obj *yank_obj;
static int yank_at;

/* the commands of the text box being typed into */
static void
text_cmd(App *a, Obj *o, int op)
{
  const char *t;
  int c, motion = 1, old;

  if (!o->text) o->text = xstrdup("");
  t = o->text;
  c = caret_clamp(o, a->caret);
  old = c;
  switch (op) {
  case ET_FWD_CHAR:  a->caret = u8_next(t, c); break;
  case ET_BACK_CHAR: a->caret = u8_prev(t, c); break;
  case ET_NEXT_LINE: caret_line(a, o, 1); break;
  case ET_PREV_LINE: caret_line(a, o, -1); break;
  case ET_FWD_WORD:  a->caret = word_fwd(t, c); break;
  case ET_BACK_WORD: a->caret = word_back(t, c); break;
  case ET_BOL:       a->caret = line_start(t, c); break;
  case ET_EOL:       a->caret = line_end(t, c); break;
  case ET_BOT:       a->caret = 0; break;
  case ET_EOT:       a->caret = (int)strlen(t); break;
  default: motion = 0; break;
  }
  if (motion) {
    /* S-motion starts a region where the caret was, as in emacs */
    if (keys_shift && a->sel_anchor < 0) a->sel_anchor = old;
    return;
  }
  switch (op) {
  case ET_DEL_CHAR:
    if (a->sel_anchor >= 0 && a->sel_anchor != c) kill_sel(a, o);
    else text_delete(o, &a->caret, 1), a->doc.dirty = 1;
    break;
  case ET_BACK_DEL:
    if (a->sel_anchor >= 0 && a->sel_anchor != c) kill_sel(a, o);
    else text_delete(o, &a->caret, -1), a->doc.dirty = 1;
    break;
  case ET_KILL_WORD:      text_cut(a, o, c, word_fwd(t, c), 1); break;
  case ET_BACK_KILL_WORD: text_cut(a, o, word_back(t, c), c, -1); break;
  case ET_KILL_LINE: {
    int e = line_end(t, c);
    text_cut(a, o, c, e == c && t[e] == '\n' ? e + 1 : e, 1);  /* joins */
    break;
  }
  case ET_KILL_REGION:
  case ET_COPY_REGION:
    if (a->sel_anchor < 0 || a->sel_anchor == c) {
      msg(a, &c_dim, "no region - C-SPC sets the mark");
      break;
    }
    if (op == ET_COPY_REGION) {
      int lo = c < a->sel_anchor ? c : a->sel_anchor;
      int hi = c < a->sel_anchor ? a->sel_anchor : c;
      kill_push(t + lo, (size_t)(hi - lo), c < a->sel_anchor ? -1 : 1);
      a->sel_anchor = -1;
      msg(a, &c_ok, "copied");
    } else
      text_cut(a, o, a->sel_anchor, c, 1);
    break;
  case ET_YANK:
    if (kill_empty()) {                   /* nothing cut here: PRIMARY */
      a->paste_pend = 1;
      primary_request(a);
      break;
    }
    kill_sel(a, o);
    yank_obj = o;
    yank_at = a->caret;
    text_insert(o, kill_yank(), &a->caret);
    a->doc.dirty = 1;
    break;
  case ET_YANK_POP: {
    const char *k = kill_yank_pop();
    if (!k || yank_obj != o || yank_at > a->caret) {
      msg(a, &c_dim, "the previous key was not a yank - C-y yanks first");
      break;
    }
    text_cut(a, o, yank_at, a->caret, 0);
    text_insert(o, k, &a->caret);
    a->doc.dirty = 1;
    msg(a, &c_dim, "kill ring: %d entries", kill_ring_size());
    break;
  }
  case ET_SET_MARK:
    a->sel_anchor = c;
    msg(a, &c_dim, "mark set");
    break;
  case ET_MARK_ALL:
    a->sel_anchor = 0;
    a->caret = (int)strlen(t);
    break;
  case ET_NEWLINE:
    kill_sel(a, o);
    text_insert(o, "\n", &a->caret);
    a->doc.dirty = 1;
    break;
  case ET_QUIT:                     /* the region first, then the box */
    if (a->sel_anchor >= 0 && a->sel_anchor != c) { a->sel_anchor = -1; break; }
    /* FALLTHROUGH */
  case ET_FINISH:
    commit_edit(a);
    break;
  default: break;
  }
}

/* the commands of the canvas and the text box; keys.c names them */
void
editor_cmd(App *a, int op, int arg)
{
  Slide *s = editor_slide(a);
  Obj *o = editor_sel(a);
  int step = arg > 0 ? arg : 1;

  if (op >= ET_FWD_CHAR) {
    if (!a->editing || !o || o->type != OBJ_TEXT) {
      msg(a, &c_dim, "not typing in a text box - RET or a double click starts");
      return;
    }
    text_cmd(a, o, op);
    redraw(W_EDIT);
    return;
  }
  if (!s) return;
  switch (op) {
  case EC_MORPH: morph_copy(a); break;
  case EC_NEXT_OBJ: cycle_sel(a, 1); break;
  case EC_PREV_OBJ: cycle_sel(a, -1); break;
  case EC_NUDGE_L: nudge(a, -1, 0, step); break;
  case EC_NUDGE_R: nudge(a, 1, 0, step); break;
  case EC_NUDGE_U: nudge(a, 0, -1, step); break;
  case EC_NUDGE_D: nudge(a, 0, 1, step); break;
  case EC_SIZE_UP: step_size(a, 1.15); break;
  case EC_SIZE_DOWN: step_size(a, 1 / 1.15); break;
  case EC_FLIP_LINE:
    if (o && o->type == OBJ_SHAPE &&
        (o->shape == SHAPE_LINE || o->shape == SHAPE_ARROW)) {
      o->line_up = !o->line_up;
      a->doc.dirty = 1;
      msg(a, &c_ok, "diagonal %s", o->line_up ? "bottom-left to top-right"
                                              : "top-left to bottom-right");
    } else
      msg(a, &c_err, "select a line or arrow");
    break;
  case EC_COPY_OBJ:
  case EC_KILL_OBJ:
    if (!o) { msg(a, &c_err, "nothing selected"); break; }
    if (a->clip) obj_free(a->clip);
    a->clip = obj_copy(o, 0);
    if (op == EC_KILL_OBJ) { del_sel(a); msg(a, &c_ok, "cut"); }
    else msg(a, &c_ok, "copied");
    break;
  case EC_YANK_OBJ:
    if (!a->clip) { msg(a, &c_err, "nothing copied - M-w copies, C-w cuts"); break; }
    {
      Obj *cp = obj_copy(a->clip, 0);
      undo_push(a);
      cp->x = (a->doc.w - cp->w) / 2;
      cp->y = (a->doc.h - cp->h) / 2;
      slide_add(s, cp, -1);
      a->sel = s->n - 1;
      a->doc.dirty = 1;
      msg(a, &c_ok, "pasted at the centre");
    }
    break;
  case EC_EDIT_TEXT:
    if (!o || o->type != OBJ_TEXT) { msg(a, &c_err, "select a text box"); break; }
    if (!o->text) o->text = xstrdup("");
    undo_push(a);
    a->editing = 1;
    a->caret = (int)strlen(o->text);
    a->sel_anchor = -1;
    a->drag = DRAG_NONE;
    msg(a, &c_ok, "typing - ESC or C-g finishes");
    break;
  case EC_DESELECT:
    a->sel = -1; a->drag = DRAG_NONE;
    a->n_gx = a->n_gy = 0; a->has_dist = 0;
    break;
  case EC_TALK_LENGTH: {
    char init[16] = "";
    if (a->doc.duration > 0)
      snprintf(init, sizeof init, "%d:%02d",
               (int)a->doc.duration / 60, (int)fmod(a->doc.duration, 60.0));
    ask(a, PM_DURATION, "talk length (min or m:s, 0 ends it)", init);
    break;
  }
  default: break;
  }
  redraw(W_EDIT | W_PANEL);
}

/* ------------------------------------------------------------------ prompt */

void
editor_prompt_accept(App *a, const char *val)
{
  int kind = pending;
  Obj *o = editor_sel(a);
  pending = PM_NONE;
  if (!val || !*val) { redraw(W_EDIT); return; }
  switch (kind) {
  case PM_IMG: case PM_SVG:
    insert_media(a, kind == PM_SVG, val);
    break;
  case PM_FONT: {
    PangoFontDescription *fd = pango_font_description_from_string(val);
    char *str;
    if (!o || o->type != OBJ_TEXT) { msg(a, &c_err, "select a text object"); break; }
    if (!fd) { msg(a, &c_err, "bad font description"); break; }
    str = pango_font_description_to_string(fd);
    free(o->font);
    o->font = xstrdup(str);
    g_free(str);
    pango_font_description_free(fd);
    text_grow(o);
    a->doc.dirty = 1;
    msg(a, &c_ok, "font %s", o->font);
    break;
  }
  case PM_SIZE:
    if (!o || o->type != OBJ_TEXT) { msg(a, &c_err, "select a text object"); break; }
    font_set_size(a, o, atof(val));
    break;
  case PM_CLR:
    if (!o) { msg(a, &c_err, "nothing selected"); break; }
    editor_apply_colour(a, val);   /* same path, undo and all */
    break;
  case PM_DURATION: {
    int mins = 0, secs = 0;
    if (strchr(val, ':')) {
      if (sscanf(val, "%d:%d", &mins, &secs) != 2) {
        msg(a, &c_err, "not a length: %s", val); break;
      }
    } else {
      char *end;
      double m = strtod(val, &end);
      while (*end == ' ') end++;
      if (*end) { msg(a, &c_err, "not a length: %s", val); break; }
      mins = (int)m;                      /* a plain number is minutes */
      secs = (int)((m - mins) * 60);
    }
    if (mins < 0 || secs < 0 || secs >= 60) {
      msg(a, &c_err, "not a length: %s", val); break;
    }
    undo_push(a);
    a->doc.duration = mins * 60.0 + secs;
    a->doc.dirty = 1;
    msg(a, &c_ok, a->doc.duration > 0
        ? "the talk is %d:%02d long - the presenter counts it down"
        : "no talk length - the clock only counts", mins, secs);
    break;
  }
  case PM_STROKE: {
    char *end;
    double sw = strtod(val, &end);
    if (!o || o->type != OBJ_SHAPE) { msg(a, &c_err, "select a shape"); break; }
    while (*end == ' ') end++;
    if (*end || sw < 0) { msg(a, &c_err, "not a width: %s", val); break; }
    undo_push(a);
    o->stroke_w = sw;               /* 0 = filled, with no edge at all */
    a->doc.dirty = 1;
    msg(a, &c_ok, "outline %.2f", sw);
    break;
  }
  default: break;
  }
  redraw(W_EDIT | W_PANEL);
}

/* --------------------------------------------------------------- pickers */

/*
 * A value chosen in a picker goes to the selection when it can take it;
 * with nothing selected it becomes the default for what is created next,
 * so a colour picked over an empty canvas is the colour the next shape or
 * text box is drawn in.
 */
static char   def_family[128];             /* "" = what obj_new gives    */
static double def_pt;                      /* 0 = the object's own size  */
static double def_rgb[3] = { -1, -1, -1 };

static void
use_defaults(Obj *o)
{
  PangoFontDescription *fd;
  char *str;

  if (!o) return;
  if (def_rgb[0] >= 0) {
    o->r = def_rgb[0]; o->g = def_rgb[1]; o->b = def_rgb[2];
  }
  if (o->type != OBJ_TEXT || (!def_family[0] && !(def_pt > 0))) return;
  fd = pango_font_description_from_string(o->font ? o->font : "Sans 32");
  if (!fd) return;
  if (def_family[0]) pango_font_description_set_family(fd, def_family);
  if (def_pt > 0)
    pango_font_description_set_size(fd, (int)(def_pt * PANGO_SCALE));
  str = pango_font_description_to_string(fd);
  free(o->font);
  o->font = xstrdup(str);
  g_free(str);
  pango_font_description_free(fd);
}

void
editor_apply_font_family(App *a, const char *family)
{
  Obj *o = editor_sel(a);
  PangoFontDescription *fd;
  char *str;

  if (!family || !*family) return;
  if (!o || o->type != OBJ_TEXT) {              /* the default it is    */
    snprintf(def_family, sizeof def_family, "%s", family);
    msg(a, &c_ok, "the next text: %s", def_family);
    redraw(W_EDIT);
    return;
  }
  undo_push(a);
  fd = pango_font_description_from_string(o->font ? o->font : "Sans 32");
  if (!fd) return;
  pango_font_description_set_family(fd, family);
  str = pango_font_description_to_string(fd);
  free(o->font);
  o->font = xstrdup(str);
  g_free(str);
  pango_font_description_free(fd);
  text_grow(o);
  a->doc.dirty = 1;
  msg(a, &c_ok, "font %s", o->font);
  redraw(W_EDIT | W_PANEL);
}

void
editor_apply_font_size(App *a, double pt)
{
  Obj *o = editor_sel(a);

  if (!(pt > 0)) return;
  if (!o || o->type != OBJ_TEXT) {
    def_pt = pt;
    msg(a, &c_ok, "the next text: %.0f pt", pt);
    redraw(W_EDIT);
    return;
  }
  undo_push(a);
  font_set_size(a, o, pt);
  redraw(W_EDIT | W_PANEL);
}

void
editor_apply_colour(App *a, const char *hex)
{
  Obj *o = editor_sel(a);
  double rgb[3];

  if (!hex_rgb(hex, rgb)) { msg(a, &c_err, "not a color: %s", hex); return; }
  if (!o) {
    def_rgb[0] = rgb[0]; def_rgb[1] = rgb[1]; def_rgb[2] = rgb[2];
    msg(a, &c_ok, "the next object: %s", hex);
    redraw(W_EDIT);
    redraw(W_TOOLS);
    return;
  }
  undo_push(a);
  o->r = rgb[0]; o->g = rgb[1]; o->b = rgb[2];
  if (o->type == OBJ_SHAPE) {
    /* a shape's fill is born from its ink and follows it; only its
       alpha is of its own, so Ctrl+F alone makes it transparent */
    o->fr = rgb[0]; o->fg = rgb[1]; o->fb = rgb[2];
  }
  a->doc.dirty = 1;
  msg(a, &c_ok, "color %s", hex);
  redraw(W_EDIT | W_PANEL);
  redraw(W_TOOLS);
}

void
editor_current_font(App *a, char *family, int n, double *pt)
{
  Obj *o = editor_sel(a);
  char desc[160];
  PangoFontDescription *fd;

  if (o && o->type == OBJ_TEXT && o->font)
    snprintf(desc, sizeof desc, "%s", o->font);
  else if (def_family[0] || def_pt > 0)
    snprintf(desc, sizeof desc, "%s %.0f",
             def_family[0] ? def_family : "Sans",
             def_pt > 0 ? def_pt : 32);
  else
    snprintf(desc, sizeof desc, "Sans 32");
  fd = pango_font_description_from_string(desc);
  if (family && n > 0)
    snprintf(family, n, "%s",
             fd ? pango_font_description_get_family(fd) : "Sans");
  if (pt) {
    *pt = fd ? pango_font_description_get_size(fd) / (double)PANGO_SCALE : 32;
    if (!(*pt > 0)) *pt = 32;
  }
  if (fd) pango_font_description_free(fd);
}

void
editor_current_colour(App *a, char *hex, int n)
{
  Obj *o = editor_sel(a);
  double r = 1, g = 1, b = 1;

  if (o) { r = o->r; g = o->g; b = o->b; }
  else if (def_rgb[0] >= 0) { r = def_rgb[0]; g = def_rgb[1]; b = def_rgb[2]; }
  snprintf(hex, n, "%02x%02x%02x", (int)(r * 255 + .5),
           (int)(g * 255 + .5), (int)(b * 255 + .5));
}

/* the text prompts, still the way in for an exact value */
void editor_ask_font(App *a)   { ask_obj(a, PM_FONT); }
void editor_ask_size(App *a)   { ask_obj(a, PM_SIZE); }
void editor_ask_colour(App *a) { ask_obj(a, PM_CLR); }
