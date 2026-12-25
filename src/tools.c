/*
 * tools.c - the floating tools window: a grid of neon icon buttons for
 * the tools (Tool ids) and the commands (ACT_*, run through
 * editor_action()). The window never takes keyboard focus; it only shows
 * the tooltip of the hovered button in the status bars.
 *
 * The grid is 2 cells wide; a cell is a square whose size follows the
 * window, so the layout is recomputed for every draw and every motion
 * event and the window adapts while the WM resizes it.
 *
 * MIT License.
 */
#include "veda.h"

#define COLS      2         /* buttons per row                            */
#define CELL_MIN  (bar_h)          /* never draw a button smaller than this  */
#define ICON_MIN  (bar_h * 0.57)   /* an icon stays legible in a small cell  */
#define ICON_MAX  (bar_h * 6)      /* ... and never needs a bigger one       */

/* cell.act: < 100 is a Tool id, >= 100 an ACT_* command, SEP a hairline */
#define SEP       (-1)

/* tip: the command a click runs, so the status bar can name it and its
   keys (keys.c), as M-x and the help do */
typedef struct { int icon; int act; const char *tip; } Cell;

static const Cell cell[] = {
  { IC_SEL,   TOOL_SELECT,  "tool-select"            },
  { IC_TXT,   TOOL_TEXT,    "tool-text"              },
  { IC_RECT,  TOOL_RECT,    "tool-rectangle"         },
  { IC_RRECT, TOOL_RRECT,   "tool-rounded-rectangle" },
  { IC_ELL,   TOOL_ELLIPSE, "tool-ellipse"           },
  { IC_LINE,  TOOL_LINE,    "tool-line"              },
  { IC_ARROW, TOOL_ARROW,   "tool-arrow"             },
  { IC_TRI,   TOOL_TRI,     "tool-triangle"          },
  { IC_STAR,  TOOL_STAR,    "tool-star"              },
  { IC_IMG,   ACT_IMG,      "insert-image"           },
  { IC_SVG,   ACT_SVG,      "insert-svg"             },
  { 0,        SEP,          NULL                     },
  { IC_DUP,   ACT_DUP,      "duplicate-object"       },
  { IC_DEL,   ACT_DEL,      "delete-object"          },
  { IC_FR,    ACT_FR,       "bring-forward"          },
  { IC_BK,    ACT_BK,       "send-backward"          },
  { IC_NOFILL,ACT_NOFILL,   "toggle-fill"            },
  { IC_STROKE,ACT_STROKE,   "outline-width"          },
  { 0,        SEP,          NULL                     },
  { IC_FONT,  ACT_FONT,     "font-picker"            },
  { IC_SIZE,  ACT_SIZE,     "font-picker"            },
  { IC_CLR,   ACT_CLR,      "color-picker"           },
  { IC_DIR,   ACT_DIR,      "toggle-direction"       },
  { IC_ALN_L, ACT_ALN_L,    "align-left"             },
  { IC_ALN_C, ACT_ALN_C,    "align-center"           },
  { IC_ALN_R, ACT_ALN_R,    "align-right"            },
  { IC_FIT,   ACT_FIT,      "toggle-fit"             },
};
enum { N_CELL = sizeof cell / sizeof *cell };

/* ------------------------------------------------------------------ layout */

typedef struct { double x, y, w, h; } Box;

static Box cbox[N_CELL];              /* box of every entry, window pixels */
static unsigned char crow[N_CELL];    /* grid row of an entry              */
static unsigned char ccol[N_CELL];    /* grid column, unused for SEP       */
static unsigned char cnsep[N_CELL];   /* separators above the entry        */

/*
 * Grid positions: buttons fill a row left to right, a separator closes the
 * row it follows and adds a pad-wide gap. Rows and separators give the
 * cell size, so the whole grid fits the window.
 */
static void
place(int *rows, int *seps)
{
  int r = 0, c = 0, s = 0;

  for (int i = 0; i < (int)N_CELL; i++) {
    cnsep[i] = s;
    if (cell[i].act == SEP) {
      if (c) { c = 0; r++; }               /* the row it closes */
      crow[i] = r; ccol[i] = 0;            /* gap below it      */
      s++;
      continue;
    }
    crow[i] = r; ccol[i] = c;
    if (++c == COLS) { c = 0; r++; }
  }
  if (c) r++;
  *rows = r;
  *seps = s;
}

/* boxes of all entries for the current window size; returns the cell size */
static double
layout(App *a)
{
  int rows, seps;
  double c;

  place(&rows, &seps);
  c = (a->tools_w - (COLS + 1) * pad) / COLS;
  if (rows > 0)
    c = fmin(c, (a->tools_h - 2 * pad - seps * pad) / rows);
  if (c < CELL_MIN) c = CELL_MIN;
  for (int i = 0; i < (int)N_CELL; i++)
    cbox[i] = cell[i].act == SEP
      ? (Box){ 0, pad + crow[i] * c + cnsep[i] * pad + pad / 2,
               a->tools_w, lw }                    /* a hairline */
      : (Box){ pad + ccol[i] * (c + pad),
               pad + crow[i] * c + cnsep[i] * pad, c, c };
  return c;
}

/*
 * The natural window size for buttons of `cell` pixels: COLS wide, tall
 * enough for every row and separator. main.c asks for it before the
 * window exists; a shorter window simply gets smaller buttons.
 */
void
tools_size(int cell, int *w, int *h)
{
  int rows, seps;

  place(&rows, &seps);
  *w = (int)(COLS * cell + (COLS + 1) * pad + 0.5);
  *h = (int)(rows * cell + seps * pad + 2 * pad + 0.5);
}

static int
cell_at(App *a, double x, double y)
{
  layout(a);
  for (int i = 0; i < (int)N_CELL; i++)
    if (cell[i].act != SEP && x >= cbox[i].x && x < cbox[i].x + cbox[i].w &&
        y >= cbox[i].y && y < cbox[i].y + cbox[i].h) return i;
  return -1;
}

/* ----------------------------------------------------------------- colours */

/*
 * A colour tint has to read against the black palette: keep the colour,
 * but lift a dark one to a floor of the same hue, so that black ink does
 * not vanish into the window it is drawn on.
 */
static const Color *
legible(Color *c)
{
  const double k = 0.55;
  double m = fmax(c->r, fmax(c->g, c->b));

  if (!(m > 0.0)) *c = (Color){ k, k, k, c->a };   /* pure black: gray */
  else if (m < k) {
    c->r *= k / m;
    c->g *= k / m;
    c->b *= k / m;
  }
  return c;
}

/*
 * Neon tint of an icon against black, at full strength whether the button
 * is active or not: the c_sel backing marks the active one. `buf` holds a
 * colour of the selected object: IC_CLR shows its ink, IC_NOFILL its fill,
 * each lifted until it is visible.
 */
static const Color *
cell_tint(App *a, const Cell *cl, Color *buf)
{
  Obj *o;

  switch (cl->icon) {
  case IC_TXT: case IC_IMG: case IC_SVG:                   return &c_ok;
  case IC_DEL:                                             return &c_err;
  case IC_DUP: case IC_FR: case IC_BK:                     return &c_warn;
  case IC_FONT: case IC_SIZE: case IC_DIR:                 return &c_master;
  case IC_ALN_L: case IC_ALN_C: case IC_ALN_R:             return &c_master;
  case IC_STROKE:                                          return &c_master;
  case IC_CLR:
    o = editor_sel(a);
    if (!o) return &c_master;
    *buf = (Color){ o->r, o->g, o->b, o->a };
    return legible(buf);
  case IC_NOFILL:            /* the fill cell: dim while the shape has none */
    o = editor_sel(a);
    if (!o || o->type != OBJ_SHAPE || !(o->fa > 0)) return &c_dim;
    *buf = (Color){ o->fr, o->fg, o->fb, 1 };
    return legible(buf);
  case IC_FIT:                                   /* toggle: on = accent */
    return a->view_fit ? &c_accent : &c_dim;
  default:                              /* the tools themselves, cyan */
    return &c_accent;
  }
}

/* ------------------------------------------------------------------- input */

void
tools_button(App *a, XButtonEvent *e, int press)
{
  const Cell *cl;
  int i;

  if (!press || e->button != Button1) return;
  i = cell_at(a, e->x, e->y);
  if (i < 0) return;
  cl = &cell[i];
  keys_run(a, cl->tip);                      /* the command of the button */
}

void
tools_motion(App *a, XMotionEvent *e)
{
  int i = cell_at(a, e->x, e->y);            /* -1 outside every cell     */

  if (i == a->tools_hover) return;
  a->tools_hover = i;
  if (i >= 0) {
    char k[96];
    keys_for(cell[i].tip, 0, k, sizeof k);
    msg(a, &c_dim, "%s%s%s%s", cell[i].tip, *k ? " (" : "", k, *k ? ")" : "");
  }
  redraw(W_EDIT);
  redraw(W_TOOLS);
}

/* ------------------------------------------------------------------- drawing */

static int
icon_px(double c)
{
  double px = c - bar_h * 0.38;          /* the cell with a rim around it  */

  if(px < ICON_MIN) px = ICON_MIN;
  if(px > ICON_MAX) px = ICON_MAX;
  return (int)(px + 0.5);
}

void
tools_draw(App *a)
{
  cairo_surface_t *ic;
  cairo_t *cr;
  double c;
  int px;

  if (!a->dpy || !a->win_tools) return;
  c = layout(a);
  px = icon_px(c);

  cr = buf_begin(a, a->win_tools, WB_TOOLS, a->tools_w, a->tools_h);
  if (!cr) return;
  fill_rect(cr, 0, 0, a->tools_w, a->tools_h, &c_bg);

  for (int i = 0; i < (int)N_CELL; i++) {
    const Cell *cl = &cell[i];
    Box b = cbox[i];
    Color buf;
    const Color *tint;

    if (cl->act == SEP) {
      fill_rect(cr, b.x, b.y, b.w, b.h, &c_grid);
      continue;
    }
    /* the tool in use as a current row: c_hdr_sel and an accent line;
       the one under the pointer only gets a dim line */
    if ((cl->act < 100 && a->tool == (Tool)cl->act) ||
        (cl->act == ACT_FIT && a->view_fit)) {
      fill_rect(cr, b.x, b.y, b.w, b.h, &c_hdr_sel);
      outline(cr, b.x, b.y, b.w, b.h, lw, &c_accent, 0);
    } else if (a->tools_hover == i)
      outline(cr, b.x, b.y, b.w, b.h, lw, &c_dim, 0);

    tint = cell_tint(a, cl, &buf);
    ic = icon_surface(cl->icon, px, tint);   /* owned by the icon cache */
    if (!ic) continue;
    /* the offset belongs to set_source_surface: a move_to is not it */
    cairo_set_source_surface(cr, ic, floor(b.x + (b.w - px) / 2),
                             floor(b.y + (b.h - px) / 2));
    cairo_paint(cr);
  }
  cairo_destroy(cr);
  buf_end(a, WB_TOOLS);
}
