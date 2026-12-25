/*
 * icons.c - the neon line icons of the tools window (see icon_surface()).
 *
 * Every icon is designed in a 24x24 unit space and painted twice over
 * identical geometry: first a wide translucent stroke of the tint (the
 * neon halo), then the crisp core stroke, so the core always sits exactly
 * in the middle of its glow. Marks that read as solid - the drop, the
 * front square of the stacking icons, the anchor nodes - are filled in the
 * core pass instead of being stroked; their halo is the same wide stroke.
 *
 * Geometry only, no text, no pango, no bitmaps: a glyph such as the "A" of
 * IC_FONT is built from paths, so an icon is pure vector at every size. The
 * strokes are design units and the caller only ever sets one scale
 * (cairo_scale(px / UNIT)), so nothing about a mark - its proportions, its
 * weight, the room its glow needs - depends on how many pixels it lands on.
 * The tools window asks for 12..128 px (ICON_MIN/ICON_MAX there); more is
 * fine, icon_surface() caps at 1024.
 *
 * The surfaces stay owned by the cache in this file: icon_surface() hands
 * out a pointer for the duration of a draw - it survives until the process
 * ends, or until its entry is evicted and ICO_PIN further evictions have
 * passed - and the caller never destroys it.
 *
 * MIT License.
 */
#include "veda.h"

/* ---------------------------------------------------------------- design */

#define UNIT    24.0      /* design space: an icon is drawn in 24x24 units */
#define INK_W   1.8       /* core stroke, in design units                  */
#define HALO_W  5.0       /* glow stroke: half of it falls outside the ink */
#define HALO_A  0.22      /* glow alpha, times the tint's own alpha        */
#define MARGIN  3.2       /* the closest ink in the sheet sits this far from
                           * an edge, so the HALO_W/2 glow fits the surface
                           * at every px: ic_clr and ic_sel are the marks
                           * that come closest, ic_svg used to reach 2.9   */

#define TAU (2.0*M_PI)

/* Every length above is a design unit and icon_draw() scales the whole
   space by px/UNIT, so an icon's proportions, its stroke weight and the
   room its glow needs are the same at 12 px as at 96 px. The one thing the
   geometry has to keep is checked here: half the glow stroke must fit
   inside MARGIN. What MARGIN cannot promise is a whole device pixel: below
   about 24 px the last antialiased pixel of the glow of the tightest marks
   (ic_svg, ic_sel, ic_clr, ic_fit) still lands on the border of the surface
   - measured 32/255 of alpha at 20 px, nothing from 48 px up. The five
   marks at the end of the file keep their ink more than four units from
   every edge and are clean at every size; HALO_W 4.0 is what the older
   ones would need. */
_Static_assert(HALO_W / 2 <= MARGIN, "the glow would be clipped by the surface");

enum { PASS_GLOW = 0, PASS_CORE = 1 };

static Color tint;                    /* colour of the current icon draw */

static void ink(cairo_t *cr, double a) {
  cairo_set_source_rgba(cr, tint.r, tint.g, tint.b, tint.a * a);
}

/* ------------------------------------------------------------- geometry */

static void ln(cairo_t *cr, double x0, double y0, double x1, double y1) {
  cairo_move_to(cr, x0, y0);
  cairo_line_to(cr, x1, y1);
}

static void line_path(cairo_t *cr, const double *p, int n) {  /* open, n pts */
  cairo_move_to(cr, p[0], p[1]);
  for (int i = 1; i < n; i++) cairo_line_to(cr, p[2*i], p[2*i+1]);
}

static void poly_path(cairo_t *cr, const double *p, int n) {  /* closed      */
  line_path(cr, p, n);
  cairo_close_path(cr);
}

static void box_path(cairo_t *cr, double x, double y, double w, double h) {
  cairo_rectangle(cr, x, y, w, h);                /* 90 degree corners      */
}

static void rbox_path(cairo_t *cr, double x, double y, double w,
                      double h, double r) {
  if (r > w / 2) r = w / 2;
  if (r > h / 2) r = h / 2;
  cairo_new_sub_path(cr);
  cairo_arc(cr, x + w - r, y + r,     r, -M_PI / 2, 0);
  cairo_arc(cr, x + w - r, y + h - r, r, 0,          M_PI / 2);
  cairo_arc(cr, x + r,     y + h - r, r, M_PI / 2,   M_PI);
  cairo_arc(cr, x + r,     y + r,     r, M_PI,       3 * M_PI / 2);
  cairo_close_path(cr);
}

static void circle_path(cairo_t *cr, double cx, double cy, double r) {
  cairo_new_sub_path(cr);
  cairo_arc(cr, cx, cy, r, 0, TAU);
  cairo_close_path(cr);
}

/*
 * Small solid mark: a circle thinner than half the stroke width, so both
 * passes turn it into a filled dot instead of a ring - dots, nodes and
 * suns are plain marks of the tint.
 */
static void dot_path(cairo_t *cr, double cx, double cy, double r) {
  circle_path(cr, cx, cy, r);
}

/* an open arrow head: tip at (tx,ty), pointing along the unit (dx,dy) */
static void head_path(cairo_t *cr, double tx, double ty,
                      double dx, double dy, double arm) {
  double bx = tx - dx * arm, by = ty - dy * arm,   /* back from the tip */
         px = -dy * arm * 0.8, py = dx * arm * 0.8;

  cairo_move_to(cr, bx + px, by + py);
  cairo_line_to(cr, tx,      ty);
  cairo_line_to(cr, bx - px, by - py);
}

/* the letter A: two diagonals plus the crossbar between the legs */
static void letter_a(cairo_t *cr, double cx, double top, double bot,
                     double half) {
  double y = bot - (bot - top) * 0.30,        /* the crossbar        */
         k = half * (y - top) / (bot - top);  /* the legs reach here */

  cairo_move_to(cr, cx - half, bot);
  cairo_line_to(cr, cx,        top);
  cairo_line_to(cr, cx + half, bot);
  ln(cr, cx - k, y, cx + k, y);
}

/* --------------------------------------------------------------- passes */

/* the two neon passes of a line: wide halo, then the core of width w */
static void neon_w(cairo_t *cr, int pass, double w) {
  if (pass == PASS_GLOW) { ink(cr, HALO_A); cairo_set_line_width(cr, HALO_W); }
  else                   { ink(cr, 1.0);    cairo_set_line_width(cr, w);      }
  cairo_stroke(cr);
}

static void neon(cairo_t *cr, int pass) { neon_w(cr, pass, INK_W); }

/* the same two passes for a mark that reads as solid: the halo is the wide
   stroke of its contour, the core is a fill (even-odd, so a sub-path can
   stay as a highlight) */
static void neon_fill(cairo_t *cr, int pass) {
  if (pass == PASS_GLOW) {
    ink(cr, HALO_A);
    cairo_set_line_width(cr, HALO_W);
    cairo_stroke(cr);
    return;
  }
  ink(cr, 1.0);
  cairo_fill(cr);
}

/* ---------------------------------------------------------------- icons */

/* mouse pointer: closed arrow with a tail */
static void ic_sel(cairo_t *cr, int pass) {
  static const double p[] = {
    6.6,  3.2,   6.6, 17.4,  10.6, 13.8,  12.6, 19.4,
   14.9, 18.4,  12.9, 12.9,  18.4, 12.9
  };
  poly_path(cr, p, 7);
  neon(cr, pass);
}

/* serif T: bar with serifed ends, stem, serif at the foot */
static void ic_txt(cairo_t *cr, int pass) {
  ln(cr,  4.8,  4.4, 19.2,  4.4);                  /* bar       */
  ln(cr,  4.8,  4.4,  4.8,  6.8);
  ln(cr, 19.2,  4.4, 19.2,  6.8);
  ln(cr, 12.0,  4.4, 12.0, 19.8);                  /* stem      */
  ln(cr,  9.2, 19.8, 14.8, 19.8);                  /* foot      */
  neon(cr, pass);
}

static void ic_rect(cairo_t *cr, int pass) {
  box_path(cr, 4.0, 4.0, 16.0, 16.0);
  neon(cr, pass);
}

static void ic_rrect(cairo_t *cr, int pass) {
  rbox_path(cr, 4.0, 4.0, 16.0, 16.0, 4.0);
  neon(cr, pass);
}

static void ic_ell(cairo_t *cr, int pass) {
  circle_path(cr, 12.0, 12.0, 8.2);
  neon(cr, pass);
}

/* 45 degree line with a node dot at both ends */
static void ic_line(cairo_t *cr, int pass) {
  ln(cr,  5.8, 18.2, 18.2,  5.8);
  dot_path(cr,  5.8, 18.2, 0.45);
  dot_path(cr, 18.2,  5.8, 0.45);
  neon(cr, pass);
}

static void ic_arrow(cairo_t *cr, int pass) {
  ln(cr,  4.0, 12.0, 20.0, 12.0);
  head_path(cr, 20.0, 12.0, 1, 0, 5.0);     /* head, opening leftwards   */
  neon(cr, pass);
}

static void ic_tri(cairo_t *cr, int pass) {
  static const double p[] = { 12.0, 3.6,  20.4, 19.6,  3.6, 19.6 };
  poly_path(cr, p, 3);
  neon(cr, pass);
}

/*
 * Five points, inner radius as in the star shape of render.c; the ten
 * vertices of r=8.8 / r=3.7 around (12,12.2) are spelled out so the file
 * needs no trigonometry.
 */
static void ic_star(cairo_t *cr, int pass) {
  static const double p[] = {
    12.00,  3.40,  14.17,  9.21,  20.37,  9.48,  15.52, 13.34,
    17.17, 19.32,  12.00, 15.90,   6.83, 19.32,   8.48, 13.34,
     3.63,  9.48,   9.83,  9.21
  };
  poly_path(cr, p, 10);
  neon(cr, pass);
}

/* picture frame, with a sun and a range of mountains */
static void ic_img(cairo_t *cr, int pass) {
  static const double m[] = {
    5.6, 16.6,  9.8, 11.2,  12.8, 14.8,  15.2, 12.2,  18.6, 16.6
  };
  rbox_path(cr, 3.6, 4.8, 16.8, 14.4, 2.6);
  line_path(cr, m, 5);
  dot_path(cr, 8.0, 9.2, 0.5);
  neon(cr, pass);
}

/* bezier with its two anchor nodes and the handle of one of them */
static void ic_svg(cairo_t *cr, int pass) {
  cairo_move_to(cr,  5.1, 18.3);
  cairo_curve_to(cr, 13.2, 18.2,  6.4,  7.0, 14.8,  7.0);
  neon(cr, pass);

  ln(cr, 14.8,  7.0, 19.6,  3.4);        /* handle, a construction line */
  dot_path(cr, 19.6,  3.4, 0.45);
  neon_w(cr, pass, 1.0);

  box_path(cr,  3.4, 16.6, 3.4, 3.4);    /* the two anchors, hollow,      *
                                          * each centred on its node: the *
                                          * left one used to reach 2.9,   *
                                          * inside MARGIN of the surface  */
  box_path(cr, 13.1,  5.3, 3.4, 3.4);
  neon(cr, pass);
}

/* two squares: the one behind shows only its upper-left corner */
static void ic_dup(cairo_t *cr, int pass) {
  static const double p[] = { 14.6, 4.2,  4.2, 4.2,  4.2, 14.6 };
  line_path(cr, p, 3);
  box_path(cr, 7.8, 7.8, 12.4, 12.4);
  neon(cr, pass);
}

/* trash can: lid with its tab, can, two ribs */
static void ic_del(cairo_t *cr, int pass) {
  ln(cr,  4.6,  6.4, 19.4,  6.4);                  /* lid       */
  cairo_move_to(cr,  9.8,  6.4);                   /* tab       */
  cairo_line_to(cr,  9.8,  4.2);
  cairo_line_to(cr, 14.2,  4.2);
  cairo_line_to(cr, 14.2,  6.4);
  cairo_move_to(cr,  6.4,  9.2);                   /* can       */
  cairo_line_to(cr,  6.4, 20.0);
  cairo_line_to(cr, 17.6, 20.0);
  cairo_line_to(cr, 17.6,  9.2);
  ln(cr,  9.8, 11.8,  9.8, 17.2);                  /* ribs      */
  ln(cr, 14.2, 11.8, 14.2, 17.2);
  neon(cr, pass);
}

/* stacking: outlined square behind, solid one in front, arrow */
static void ic_fr(cairo_t *cr, int pass) {
  box_path(cr,  3.8,  3.8, 8.8, 8.8);       /* back: outlined    */
  ln(cr, 17.4,  8.8, 17.4,  3.4);           /* arrow up          */
  head_path(cr, 17.4, 3.4, 0, -1, 2.8);
  neon(cr, pass);

  box_path(cr, 10.8, 11.0, 8.8, 8.8);       /* front: solid, and
                                               painted last, so it
                                               covers what is behind */
  neon_fill(cr, pass);
}

static void ic_bk(cairo_t *cr, int pass) {
  box_path(cr, 10.8, 11.0, 8.8, 8.8);       /* back: outlined    */
  neon(cr, pass);

  box_path(cr,  3.8,  3.8, 8.8, 8.8);       /* front: solid      */
  neon_fill(cr, pass);

  ln(cr, 17.4,  3.6, 17.4,  9.0);           /* arrow down        */
  head_path(cr, 17.4, 9.0, 0, 1, 2.8);
  neon(cr, pass);
}

static void ic_font(cairo_t *cr, int pass) {
  letter_a(cr, 12.0, 3.6, 20.4, 8.4);
  neon(cr, pass);
}

/* a small and a large A, sharing one baseline */
static void ic_size(cairo_t *cr, int pass) {
  letter_a(cr,  8.4,  6.4, 20.4, 4.9);
  letter_a(cr, 17.0, 11.8, 20.4, 3.3);
  neon(cr, pass);
}

/* paint drop, with the highlight left out of the fill */
static void ic_clr(cairo_t *cr, int pass) {
  cairo_move_to(cr, 12.0,  3.2);
  cairo_curve_to(cr, 13.6,  8.0, 18.6, 11.0, 18.6, 14.2);
  cairo_arc(cr, 12.0, 14.2, 6.6, 0, M_PI);
  cairo_curve_to(cr,  5.4, 11.0, 10.4,  8.0, 12.0, 3.2);
  cairo_close_path(cr);
  circle_path(cr, 9.6, 12.8, 1.7);          /* highlight         */
  neon_fill(cr, pass);
}

/* RTL paragraph: bars aligned right, arrow pointing left */
static void ic_dir(cairo_t *cr, int pass) {
  ln(cr,  6.4,  4.6, 20.0,  4.6);
  ln(cr,  4.6,  8.9, 20.0,  8.9);
  ln(cr,  9.8, 13.2, 20.0, 13.2);
  ln(cr, 14.6, 17.6,  4.6, 17.6);           /* arrow shaft       */
  head_path(cr,  4.6, 17.6, -1, 0, 2.7);    /* head to the left  */
  neon(cr, pass);
}

/* zoom to fit: four corner brackets and the slide inside */
static void ic_fit(cairo_t *cr, int pass) {
  static const double b[][6] = {
    {  3.6,  9.0,  3.6,  3.6,  9.0,  3.6 },     /* top left      */
    { 15.0,  3.6, 20.4,  3.6, 20.4,  9.0 },     /* top right     */
    { 20.4, 15.0, 20.4, 20.4, 15.0, 20.4 },     /* bottom right  */
    {  9.0, 20.4,  3.6, 20.4,  3.6, 15.0 }      /* bottom left   */
  };

  for (int i = 0; i < 4; i++) line_path(cr, b[i], 3);
  box_path(cr, 8.6, 8.6, 6.8, 6.8);
  neon(cr, pass);
}

/*
 * Text alignment: four bars of different length, held on one edge. The top
 * bar sits where IC_DIR's does, so the paragraph and the alignment marks
 * read as a family. The pitch leaves more dark between two bars than a bar
 * is wide and the lengths differ by a quarter of the span or more, so a
 * 20 px cell still counts four separate lines instead of one glowing block.
 * The stack is symmetric about the middle of the design space, which leaves
 * the glow HALO_W/2 and 2.1 units of room at every edge: its last
 * antialiased pixel row stays inside the surface at every px, down to 12.
 * `at` is an Align from the model, which is what the buttons set.
 */
#define ALN_TOP  4.6         /* the first bar            */
#define ALN_DY   ((24.0 - 2 * ALN_TOP) / 3)  /* bar pitch */
#define ALN_A    5.2         /* the bars span at most from */
#define ALN_B    19.2        /* ... to here                */

static void aln(cairo_t *cr, int pass, int at) {
  static const double len[] = { 1.0, 0.45, 0.76, 0.28 };  /* of the span */
  const double span = ALN_B - ALN_A;

  for (int i = 0; i < (int)(sizeof len / sizeof *len); i++) {
    double w = span * len[i], y = ALN_TOP + i * ALN_DY, x0, x1;

    if (at == ALIGN_LEFT)       { x0 = ALN_A;     x1 = ALN_A + w; }
    else if (at == ALIGN_RIGHT) { x0 = ALN_B - w; x1 = ALN_B;     }
    else                        { x0 = 12.0 - w / 2; x1 = 12.0 + w / 2; }
    ln(cr, x0, y, x1, y);
  }
  neon(cr, pass);
}

static void ic_aln_l(cairo_t *cr, int pass) { aln(cr, pass, ALIGN_LEFT);  }
static void ic_aln_c(cairo_t *cr, int pass) { aln(cr, pass, ALIGN_CENTER);}
static void ic_aln_r(cairo_t *cr, int pass) { aln(cr, pass, ALIGN_RIGHT); }

/*
 * No fill: a hollow square crossed by one diagonal, the outline-only mark
 * of the drawing tools - the answer IC_CLR's solid drop does not give. It
 * cannot be a plain hollow square, that is IC_RECT, so it is a smaller
 * square, and something in it.
 */
static void ic_nofill(cairo_t *cr, int pass) {
  box_path(cr, 5.2, 5.2, 13.6, 13.6);
  ln(cr,  7.2,  7.2, 16.8, 16.8);           /* the interior diagonal */
  neon(cr, pass);
}

/*
 * Outline width: three parallel strokes of increasing weight, drawn at
 * their own widths, so the ladder is the same at 20 px as at 96 px.
 */
static void ic_stroke(cairo_t *cr, int pass) {
  static const double y[] = {  5.6, 12.0, 18.4 };
  static const double w[] = {  0.9,  1.8,  2.9 };

  for (int i = 0; i < 3; i++) {
    ln(cr,  4.8, y[i], 19.2, y[i]);
    neon_w(cr, pass, w[i]);
  }
}

/*
 * The window icon: a slide on a stand - the screen, a line of content on
 * it, and the three legs of an easel under it.
 */
static void ic_veda(cairo_t *cr, int pass) {
  box_path(cr, 3.6, 4.0, 16.8, 10.4);              /* the slide    */
  ln(cr,  6.6,  8.0, 13.2,  8.0);                  /* a title      */
  ln(cr,  6.6, 11.0, 10.8, 11.0);                  /* and a line   */
  ln(cr, 12.0, 14.4,  7.4, 20.6);                  /* the legs     */
  ln(cr, 12.0, 14.4, 16.6, 20.6);
  ln(cr, 12.0, 14.4, 12.0, 19.0);
  neon(cr, pass);
}

/* ---------------------------------------------------------------- table */

typedef void (*IconFn)(cairo_t *cr, int pass);

static const IconFn icon_fn[IC_N] = {
  [IC_SEL]   = ic_sel,    [IC_TXT]   = ic_txt,   [IC_RECT]  = ic_rect,
  [IC_RRECT] = ic_rrect,  [IC_ELL]   = ic_ell,   [IC_LINE]  = ic_line,
  [IC_ARROW] = ic_arrow,  [IC_TRI]   = ic_tri,   [IC_STAR]  = ic_star,
  [IC_IMG]   = ic_img,    [IC_SVG]   = ic_svg,   [IC_DUP]   = ic_dup,
  [IC_DEL]   = ic_del,    [IC_FR]    = ic_fr,    [IC_BK]    = ic_bk,
  [IC_FONT]  = ic_font,   [IC_SIZE]  = ic_size,  [IC_CLR]   = ic_clr,
  [IC_DIR]   = ic_dir,    [IC_FIT]   = ic_fit,
  [IC_ALN_L] = ic_aln_l,  [IC_ALN_C] = ic_aln_c, [IC_ALN_R] = ic_aln_r,
  [IC_NOFILL]= ic_nofill, [IC_STROKE]= ic_stroke, [IC_VEDA] = ic_veda
};

/* halo and core over the same geometry, at px x px device pixels */
static cairo_surface_t *
icon_draw(int id, int px, const Color *col)
{
  cairo_surface_t *sft;
  cairo_t *cr;
  double s = (double)px / UNIT;

  if (!icon_fn[id]) return NULL;                 /* id without a drawing */
  sft = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
  if (cairo_surface_status(sft)) { cairo_surface_destroy(sft); return NULL; }
  tint = *col;
  cr = cairo_create(sft);
  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
  cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
  /* one scale for the whole design: every number a drawing function uses
     is a design unit, so px only picks the resolution, never the shape */
  cairo_scale(cr, s, s);
  for (int pass = PASS_GLOW; pass <= PASS_CORE; pass++) {
    icon_fn[id](cr, pass);
    cairo_new_path(cr);                      /* nothing left over */
  }
  cairo_destroy(cr);
  if (cairo_surface_status(sft)) { cairo_surface_destroy(sft); return NULL; }
  return sft;
}

/* --------------------------------------------------------------- cache */

/*
 * Fixed array keyed by (id, px, colour) - the colour with its alpha, which
 * the tools window takes from the selected object - least recently used by
 * monotone tick: an entry lives until the process ends unless the array
 * fills up, in which case the least recently asked-for entry is dropped.
 *
 * A dropped entry must not take its surface with it right away. A caller
 * borrows a surface for the duration of one draw and never destroys it, and
 * a redraw asks for one cell after the other, so the cache can already be
 * turning over (a resize drag makes every request a miss) while a surface
 * fetched earlier in the same draw is still being painted. A retired surface
 * therefore goes to ico_retire(), which frees it only once ICO_PIN further
 * evictions have passed: the largest draw is one surface per tools window
 * cell - 25 of them today - and no caller has ever needed one longer.
 */
typedef struct {
  int              id, px;
  Color            col;
  cairo_surface_t *sft;                     /* NULL = free entry   */
  unsigned         tick;                    /* last use, 0 = never */
} Ico;

#define ICO_MAX 96
#define ICO_PIN 48                            /* more than one draw holds */
static Ico      ico[ICO_MAX];
static unsigned ico_tick;
static cairo_surface_t *ico_pin[ICO_PIN];     /* the retire ring         */
static unsigned ico_pin_next;

static void
ico_retire(cairo_surface_t *sft)
{
  if (!sft) return;          /* nothing to keep, and no slot used up */
  if (ico_pin[ico_pin_next]) cairo_surface_destroy(ico_pin[ico_pin_next]);
  ico_pin[ico_pin_next] = sft;
  ico_pin_next = (ico_pin_next + 1) % ICO_PIN;
}

cairo_surface_t *
icon_surface(int id, int px, const Color *col)
{
  Ico *e = NULL;

  /* px 0 and a negative px (an unmap or resize storm can hand one over)
     would mean a 0 x 0 surface: no entry, and no cache slot used */
  if (!col || id < 0 || id >= IC_N || px < 1 || px > 1024) return NULL;
  ico_tick++;

  for (int i = 0; i < ICO_MAX; i++)                    /* hit        */
    if (ico[i].sft && ico[i].id == id && ico[i].px == px &&
        !memcmp(&ico[i].col, col, sizeof *col)) { e = &ico[i]; break; }
  if (!e)
    for (int i = 0; i < ICO_MAX; i++)                  /* free slot  */
      if (!ico[i].sft) { e = &ico[i]; break; }
  if (!e) {                                            /* LRU        */
    e = &ico[0];
    for (int i = 1; i < ICO_MAX; i++)
      if (ico[i].tick < e->tick) e = &ico[i];
    ico_retire(e->sft);
    e->sft = NULL;
  }

  if (!e->sft) {                                /* draw, and only then  */
    e->sft = icon_draw(id, px, col);            /* commit the key: an   */
    if (!e->sft) { e->tick = 0; return NULL; }  /* empty draw stays a   */
  }                                             /* free entry           */
  e->id = id;
  e->px = px;
  e->col = *col;
  e->tick = ico_tick;
  return e->sft;
}
