/*
 * render.c - drawing of slides and objects (see veda.h).
 *
 * Everything is drawn in slide units: the caller sets the cairo matrix
 * (cairo_scale for the zoom level) before calling, and font sizes in
 * obj->font are slide units too, so they scale with the matrix.
 *
 * Text is laid out with pango, which shapes and orders Arabic and other
 * RTL scripts; obj->rtl only picks the base paragraph direction.
 *
 * Images (gdk-pixbuf) and SVG documents (librsvg) are cached by path,
 * render_flush_images() drops both caches when the document changes.
 */
#include "veda.h"

#if defined(__has_include) && __has_include(<cairo-image-surface.h>)
#  include <cairo-image-surface.h>   /* newer cairo keeps these apart */
#endif
#include <gdk-pixbuf/gdk-pixbuf.h>

#if defined(__has_include) && __has_include(<librsvg/librsvg.h>)
#  include <librsvg/librsvg.h>
#else
#  include <librsvg/rsvg.h>      /* pulls in rsvg-cairo.h as well */
#endif

#ifndef MIN
#define MIN(a,b) ((a)<(b)?(a):(b))
#endif
#ifndef MAX
#define MAX(a,b) ((a)>(b)?(a):(b))
#endif
#define TAU (2.0*M_PI)
#define FALLBACK_FONT "Sans 18"

/* small math helpers ---------------------------------------------- */

static double clampd(double v, double lo, double hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

static double lerp(double a, double b, double t) {
  return a + (b - a) * t;
}

/* rotation from a to b along the shortest way */
static double lerp_rot(double a, double b, double t) {
  double d = fmod(b - a, TAU);
  if (d >  M_PI) d -= TAU;
  if ( d < -M_PI) d += TAU;
  return a + d * t;
}

/* cubic ease in / out (smoothstep) */
static double ease01(double t) {
  t = clampd(t, 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

/* --------------------------------------------------------- caches */

typedef struct {
  char             path[PATH_MAX];  /* "" = free entry           */
  GdkPixbuf       *pb;              /* image, NULL if not an image */
  cairo_surface_t *srf;             /* pb as a cairo surface     */
  RsvgHandle      *h;               /* svg document              */
} Rsrc;

#define RSRC_MAX 96
static Rsrc rsrc[RSRC_MAX];
static int  rsrc_next;

static void rsrc_release(Rsrc *e) {
  if (e->pb)  { g_object_unref(e->pb);            e->pb = NULL; }
  if (e->srf) { cairo_surface_destroy(e->srf);    e->srf = NULL; }
  if (e->h)   { g_object_unref(e->h);             e->h = NULL; }
  e->path[0] = 0;
}

static Rsrc *rsrc_find(const char *path) {
  if (!path || !*path) return NULL;
  for (int i = 0; i < RSRC_MAX; i++)
    if (rsrc[i].path[0] && !strcmp(rsrc[i].path, path)) return &rsrc[i];
  return NULL;
}

/* entry for path, evicting an empty / failed / the oldest slot */
static Rsrc *rsrc_slot(const char *path) {
  Rsrc *e = rsrc_find(path);
  if (e) return e;
  if (!path || !*path) return NULL;
  for (int i = 0; i < RSRC_MAX; i++)            /* free slot        */
    if (!rsrc[i].path[0]) { e = &rsrc[i]; break; }
  if (!e)
    for (int i = 0; i < RSRC_MAX; i++)          /* failed load      */
      if (!rsrc[i].pb && !rsrc[i].h) { e = &rsrc[i]; break; }
  if (!e) {                                     /* round robin      */
    e = &rsrc[rsrc_next];
    rsrc_next = (rsrc_next + 1) % RSRC_MAX;
  }
  rsrc_release(e);
  g_strlcpy(e->path, path, sizeof e->path);
  return e;
}

/* GdkPixbuf -> cairo ARGB32 surface (premultiplied, native endian) */
#if G_BYTE_ORDER == G_LITTLE_ENDIAN
#define PIX32(a,r,g,b) ((guint32)(a)<<24|(guint32)(r)<<16|(guint32)(g)<<8|(guint32)(b))
#else
#define PIX32(a,r,g,b) ((guint32)(r)<<24|(guint32)(g)<<16|(guint32)(b)<<8|(guint32)(a))
#endif

static cairo_surface_t *surface_from_pixbuf(GdkPixbuf *pb) {
  int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
  int rowstride = gdk_pixbuf_get_rowstride(pb);
  int nch = gdk_pixbuf_get_n_channels(pb);
  gboolean has_a = gdk_pixbuf_get_has_alpha(pb);
  if (w <= 0 || h <= 0) return NULL;
  if (nch != 1 && nch != 2 && nch != 3 && nch != 4) return NULL;

  cairo_surface_t *srf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
  if (cairo_surface_status(srf) != CAIRO_STATUS_SUCCESS) {
    cairo_surface_destroy(srf);
    return NULL;
  }
  cairo_surface_flush(srf);
  unsigned char *dst = cairo_image_surface_get_data(srf);
  int ds = cairo_image_surface_get_stride(srf);
  if (!dst) { cairo_surface_destroy(srf); return NULL; }

  const guchar *px = gdk_pixbuf_get_pixels(pb);
  for (int y = 0; y < h; y++) {
    const guchar *s = px + (size_t)y * (size_t)rowstride;
    guint32 *d = (guint32 *)(dst + (size_t)y * (size_t)ds);
    for (int x = 0; x < w; x++, s += nch) {
      guint r, g, b, a = 255;
      if (nch >= 3) {
        r = s[0]; g = s[1]; b = s[2];
        if (nch == 4 && has_a) a = s[3];
      } else {                                  /* gray, maybe + alpha */
        r = g = b = s[0];
        if (nch == 2 && has_a) a = s[1];
      }
      if (a != 255) { r = r * a / 255; g = g * a / 255; b = b * a / 255; }
      d[x] = PIX32(a, r, g, b);
    }
  }
  cairo_surface_mark_dirty(srf);
  return srf;
}

/* cached pixbuf for path (NULL if it cannot be read; failures stick) */
static GdkPixbuf *get_pixbuf(const char *path) {
  Rsrc *e = rsrc_find(path);
  if (e) return e->pb;
  e = rsrc_slot(path);
  if (!e) return NULL;

  GError *err = NULL;
  GdkPixbuf *pb = gdk_pixbuf_new_from_file(path, &err);
  if (!pb) { g_clear_error(&err); return NULL; }
  if (gdk_pixbuf_get_bits_per_sample(pb) != 8) {   /* cairo wants 8 bpc */
    GdkPixbuf *c8 = gdk_pixbuf_scale_simple(pb, gdk_pixbuf_get_width(pb),
                                            gdk_pixbuf_get_height(pb),
                                            GDK_INTERP_BILINEAR);
    if (!c8) { g_object_unref(pb); return NULL; }
    g_object_unref(pb);
    pb = c8;
  }
  e->pb = pb;
  e->srf = surface_from_pixbuf(pb);
  if (!e->srf) g_clear_object(&e->pb);
  return e->pb;
}

/* cached svg document (NULL if it cannot be read) */
static RsvgHandle *get_svg(const char *path) {
  Rsrc *e = rsrc_find(path);
  if (e) return e->h;
  e = rsrc_slot(path);
  if (!e) return NULL;

  GError *err = NULL;
  e->h = rsvg_handle_new_from_file(path, &err);
  if (!e->h) g_clear_error(&err);
  return e->h;
}

void render_flush_images(void) {
  for (int i = 0; i < RSRC_MAX; i++) rsrc_release(&rsrc[i]);
  rsrc_next = 0;
}

/* -------------------------------------------------------- layout */

PangoLayout *obj_layout(cairo_t *cr, Obj *o, const char *text) {
  PangoLayout *l = pango_cairo_create_layout(cr);

  PangoFontDescription *fd =
      pango_font_description_from_string(o->font && *o->font ? o->font : FALLBACK_FONT);
  pango_layout_set_font_description(l, fd);
  pango_font_description_free(fd);

  if (!text) text = o->text;
  if (o->w > 1) {
    pango_layout_set_width(l, (int)(o->w * PANGO_SCALE));
    pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
  }
  if (o->align == ALIGN_CENTER)     pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
  else if (o->align == ALIGN_RIGHT) pango_layout_set_alignment(l, PANGO_ALIGN_RIGHT);
  else                              pango_layout_set_alignment(l, PANGO_ALIGN_LEFT);

  pango_context_set_base_dir(pango_layout_get_context(l),
                             o->rtl ? PANGO_DIRECTION_RTL
                                    : PANGO_DIRECTION_NEUTRAL);
  /* slide text: 1 pt == 1 slide unit, independent of screen dpi */
  pango_cairo_context_set_resolution(pango_layout_get_context(l), 72);
  pango_layout_context_changed(l);
  pango_layout_set_text(l, text ? text : "", -1);
  return l;
}

/* ------------------------------------------------------------ paths */

/* line / arrow endpoints in the local box; 0 = TL->BR, 1 = BL->TR */
static void line_ends(const Obj *o, double *x1, double *y1,
                      double *x2, double *y2) {
  if (o->line_up) { *x1 = 0;   *y1 = o->h; *x2 = o->w; *y2 = 0;   }
  else            { *x1 = 0;   *y1 = 0;    *x2 = o->w; *y2 = o->h; }
}

static void rrect_path(cairo_t *cr, double w, double h, double r) {
  if (r > w / 2) r = w / 2;
  if (r > h / 2) r = h / 2;
  if (r < 0) r = 0;
  cairo_new_sub_path(cr);
  cairo_arc(cr, w - r, r,     r, -M_PI / 2, 0);
  cairo_arc(cr, w - r, h - r, r, 0,          M_PI / 2);
  cairo_arc(cr, r,     h - r, r, M_PI / 2,   M_PI);
  cairo_arc(cr, r,     r,     r, M_PI,       3 * M_PI / 2);
  cairo_close_path(cr);
}

/*
 * Shape path in local coordinates: the box is (0,0,w,h) - the caller
 * has already moved the origin to the box top-left and applied the
 * rotation around the box center. No painting here.
 */
void obj_path(cairo_t *cr, Obj *o) {
  double w = o->w, h = o->h;
  if (w <= 0 || h <= 0) { cairo_rectangle(cr, 0, 0, 0, 0); return; }
  double cx = w / 2, cy = h / 2;

  switch (o->shape) {
  case SHAPE_RECT:
    cairo_rectangle(cr, 0, 0, w, h);
    break;
  case SHAPE_RRECT:
    rrect_path(cr, w, h, MIN(w, h) * 0.18);
    break;
  case SHAPE_ELLIPSE:
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_scale(cr, cx, cy);
    cairo_arc(cr, 0, 0, 1, 0, TAU);
    cairo_restore(cr);
    break;
  case SHAPE_TRI:
    cairo_move_to(cr, cx, 0);
    cairo_line_to(cr, w,  h);
    cairo_line_to(cr, 0,  h);
    cairo_close_path(cr);
    break;
  case SHAPE_STAR: {                        /* 5 points, inner 0.4 */
    for (int i = 0; i < 10; i++) {
      double ang = -M_PI / 2 + i * M_PI / 5;
      double k = (i & 1) ? 0.4 : 1.0;
      double px = cx + cx * k * cos(ang);
      double py = cy + cy * k * sin(ang);
      if (i == 0) cairo_move_to(cr, px, py);
      else        cairo_line_to(cr, px, py);
    }
    cairo_close_path(cr);
    break;
  }
  case SHAPE_LINE:
  case SHAPE_ARROW: {
    double x1, y1, x2, y2;
    line_ends(o, &x1, &y1, &x2, &y2);
    cairo_move_to(cr, x1, y1);
    cairo_line_to(cr, x2, y2);
    break;
  }
  }
}

/* ------------------------------------------------------- draw parts */

/*
 * Objects whose file could not be read. The interface draws a placeholder,
 * which is enough for a person looking at a slide; --render runs without a
 * screen, so the names are kept for render_missing() and its exit status.
 */
#define MISS_MAX 4
static int  miss_total;
static char miss_name[MISS_MAX][PATH_MAX];

static void
miss_note(const char *path)
{
  int free_slot = -1;
  const char *name = path ? path : "";

  if (miss_total < INT_MAX) miss_total++;
  for (int i = 0; i < MISS_MAX; i++) {
    if (!strcmp(miss_name[i], name)) return;             /* known already */
    if (free_slot < 0 && !miss_name[i][0]) free_slot = i;
  }
  if (free_slot < 0) return;            /* full: the count still says how many */
  g_strlcpy(miss_name[free_slot], name, PATH_MAX);
}

int
render_missing(char paths[][PATH_MAX], int max)
{
  int n = miss_total;

  for (int i = 0; i < max; i++)
    g_strlcpy(paths[i], i < MISS_MAX ? miss_name[i] : "", PATH_MAX);
  miss_total = 0;
  memset(miss_name, 0, sizeof miss_name);
  return n;
}

/* missing / unreadable file: dashed box and a short label */
static void draw_missing(cairo_t *cr, const Obj *o, const char *label) {
  double lw = o->stroke_w > 0.5 ? o->stroke_w : 1.5;
  miss_note(o->path);
  cairo_save(cr);
  cairo_set_source_rgb(cr, c_err.r, c_err.g, c_err.b);
  cairo_set_line_width(cr, lw);
  double dash[2] = { 6 * lw, 4 * lw };
  cairo_set_dash(cr, dash, 2, 0);
  cairo_rectangle(cr, lw / 2, lw / 2, MAX(o->w - lw, 0), MAX(o->h - lw, 0));
  cairo_stroke(cr);
  cairo_set_dash(cr, NULL, 0, 0);

  PangoLayout *l = pango_cairo_create_layout(cr);
  PangoFontDescription *fd = pango_font_description_from_string(FALLBACK_FONT);
  pango_layout_set_font_description(l, fd);
  pango_font_description_free(fd);
  pango_layout_set_text(l, label, -1);
  int pw = 0, ph = 0;
  pango_layout_get_pixel_size(l, &pw, &ph);
  cairo_translate(cr, (o->w - pw) / 2, (o->h - ph) / 2);
  pango_cairo_show_layout(cr, l);
  g_object_unref(l);
  cairo_restore(cr);
}

/*
 * The one rule for where text lands inside its box: the layout, shrunk to
 * fit, and where its origin has to go for the block to sit in the box. The
 * painter and obj_ink_bbox() both come here, so a guide number can never
 * disagree with the letters on the screen.
 */
static void text_fit(PangoLayout *l, Obj *o, PangoRectangle *ink,
                     double *s, double *ox, double *oy) {
  PangoRectangle lo;
  int pw = 0, ph = 0;
  double bx = 0;

  pango_layout_get_pixel_size(l, &pw, &ph);
  pango_layout_get_pixel_extents(l, ink, &lo);
  *s = 1; *ox = 0; *oy = 0;
  if (pw <= 0 || ph <= 0) return;

  /* shrink to fit the box */
  if ((double)pw > o->w + 0.5 || (double)ph > o->h + 0.5) {
    double sc = MIN(o->w / pw, o->h / ph);
    if (sc > 0.001) *s = sc;
  }
  if (o->align == ALIGN_CENTER)      bx = (o->w - pw * *s) / 2;
  else if (o->align == ALIGN_RIGHT)  bx =  o->w - pw * *s;

  /* pango already offsets the run by lo.x / lo.y */
  *ox = bx - lo.x * *s;
  *oy = (o->h - ph * *s) / 2 - lo.y * *s;
}

static void draw_text_obj(cairo_t *cr, Obj *o, const char *text) {
  if (!text || !*text) return;

  PangoLayout *l = obj_layout(cr, o, text);
  PangoRectangle ink;
  double s, ox, oy;

  text_fit(l, o, &ink, &s, &ox, &oy);
  if (s <= 0.001) { g_object_unref(l); return; }

  cairo_save(cr);
  cairo_translate(cr, ox, oy);
  if (s != 1.0) cairo_scale(cr, s, s);
  cairo_set_source_rgb(cr, o->r, o->g, o->b);
  pango_cairo_show_layout(cr, l);
  cairo_restore(cr);

  g_object_unref(l);
}

/*
 * The box of an object as the user sees it, in slide coordinates: a shape's
 * own box, but the INK of a text object. The box of a text object is a
 * layout frame - the width its text wraps at and the height it shrinks to -
 * and it can be many times bigger than the word inside it, so snapping, the
 * guides and the numbers they print ask about the letters, not the frame.
 * The frame stays what you click, grab and resize.
 */
void obj_ink_bbox(Obj *o, double out[4]) {
  if (!o) { out[0] = out[1] = out[2] = out[3] = 0; return; }
  if (o->type != OBJ_TEXT || !o->text || !*o->text) { obj_bbox(o, out); return; }

  cairo_surface_t *sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
  cairo_t *cr = cairo_create(sf);
  PangoLayout *l = obj_layout(cr, o, o->text);
  PangoRectangle ink;
  double s, ox, oy;
  double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;

  text_fit(l, o, &ink, &s, &ox, &oy);
  if (s > 0.001 && ink.width > 0 && ink.height > 0)
    for (int i = 0; i < 4; i++) {
      double lx = o->x + ox + ((i & 1) ? ink.x + ink.width  : ink.x) * s;
      double ly = o->y + oy + ((i & 2) ? ink.y + ink.height : ink.y) * s;
      double wx, wy;
      obj_wpt(o, lx, ly, &wx, &wy);
      if (wx < x0) x0 = wx;
      if (wx > x1) x1 = wx;
      if (wy < y0) y0 = wy;
      if (wy > y1) y1 = wy;
    }
  g_object_unref(l);
  cairo_destroy(cr);
  cairo_surface_destroy(sf);

  if (x1 < x0) { obj_bbox(o, out); return; }   /* no ink: the frame it is */
  out[0] = x0; out[1] = y0; out[2] = x1; out[3] = y1;
}

/* asset paths in objects are relative to the document, like the format */
static void draw_image(cairo_t *cr, App *a, Obj *o) {
  char *rp = doc_resolve(&a->doc, o->path);
  if (!rp || !get_pixbuf(rp)) { free(rp); draw_missing(cr, o, "img?"); return; }
  Rsrc *e = rsrc_find(rp);
  free(rp);
  if (!e || !e->srf) { draw_missing(cr, o, "img?"); return; }

  double iw = cairo_image_surface_get_width(e->srf);
  double ih = cairo_image_surface_get_height(e->srf);
  if (o->w <= 0 || o->h <= 0 || iw < 1 || ih < 1) return;

  cairo_save(cr);
  cairo_scale(cr, o->w / iw, o->h / ih);     /* stretch into the box */
  cairo_pattern_t *pat = cairo_pattern_create_for_surface(e->srf);
  cairo_pattern_set_filter(pat, CAIRO_FILTER_BEST);
  cairo_set_source(cr, pat);
  cairo_pattern_destroy(pat);
  cairo_rectangle(cr, 0, 0, iw, ih);
  cairo_clip(cr);
  cairo_paint(cr);
  cairo_restore(cr);
}

static void draw_svg(cairo_t *cr, App *a, Obj *o) {
  char *rp = doc_resolve(&a->doc, o->path);
  RsvgHandle *h = rp ? get_svg(rp) : NULL;
  free(rp);
  if (!h) { draw_missing(cr, o, "svg?"); return; }
  RsvgRectangle vp = { 0, 0, o->w, o->h };

  /* an SVG with no width, height or viewBox keeps its own user units, which
     may be larger than the box it was dropped into: clip, so that no object
     ever paints outside the frame the editor draws and the guides measure */
  cairo_save(cr);
  cairo_rectangle(cr, 0, 0, o->w, o->h);
  cairo_clip(cr);
  if (!rsvg_handle_render_document(h, cr, &vp, NULL)) draw_missing(cr, o, "svg?");
  cairo_restore(cr);
}

static void stroke_line(cairo_t *cr, double lw) {
  cairo_set_line_width(cr, lw);
  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
  cairo_stroke(cr);
}

static void draw_shape(cairo_t *cr, Obj *o) {
  double lw = MAX(o->stroke_w, 0.1);
  double x1, y1, x2, y2;

  if (o->shape == SHAPE_LINE || o->shape == SHAPE_ARROW) {
    line_ends(o, &x1, &y1, &x2, &y2);
    double dx = x2 - x1, dy = y2 - y1;
    double len = sqrt(dx * dx + dy * dy);
    if (len < 1e-6) return;
    double ux = dx / len, uy = dy / len;
    cairo_set_source_rgb(cr, o->r, o->g, o->b);

    if (o->shape == SHAPE_LINE) {
      cairo_move_to(cr, x1, y1);
      cairo_line_to(cr, x2, y2);
      stroke_line(cr, lw);
      return;
    }
    /* arrow: shaft up to the head base, then a filled head at the end */
    double hl = MIN(12.0 + lw * 4.0, 0.28 * len);
    double hw = 0.55 * hl;
    double bx = x2 - ux * hl, by = y2 - uy * hl;
    cairo_move_to(cr, x1, y1);
    cairo_line_to(cr, bx, by);
    stroke_line(cr, lw);
    double px = -uy * hw, py = ux * hw;
    cairo_move_to(cr, bx + px, by + py);
    cairo_line_to(cr, x2, y2);
    cairo_line_to(cr, bx - px, by - py);
    cairo_close_path(cr);
    cairo_fill(cr);
    return;
  }

  /*
   * Two passes over the same path: the fill in its own colour at its own
   * alpha, then the outline in the ink. The object alpha is applied by
   * render_obj() (a group when it is below 1), so fa is used as it is and
   * a shape can be a transparent wash with a hard opaque edge.
   */
  obj_path(cr, o);
  double fa = o->fa > 1.0 ? 1.0 : o->fa;    /* a hand written file may
                                               ask for more than opaque */
  if (fa > 0.0) {
    cairo_set_source_rgba(cr, o->fr, o->fg, o->fb, fa);
    if (o->stroke_w <= 0) { cairo_fill(cr); return; }  /* 0: no outline    */
    cairo_fill_preserve(cr);                /* the path stays for the ink */
  } else if (o->stroke_w <= 0) {
    cairo_new_path(cr);                     /* nothing asked for at all   */
    return;
  }
  cairo_set_source_rgb(cr, o->r, o->g, o->b);
  stroke_line(cr, lw);
}

static void draw_content(cairo_t *cr, App *a, Obj *o, const char *text) {
  switch (o->type) {
  case OBJ_TEXT:  draw_text_obj(cr, o, text); break;
  case OBJ_IMAGE: draw_image(cr, a, o);       break;
  case OBJ_SVG:   draw_svg(cr, a, o);         break;
  case OBJ_SHAPE: draw_shape(cr, o);          break;
  }
}

/* ------------------------------------------------------- objects */

/* move the origin to the box top-left, rotated around the center */
static void obj_local(cairo_t *cr, const Obj *o) {
  cairo_translate(cr, o->x + o->w / 2, o->y + o->h / 2);
  cairo_rotate(cr, o->rot);
  cairo_translate(cr, -o->w / 2, -o->h / 2);
}

void render_obj(cairo_t *cr, App *a, Obj *o,
                const char *text_override, double alpha_mul) {
  if (!o) return;
  double alpha = clampd(o->a * alpha_mul, 0.0, 1.0);
  if (alpha <= 0.0) return;

  cairo_save(cr);
  obj_local(cr, o);
  if (alpha >= 0.999) {
    draw_content(cr, a, o, text_override ? text_override : o->text);
  } else {
    cairo_push_group(cr);                 /* fill and stroke blend once */
    draw_content(cr, a, o, text_override ? text_override : o->text);
    cairo_pop_group_to_source(cr);
    cairo_paint_with_alpha(cr, alpha);
  }
  cairo_restore(cr);
}

/* ---------------------------------------------------------- slides */

/* slide units -> view: fit the doc into w x h, centered */
static void slide_view(App *a, cairo_t *cr, double w, double h) {
  double dw = a->doc.w > 0 ? a->doc.w : SLIDE_W;
  double dh = a->doc.h > 0 ? a->doc.h : SLIDE_H;
  double k = MIN(w / dw, h / dh);
  if (!(k > 0) || k > 1e6) k = 1.0;           /* broken doc / view */
  cairo_translate(cr, (w - dw * k) / 2, (h - dh * k) / 2);
  cairo_scale(cr, k, k);
}

static void slide_bg(Slide *s, double out[3]) {
  if (s && s->has_bg) {
    out[0] = clampd(s->bg[0], 0, 1);
    out[1] = clampd(s->bg[1], 0, 1);
    out[2] = clampd(s->bg[2], 0, 1);
  } else {
    out[0] = out[1] = out[2] = 0.0;       /* default: black, like chrome */
  }
}

void render_slide(App *a, Slide *s, cairo_t *cr, double w, double h) {
  if (!a || !cr) return;
  cairo_save(cr);
  slide_view(a, cr, w, h);

  double bg[3];
  slide_bg(s, bg);
  cairo_set_source_rgb(cr, bg[0], bg[1], bg[2]);
  cairo_rectangle(cr, 0, 0, a->doc.w, a->doc.h);
  cairo_fill(cr);

  if (a->doc.master)
    for (int i = 0; i < a->doc.master->n; i++)
      render_obj(cr, a, a->doc.master->objs[i], NULL, 1.0);
  if (s)
    for (int i = 0; i < s->n; i++)
      render_obj(cr, a, s->objs[i], NULL, 1.0);
  cairo_restore(cr);
}

/* ----------------------------------------------------------- morph */

void render_obj_morph(cairo_t *cr, App *a, Obj *from, Obj *to, double t) {
  if (!to) {
    if (from) render_obj(cr, a, from, NULL, 1.0 - t);
    return;
  }
  if (!from) { render_obj(cr, a, to, NULL, t); return; }
  t = clampd(t, 0.0, 1.0);

  /* interpolated geometry / color; strings stay owned by from / to */
  Obj m = *to;
  m.x         = lerp(from->x, to->x, t);
  m.y         = lerp(from->y, to->y, t);
  m.w         = lerp(from->w, to->w, t);
  m.h         = lerp(from->h, to->h, t);
  m.rot       = lerp_rot(from->rot, to->rot, t);
  m.stroke_w  = lerp(from->stroke_w, to->stroke_w, t);
  m.r         = lerp(from->r, to->r, t);
  m.g         = lerp(from->g, to->g, t);
  m.b         = lerp(from->b, to->b, t);
  m.a         = lerp(from->a, to->a, t);
  m.fr        = lerp(from->fr, to->fr, t);      /* a filled shape can morph
                                                   to an outline only one */
  m.fg        = lerp(from->fg, to->fg, t);
  m.fb        = lerp(from->fb, to->fb, t);
  m.fa        = lerp(from->fa, to->fa, t);
  m.line_up   = t < 0.5 ? from->line_up   : to->line_up;

  if (from->type != to->type) {           /* cross-fade both sides */
    Obj f = m;
    f.type  = from->type;
    f.shape = from->shape;
    f.text  = from->text;
    f.font  = from->font;
    f.path  = from->path;
    f.align = from->align;
    f.rtl   = from->rtl;
    render_obj(cr, a, &f, NULL, 1.0 - t);
    render_obj(cr, a, &m, NULL, t);
    return;
  }

  if (to->type == OBJ_TEXT &&
      (g_strcmp0(from->text, to->text) || g_strcmp0(from->font, to->font))) {
    Obj f = m;                            /* from's text, morphed box */
    f.text  = from->text;
    f.font  = from->font;
    f.align = from->align;
    f.rtl   = from->rtl;
    render_obj(cr, a, &f, from->text, 1.0 - t);
    render_obj(cr, a, &m, to->text,   t);
    return;
  }

  render_obj(cr, a, &m, NULL, 1.0);
}

void render_slide_morph(App *a, Slide *from, Slide *to, double t,
                        cairo_t *cr, double w, double h) {
  if (!a || !cr) return;
  double e = ease01(t);

  cairo_save(cr);
  slide_view(a, cr, w, h);

  double b0[3], b1[3], bg[3];
  slide_bg(from, b0);
  slide_bg(to, b1);
  for (int i = 0; i < 3; i++) bg[i] = lerp(b0[i], b1[i], e);
  cairo_set_source_rgb(cr, bg[0], bg[1], bg[2]);
  cairo_rectangle(cr, 0, 0, a->doc.w, a->doc.h);
  cairo_fill(cr);

  if (a->doc.master)                     /* master is the same on both */
    for (int i = 0; i < a->doc.master->n; i++)
      render_obj(cr, a, a->doc.master->objs[i], NULL, 1.0);

  if (to) {
    for (int i = 0; i < to->n; i++) {
      Obj *o = to->objs[i], *f = NULL;
      if (from && o->id[0]) f = slide_find_id(from, o->id);
      if (f) render_obj_morph(cr, a, f, o, e);
      else   render_obj(cr, a, o, NULL, e);           /* fade in */
    }
  }
  if (from)
    for (int i = 0; i < from->n; i++) {
      Obj *o = from->objs[i];
      if (to && o->id[0] && slide_find_id(to, o->id)) continue;
      render_obj(cr, a, o, NULL, 1.0 - e);            /* fade out */
    }
  cairo_restore(cr);
}

cairo_surface_t *render_thumb(App *a, Slide *s, int w, int h) {
  if (w < 1) w = 1;
  if (h < 1) h = 1;
  cairo_surface_t *srf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
  if (cairo_surface_status(srf) != CAIRO_STATUS_SUCCESS) return srf;
  cairo_t *cr = cairo_create(srf);
  render_slide(a, s, cr, w, h);
  cairo_destroy(cr);
  cairo_surface_flush(srf);
  return srf;
}
