/*
 * main.c - entry point of Veda: the X11 setup, the editor and the slide
 * panel, the event loop, the document commands and the headless
 * --render / --selftest modes.
 *
 * Drawing: nothing paints onto a window. Every painter - editor_draw(),
 * panel_draw(), tools_draw(), present_draw() - draws into the window's
 * back buffer (buf_begin/buf_end in util.c) and only the finished picture
 * is put on the screen, in one blit. main.c keeps the window sizes current
 * and decides *when* a window is repainted: a dirty mask flushed once per
 * round of the loop, with one XFlush, so the windows that belong together
 * change together.
 *
 * MIT License.
 */

#include "veda.h"

#include <cairo/cairo-pdf.h>
#include <errno.h>
#include <locale.h>
#include <poll.h>
#include <stdint.h>
#include <sys/stat.h>
#include <unistd.h>

App app;

/* keyboard still wanted for this window, and since when (app_focus) */
static Window focus_want;
static double focus_t0;
static void focus_retry(void);
static void set_title(Window win, const char *title);

/*
 * Starting geometry, like nebu's: the three windows together fill 90% of
 * one monitor and sit centered in it. Every size is a multiple of bar_h -
 * one line of UI text at the screen resolution - or a fraction of the
 * monitor, so the layout keeps its physical proportions on a laptop and on
 * a 4K panel alike. Pure function of the monitor size, so --selftest can
 * try every resolution; the window manager has the last word and its answer
 * arrives with the first ConfigureNotify.
 */
typedef struct { int x, y, w, h; } WinBox;

static void
initial_layout(int mon_x, int mon_y, int scr_w, int scr_h, int tool_w,
               WinBox *tools, WinBox *edit, WinBox *panel)
{
  double ui = bar_h;              /* the ruler: one line of interface text */
  int gap = scr_w / 50, w, h, x, total, room, used;

  if(gap < ui * 0.4)  gap = (int)(ui * 0.4);
  if(gap > ui * 1.5)  gap = (int)(ui * 1.5);
  w = scr_w * 9 / 10;
  h = scr_h * 9 / 10;
  if(h < ui * 11) h = scr_h;                 /* no room for the bars: all  */

  /* tools strip, canvas, thumb strip: plus the gaps they fill w exactly */
  total = w - 2 * gap;
  if(tool_w > total / 3) tool_w = total / 3;
  room = total - tool_w;

  /* A quarter of the room for the thumb strip: never narrower than a
     thumbnail with a readable label, never wider than a hand's breadth,
     and both bounds follow the font, so a 4K panel gets a strip that is
     as big an image as a laptop's - not the same pixel count. */
  panel->w = room / 4;
  if(panel->w > ui * 19) panel->w = (int)(ui * 19);
  if(panel->w < ui * 10.5) panel->w = (int)(ui * 10.5);
  edit->w = room - panel->w;
  if(edit->w < ui * 15 && room >= (int)(ui * 26)) {
    edit->w = (int)(ui * 15);             /* the canvas comes first ...     */
    panel->w = room - edit->w;            /* ... the strip takes what is left */
  }
  if(edit->w < ui * 5) edit->w = (int)(ui * 5);        /* degenerate screens */

  tools->w = tool_w;
  tools->h = edit->h = panel->h = h;
  used = tool_w + edit->w + panel->w + 2 * gap;       /* what we really use */
  if(w < used) w = used;
  x = mon_x + (scr_w - w) / 2;
  tools->x = x;
  edit->x = x + tools->w + gap;
  panel->x = edit->x + edit->w + gap;
  tools->y = edit->y = panel->y = mon_y + (scr_h - h) * 2 / 5;
  if(tools->y < mon_y) tools->y = edit->y = panel->y = mon_y;
}

/* the smallest canvas still worth drawing on, in lines of interface text */
#define MIN_W     (bar_h * 28)
#define MIN_H     (bar_h * 19)

/* the scratch files --selftest writes */
#define ST_DOC    "/tmp/veda_selftest.veda"
#define ST_IMG    "/tmp/veda_st.png"
#define ST_S1     "/tmp/veda_st_s1.png"
#define ST_MORPH  "/tmp/veda_st_morph.png"

/*
 * Prompts main.c answers itself. The modules open theirs through
 * prompt_begin() with an ACT_* recipient and get the value back in
 * editor_prompt_accept() / panel_prompt_accept(); ours run with
 * ACT_NONE and are tracked here.
 */
static int main_prompt;       /* MP_* of veda.h: which prompt is ours */

/* ----------------------------------------------------------------- redraw */

/*
 * Mark windows for redraw; the loop flushes them once per round.
 *
 * The window ids of veda.h double as mask bits and W_EDIT is 0, so
 * redraw(W_EDIT | W_PANEL) arrives here as 1 and
 * redraw(W_PRES | W_PRESENTER) as 3. An odd value therefore always came
 * from a pair, and marking both of its members is the only reading that
 * can be right: one window too many costs a repaint, one too few leaves
 * a stale image on the screen.
 *
 * The argument is therefore ONE window id or ONE adjacent pair - never a
 * third window or-ed in, which would arrive as a value beyond the table.
 * Callers that touch three windows call redraw() twice; the loop still
 * flushes everything once per round.
 */
void
redraw(int win)
{
  if (win == W_TOOLS) {          /* a repaint of the strip always pairs
                                    with the canvas it acts on */
    app.dirty |= (1 << W_TOOLS) | (1 << W_EDIT);
    return;
  }
  if (win < 0 || win > W_PRESENTER) return;
  app.dirty |= 1 << (win & ~1);
  app.dirty |= 1 << win;
}

/*
 * Exactly one window, no pairing: for work that is scheduled again by
 * itself a moment later - the presenter clock ticks twice a second - the
 * pair heuristic above would put a full screen on the projector once a
 * second for a clock that is not on it.
 */
void
redraw_one(int win)
{
  if (win >= 0 && win <= W_PRESENTER) app.dirty |= 1 << win;
}

/* ------------------------------------------------------------- doc, undo */

/* the snapshots describe a document we no longer show */
static void
undo_clear(App *a)
{
  for (int i = 0; i < a->undos_n; i++) free(a->undos[i]);
  for (int i = 0; i < UNDO_MAX; i++) a->undos[i] = NULL;
  a->undos_n = 0;
}

/* what a new document implies; a new file name is the caller's business */
static void
reset_ui(App *a)
{
  a->cur = 0;
  a->sel = -1;
  a->editing = 0;
  a->edit_master = 0;
  a->drag = DRAG_NONE;
  a->thumb_drag = 0;
  a->quit_armed = 0;
  a->prompt_on = 0;
  a->prompt_actor = ACT_NONE;
  main_prompt = MP_NONE;
  a->new_armed = 0;
}

void
app_new_doc(App *a)
{
  doc_reset(&a->doc);
  reset_ui(a);
  undo_clear(a);
  render_flush_images();
  redraw(W_EDIT | W_PANEL);
}

/* 1 = the file is now the document, 0 = failed, see the message bar */
int
app_open_path(App *a, const char *path)
{
  char *p;
  int ok;

  if (!path || !*path) { msg(a, &c_err, "no file name"); return 0; }
  p = expand_home(path);
  ok = doc_open(&a->doc, p) == 0;
  free(p);
  if (!ok) { msg(a, &c_err, "%s", model_err()); return 0; }
  reset_ui(a);
  undo_clear(a);
  render_flush_images();
  msg(a, &c_ok, "opened %s", a->doc.path);
  redraw(W_EDIT | W_PANEL);
  return 1;
}

/* the bar has to show what we ask for: repaint both windows */
void
app_ask(App *a, int which, const char *label, const char *init, int complete)
{
  main_prompt = which;
  prompt_begin(a, ACT_NONE, label, init);
  a->prompt_complete = complete;
  prompt_refresh(a);
  redraw(W_EDIT | W_PANEL);
}

/* 1 = the file is written, 0 = failed, and 0 with a prompt = not yet */
int
app_save(App *a, const char *path)
{
  char *p = NULL;
  const char *use;
  int r;

  if (path && *path) {
    use = p = expand_home(path);
  } else if (a->doc.path[0]) {
    use = a->doc.path;
  } else {                            /* nowhere to save to: ask for one */
    app_ask(a, MP_SAVEAS, "write file", "untitled" DOC_EXT, CMP_FILES);
    return 0;
  }
  r = doc_save(&a->doc, use);
  free(p);
  if (r != 0) { msg(a, &c_err, "%s", model_err()); return 0; }
  msg(a, &c_ok, "saved %s", a->doc.path);
  redraw(W_EDIT | W_PANEL);           /* both bars show the new name */
  return 1;
}

void
app_quit(App *a)
{
  if (a->doc.dirty && !a->quit_armed) {
    a->quit_armed = 1;
    msg(a, &c_warn, "modified - C-x C-c again quits");
    redraw(W_EDIT | W_PANEL);
    return;
  }
  if (a->dpy) {
    if (a->win_pres) XDestroyWindow(a->dpy, a->win_pres);
    if (a->win_presenter) XDestroyWindow(a->dpy, a->win_presenter);
    if (a->win_tools) XDestroyWindow(a->dpy, a->win_tools);
    if (a->win_edit) XDestroyWindow(a->dpy, a->win_edit);
    if (a->win_panel) XDestroyWindow(a->dpy, a->win_panel);
    a->win_edit = a->win_panel = a->win_pres = a->win_presenter = None;
    XFlush(a->dpy);
    if (a->xic) XDestroyIC(a->xic);
    if (a->xim) XCloseIM(a->xim);
    XCloseDisplay(a->dpy);
    a->dpy = NULL;
  }
  exit(0);
}

/* ---------------------------------------------------------------- events */

/* a bare modifier press is no command */
static int
modifier_only(KeySym ks)
{
  switch (ks) {
  case XK_Shift_L: case XK_Shift_R: case XK_Control_L: case XK_Control_R:
  case XK_Alt_L: case XK_Alt_R: case XK_Super_L: case XK_Super_R:
  case XK_Hyper_L: case XK_Hyper_R: case XK_ISO_Level3_Shift:
  case XK_Caps_Lock:
    return 1;
  default:
    return 0;
  }
}

void
app_undo(App *a)
{
  if (undo_undo(a)) {
    a->sel = -1;
    a->editing = 0;
    a->drag = DRAG_NONE;
    msg(a, &c_dim, "undo");
  } else
    msg(a, &c_dim, "nothing to undo");
  redraw(W_EDIT | W_PANEL);
}

/* C-c C-n: unsaved work has to be thrown away on purpose */
void
app_new_cmd(App *a)
{
  if (a->doc.dirty && !a->new_armed) {
    a->new_armed = 1;
    msg(a, &c_warn, "modified - C-c C-n again starts an empty presentation");
    redraw(W_EDIT | W_PANEL);
    return;
  }
  app_new_doc(a);
  msg(a, &c_ok, "new presentation");
  redraw(W_EDIT | W_PANEL);
}

/*
 * A prompt was accepted: hand the value to whoever opened it. main's own
 * prompts (save as, open) are file names, the modules get the raw text.
 */
static void
accept_prompt(App *a)
{
  char val[sizeof a->prompt_buf];
  int which;

  snprintf(val, sizeof val, "%s", a->prompt_buf);
  a->prompt_on = 0;
  which = main_prompt;
  main_prompt = MP_NONE;
  if (which == MP_COMMAND) {
    a->prompt_actor = ACT_NONE;
    if (*val) keys_run(a, val);
  } else if (which == MP_ISEARCH) {
    a->prompt_actor = ACT_NONE;
    snprintf(a->prompt_buf, sizeof a->prompt_buf, "%s", val);
    editor_isearch_done(a, 1);
  } else if (which == MP_DESCRIBE) {
    a->prompt_actor = ACT_NONE;
    if (*val) keys_describe_fn(a, val);
  } else if (which) {
    char *p = expand_home(val);
    a->prompt_actor = ACT_NONE;
    if (!*val) msg(a, &c_err, "no file name");
    else if (which == MP_SAVEAS) app_save(a, p);
    else app_open_path(a, p);
    free(p);
  } else switch (a->prompt_actor) {
  case ACT_EDITOR: editor_prompt_accept(a, val); break;
  case ACT_PANEL:  panel_prompt_accept(a, val); break;
  default: break;                 /* ACT_NONE, ACT_PRESENT: nothing to do */
  }
  a->prompt_actor = ACT_NONE;
  redraw(W_EDIT | W_PANEL);       /* the bar is drawn in both windows */
}

/* the text scale: the interface font, and everything derived from it */
void
app_text_scale(App *a, double f)
{
  ui_scale = f > 0 ? ui_scale * f : 1;
  if (ui_scale < 0.5) ui_scale = 0.5;
  if (ui_scale > 4) ui_scale = 4;
  setup_fonts(a);
  msg(a, &c_dim, "interface at %.0f%%", ui_scale * 100);
  redraw(W_EDIT | W_PANEL);
  redraw(W_TOOLS);
}

static void
on_key(XKeyEvent *e, Window win)
{
  App *a = &app;
  int ours = win == a->win_edit || win == a->win_panel;

  if (modifier_only(XLookupKeysym(e, 0))) return;

  /* 1: an open prompt owns the keyboard until it is accepted or canceled */
  if (a->prompt_on && ours) {
    int r = prompt_key(a, e);
    if (r == 4) {                    /* isearch ends, the key runs after */
      accept_prompt(a);
      r = 0;
    }
    if (r == 2) accept_prompt(a);
    else if (r == 3) {                      /* C-g: throw it away */
      if (main_prompt == MP_ISEARCH) editor_isearch_done(a, 0);
      a->prompt_on = 0;
      a->prompt_actor = ACT_NONE;
      main_prompt = MP_NONE;
      prompt_refresh(a);
      msg(a, &c_dim, "quit");
      redraw(W_EDIT | W_PANEL);
    } else if (r == 1)
      redraw(W_EDIT | W_PANEL);             /* the text or caret moved */
    if (r >= 1) return;
  }

  /* 1b: a picker that is up takes the keyboard and the mouse */
  if (win == a->win_edit && picker_shown() && picker_key(a, e)) return;

  /* 2: the keymap of the editor and the slides window (keys.c) */
  if (ours) { keys_press(a, e, win); return; }

  /* 3: the presentation windows keep their own simple keys */
  if (win == a->win_pres) present_key(a, e, W_PRES);
  else if (win == a->win_presenter) present_key(a, e, W_PRESENTER);
}

static void
on_button(XButtonEvent *e, int press, Window win)
{
  if (win == app.win_edit) editor_button(&app, e, press);
  else if (win == app.win_panel) panel_button(&app, e, press);
  else if (win == app.win_tools) {
    tools_button(&app, e, press);
    /* the palette is a pointer-only window: the editor has to keep the
       keyboard, whatever the window manager made of the click on it */
    if (press && e->button <= 3) app_focus(app.win_edit);
  }
  else if (!press) ;                       /* the projection acts on press */
  else if (win == app.win_pres) present_button(&app, e, W_PRES);
  else if (win == app.win_presenter) present_button(&app, e, W_PRESENTER);
}

static void
on_motion(XMotionEvent *e, Window win)
{
  if (win == app.win_edit) editor_motion(&app, e);
  else if (win == app.win_panel) panel_motion(&app, e);
  else if (win == app.win_tools) tools_motion(&app, e);
}

/*
 * Sizes: the modules lay out with app.screen_w/h and app.panel_w/h, so
 * these are updated here before the window is repainted.
 */
static void
on_configure(XConfigureEvent *e)
{
  if (e->window == app.win_edit) {
    if (e->width == app.screen_w && e->height == app.screen_h) return;
    app.screen_w = e->width;
    app.screen_h = e->height;
    redraw(W_EDIT);
  } else if (e->window == app.win_panel) {
    if (e->width == app.panel_w && e->height == app.panel_h) return;
    app.panel_w = e->width;
    app.panel_h = e->height;
    redraw(W_PANEL);
  } else if (e->window == app.win_tools) {
    if (e->width == app.tools_w && e->height == app.tools_h) return;
    app.tools_w = e->width;
    app.tools_h = e->height;
    redraw(W_TOOLS);
  }
}

/* -------------------------------------------------- PRIMARY selection
 *
 * "Select with the mouse, paste with the middle button": the selection
 * lives in the X server, in the window that made it. A middle click in
 * edited text asks that window for its text (primary_request, from the
 * editor), the answer arrives as a SelectionNotify and is pasted at the
 * caret. No timeouts of our own: a request that goes nowhere simply
 * never answers, and the next middle click asks again.
 */
void
primary_request(App *a)
{
  a->sel_owner = XGetSelectionOwner(a->dpy, XA_PRIMARY);
  a->sel_len = -1;
  if (a->sel_owner == None) {               /* nobody selected anywhere */
    editor_paste_primary(a);                /* says so and gives up */
    return;
  }
  if (a->sel_owner == a->win_edit) {              /* ours: local copy */
    a->sel_len = a->sel_text ? (int)strlen(a->sel_text) : 0;
    if (a->sel_text && a->sel_len + 1 <= (int)sizeof a->sel_buf) {
      memcpy(a->sel_buf, a->sel_text, (size_t)a->sel_len + 1);
      editor_paste_primary(a);
    } else
      a->sel_len = -1;
    return;
  }
  a->sel_xfer = 1;
  XConvertSelection(a->dpy, XA_PRIMARY, XA_STRING, XA_STRING,
                    a->win_edit, CurrentTime);
  XFlush(a->dpy);
}

/* someone wants our selection; we serve it the simple way, in one go */
static void
handle_sel_request(App *a, XSelectionRequestEvent *e)
{
  XEvent rep;
  size_t len;

  memset(&rep, 0, sizeof rep);
  rep.xselection.type = SelectionNotify;
  rep.xselection.display = a->dpy;
  rep.xselection.requestor = e->requestor;
  rep.xselection.selection = e->selection;
  rep.xselection.target = e->target;
  rep.xselection.time = e->time;

  if (e->selection != XA_PRIMARY ||
      e->owner != a->win_edit || a->sel_owner != a->win_edit ||
      !a->sel_text) {
    rep.xselection.property = None;               /* refuse */
  } else if (e->target != XA_STRING) {
    rep.xselection.property = None;
  } else {
    len = strlen(a->sel_text);
    rep.xselection.property = e->property;
    XChangeProperty(a->dpy, e->requestor, e->property, XA_STRING, 8,
                    PropModeReplace, (unsigned char *)a->sel_text,
                    (int)len);
  }
  XSendEvent(a->dpy, e->requestor, False, 0, &rep);
  XFlush(a->dpy);
}

static void
handle_sel_notify(App *a, XSelectionEvent *e)
{
  static Atom utf8 = None;
  Atom ty = None;
  int fm = 0;
  unsigned long nitems = 0, sz = 0;
  unsigned char *dat = NULL;

  if (e->selection != XA_PRIMARY || !a->sel_xfer) return;
  if (utf8 == None)
    utf8 = XInternAtom(a->dpy, "UTF8_STRING", False);
  a->sel_xfer = 0;
  a->sel_len = -1;
  if (e->property == None) {                      /* refused us */
    editor_paste_primary(a);                      /* says "nothing" */
    return;
  }
  XGetWindowProperty(a->dpy, a->win_edit, e->property, 0, 65536, True,
                     AnyPropertyType, &ty, &fm, &nitems, &sz, &dat);
  /* GTK-ish owners answer UTF8_STRING even to a STRING request; the
     bytes are UTF-8 either way, which is what every text box holds */
  if ((ty == XA_STRING || ty == utf8) && nitems > 0 &&
      nitems < sizeof a->sel_buf && dat) {
    memcpy(a->sel_buf, dat, nitems);
    a->sel_buf[nitems] = 0;
    a->sel_len = (int)nitems;
  }
  if (dat) XFree(dat);
  XDeleteProperty(a->dpy, a->win_edit, e->property);
  editor_paste_primary(a);
}

static void
handle_sel_clear(App *a, XSelectionClearEvent *e)
{
  if (e->selection == XA_PRIMARY && a->sel_owner == a->win_edit) {
    a->sel_owner = None;
    free(a->sel_text);
    a->sel_text = NULL;
    a->sel_len = -1;
  }
}

static void
handle(XEvent *e)
{
  if (XFilterEvent(e, None)) return;
  switch (e->type) {
  case Expose:
    if (e->xexpose.count > 0) break;         /* wait for the last one */
    if (e->xexpose.window == app.win_edit) redraw(W_EDIT);
    else if (e->xexpose.window == app.win_panel) redraw(W_PANEL);
    else if (e->xexpose.window == app.win_tools) redraw(W_TOOLS);
    else if (e->xexpose.window == app.win_pres) redraw(W_PRES);
    else if (e->xexpose.window == app.win_presenter) redraw(W_PRESENTER);
    break;
  case SelectionNotify: handle_sel_notify(&app, &e->xselection); break;
  case SelectionRequest: handle_sel_request(&app, &e->xselectionrequest); break;
  case SelectionClear: handle_sel_clear(&app, &e->xselectionclear); break;
  case ConfigureNotify: on_configure(&e->xconfigure); break;
  case KeyPress: on_key(&e->xkey, e->xkey.window); break;
  case ButtonPress: on_button(&e->xbutton, 1, e->xbutton.window); break;
  case ButtonRelease:
    /* a wheel click carries no release semantics of its own */
    if (e->xbutton.button <= 3)
      on_button(&e->xbutton, 0, e->xbutton.window);
    break;
  case MotionNotify: on_motion(&e->xmotion, e->xmotion.window); break;
  case FocusIn:
    /* one input context, but Arabic has to be typable in the panel too */
    if (app.xic) XSetICFocus(app.xic);
    if (e->xfocus.detail != NotifyPointer &&
        (e->xfocus.window == app.win_edit || e->xfocus.window == app.win_panel)) {
      app.focus = e->xfocus.window;          /* its top bar turns blue */
      redraw(W_EDIT | W_PANEL);
    }
    break;
  case FocusOut:
    if (e->xfocus.detail != NotifyPointer && e->xfocus.detail != NotifyInferior &&
        e->xfocus.window == app.focus) {
      app.focus = None;                      /* white, as fvwm draws it */
      redraw(W_EDIT | W_PANEL);
    }
    break;
  case ClientMessage:
    /* closing the palette would mean losing the tools: ignore it */
    if (e->xclient.window == app.win_tools) break;
    if (e->xclient.message_type == XInternAtom(app.dpy, "WM_PROTOCOLS", False)
        && (Atom)e->xclient.data.l[0] == app.wm_delete) app_quit(&app);
    break;
  default:
    break;
  }
}

/* ------------------------------------------------------------------ loop */

/* the editor's title follows the document: "veda - talk.veda" */
static void
update_title(void)
{
  static char last[PATH_MAX + 16];
  char t[PATH_MAX + 16];
  const char *p = app.doc.path, *base = strrchr(p, '/');

  base = base ? base + 1 : (*p ? p : "untitled");
  snprintf(t, sizeof t, APP_NAME " - %s", base);
  if (!strcmp(t, last) || !app.win_edit) return;
  snprintf(last, sizeof last, "%s", t);
  set_title(app.win_edit, t);
}

static void
flush(void)
{
  int d = app.dirty;

  if (!d) return;
  update_title();
  app.dirty = 0;
  if (d & (1 << W_EDIT)) editor_draw(&app);
  if (d & (1 << W_PANEL)) panel_draw(&app);
  if (d & (1 << W_TOOLS)) tools_draw(&app);
  if (d & (1 << W_PRES)) present_draw(&app, W_PRES);
  if (d & (1 << W_PRESENTER)) present_draw(&app, W_PRESENTER);
  XFlush(app.dpy);                    /* we poll the fd, so flush it */
}

/* how long a round may wait for input: the morph wants 80 fps, the caret
   of a text box blinks, and nothing at all wants the CPU when the user is
   looking at a slide - poll() then simply sleeps until something happens */
static int
idle_ms(void)
{
  if (app.mode == MODE_PRESENT) return 12;
  if (focus_want) return 50;          /* a focus that is still on its way */
  if (app.editing) return 200;        /* the text caret blinks */
  return -1;                          /* the minibuffer caret is steady,
                                         as in the other programs      */
}

static void
run(void)
{
  struct pollfd pfd;
  XEvent ev;

  pfd.fd = ConnectionNumber(app.dpy);
  pfd.events = POLLIN;
  while (1) {
    while (XPending(app.dpy)) {
      XNextEvent(app.dpy, &ev);
      handle(&ev);
    }
    if (app.mode == MODE_PRESENT) present_tick(&app, now_s());
    focus_retry();
    /* the caret of a text box blinks: the box being typed into is asked
       for a repaint on the blink, and nothing else is (the minibuffer's
       caret is steady and needs no round of its own) */
    if (app.editing) redraw(W_EDIT);
    flush();
    if (XPending(app.dpy)) continue;  /* do not wait for what is coming */
    pfd.revents = 0;
    poll(&pfd, 1, idle_ms());         /* -1/EINTR: the loop just retries */
  }
}

/* -------------------------------------------------------------------- X */

/*
 * Xlib answers a protocol error with exit(1) unless the client says
 * otherwise - and a long running editor must not die because one request
 * was refused: the error is reported when VEDA_DEBUG asks for it and then
 * dropped. The request that failed is all the caller gets back, so a
 * request that can legitimately fail (focus, see app_focus) is still
 * checked before it is sent.
 */
static int
x_err(Display *dpy, XErrorEvent *e)
{
  (void)dpy;
  if (getenv("VEDA_DEBUG"))
    fprintf(stderr, "veda: ignored X error %d on request %d.%d (id %lu)\n",
            e->error_code, e->request_code, e->minor_code,
            (unsigned long)e->resourceid);
  return 0;
}

/*
 * Take the keyboard for a window. Two things stand in the way: a window
 * the WM has just re-mapped is not viewable yet, and XSetInputFocus
 * answers that with BadMatch; and the WM may have its own plans, which it
 * enforces after our request. So the window is also activated the EWMH
 * way (a message to the root window that every modern WM honours), and a
 * window that could not be focused is asked for again from the main loop
 * until it works or patience runs out.
 */
static int
focus_once(Window win, int activate)
{
  XWindowAttributes wa;
  XEvent ev;

  XSync(app.dpy, False);                  /* the map has to have landed */
  if (activate) {
    memset(&ev, 0, sizeof ev);
    ev.xclient.type = ClientMessage;
    ev.xclient.window = RootWindow(app.dpy, app.scr);
    ev.xclient.message_type =
        XInternAtom(app.dpy, "_NET_ACTIVE_WINDOW", False);
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = 1;             /* source: an application taskbar */
    ev.xclient.data.l[2] = 0;             /* the WM picks the place     */
    XSendEvent(app.dpy, RootWindow(app.dpy, app.scr), False,
               SubstructureNotifyMask | SubstructureRedirectMask, &ev);
  }
  if (!XGetWindowAttributes(app.dpy, win, &wa) ||
      wa.map_state != IsViewable)
    return 0;
  XSetInputFocus(app.dpy, win, RevertToParent, CurrentTime);
  XFlush(app.dpy);
  return 1;
}

int
app_focus(Window win)
{
  if (!app.dpy || !win) return 0;
  if (focus_once(win, 1)) {
    focus_want = None;
    focus_t0 = 0;
    return 1;
  }
  focus_want = win;
  focus_t0 = now_s();
  return 0;
}

/* the retry of app_focus(), once per round of the main loop */
static void
focus_retry(void)
{
  if (focus_want == None) return;
  if (now_s() - focus_t0 > 3.0) { focus_want = None; return; }
  if (focus_once(focus_want, 0)) { focus_want = None; focus_t0 = 0; }
}

/*
 * WM_NAME plus _NET_WM_NAME: only the EWMH property is defined to be
 * UTF-8, and a file name may be anything.
 */
static void
set_title(Window win, const char *title)
{
  Atom net = XInternAtom(app.dpy, "_NET_WM_NAME", False);
  Atom utf8 = XInternAtom(app.dpy, "UTF8_STRING", False);

  XStoreName(app.dpy, win, title);
  XChangeProperty(app.dpy, win, net, utf8, 8, PropModeReplace,
                  (const unsigned char *)title, (int)strlen(title));
}

static Window
mk_win(int x, int y, int w, int h, int min_w, int min_h, const char *title)
{
  static char res_name[] = APP_NAME;
  static char res_class[] = "Veda";
  XClassHint ch = { res_name, res_class };
  XSetWindowAttributes wa;
  XSizeHints *hints;
  Window win;

  memset(&wa, 0, sizeof wa);
  wa.background_pixel = BlackPixel(app.dpy, app.scr);
  wa.bit_gravity = NorthWestGravity;
  wa.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask |
    PointerMotionMask | KeyPressMask | StructureNotifyMask | FocusChangeMask;
  win = XCreateWindow(app.dpy, RootWindow(app.dpy, app.scr), x, y, w, h, 0,
                      DefaultDepth(app.dpy, app.scr), InputOutput,
                      DefaultVisual(app.dpy, app.scr),
                      CWBackPixel | CWBitGravity | CWEventMask, &wa);
  XSetClassHint(app.dpy, win, &ch);
  set_title(win, title);
  XSetWMProtocols(app.dpy, win, &app.wm_delete, 1);
  hints = XAllocSizeHints();
  if (hints) {
    /* the three windows are laid out side by side by initial_layout(), so
       the WM is asked to keep that place: without PPosition/USPosition it
       cascades them and they land on top of each other */
    hints->flags = PMinSize | PPosition | USPosition;
    hints->x = x;
    hints->y = y;
    hints->min_width = min_w;
    hints->min_height = min_h;
    XSetWMNormalHints(app.dpy, win, hints);
    XFree(hints);
  }
  return win;
}

/*
 * The window icon (_NET_WM_ICON): a slide on a stand, drawn the neon way
 * of the tools window in c_accent, at the sizes window managers ask for.
 * The property is ARGB, not premultiplied, one CARDINAL (a long) a pixel.
 */
static void
set_icon(Window win)
{
  static const int px[] = { 16, 32, 48, 64, 128 };
  unsigned long *data;
  size_t n = 0, at = 0;

  for (size_t i = 0; i < sizeof px / sizeof *px; i++)
    n += 2 + (size_t)px[i] * (size_t)px[i];
  data = xmalloc(n * sizeof *data);
  for (size_t i = 0; i < sizeof px / sizeof *px; i++) {
    cairo_surface_t *sf = icon_surface(IC_VEDA, px[i], &c_accent);
    int stride;
    unsigned char *p;
    if (!sf) { free(data); return; }
    cairo_surface_flush(sf);
    stride = cairo_image_surface_get_stride(sf);
    p = cairo_image_surface_get_data(sf);
    data[at++] = (unsigned long)px[i];
    data[at++] = (unsigned long)px[i];
    for (int y = 0; y < px[i]; y++)
      for (int x = 0; x < px[i]; x++) {
        uint32_t v = *(uint32_t *)(p + y * stride + x * 4);
        unsigned al = v >> 24, r = v >> 16 & 0xff, g = v >> 8 & 0xff, b = v & 0xff;
        if (al) { r = r * 255 / al; g = g * 255 / al; b = b * 255 / al; }
        data[at++] = (unsigned long)al << 24 | r << 16 | g << 8 | b;
      }
  }
  XChangeProperty(app.dpy, win, XInternAtom(app.dpy, "_NET_WM_ICON", False),
                  XA_CARDINAL, 32, PropModeReplace, (unsigned char *)data,
                  (int)n);
  free(data);
}

/*
 * A palette must not steal the keyboard: the WM is asked to give this
 * window no input focus, so Arabic keeps flowing to the editor while the
 * pointer works on the buttons.
 */
static void
set_no_focus(Window win)
{
  XWMHints hints;

  memset(&hints, 0, sizeof hints);
  hints.flags = InputHint;
  hints.input = False;
  XSetWMHints(app.dpy, win, &hints);
}

/*
 * The monitor the windows are placed on: the one the pointer sits on,
 * because that is where the user works; without RandR, or with a pointer
 * outside every monitor, the largest one. A single X screen can span
 * several monitors, so the whole screen is the last resort only.
 */
static Monitor
home_monitor(App *a)
{
  Window rd, child;
  int i, best = 0, rx, ry, px, py;
  unsigned int mask;

  if (a->n_mons < 1)
    return (Monitor){ 0, 0, DisplayWidth(a->dpy, a->scr),
                      DisplayHeight(a->dpy, a->scr) };
  if (a->n_mons > 1 &&
      XQueryPointer(a->dpy, RootWindow(a->dpy, a->scr), &rd, &child,
                    &rx, &ry, &px, &py, &mask))
    for (i = 0; i < a->n_mons; i++)
      if (px >= a->mons[i].x && px < a->mons[i].x + a->mons[i].w &&
          py >= a->mons[i].y && py < a->mons[i].y + a->mons[i].h)
        return a->mons[i];
  for (i = 1; i < a->n_mons; i++)
    if (a->mons[i].w * a->mons[i].h >
        a->mons[best].w * a->mons[best].h) best = i;
  return a->mons[best];
}

/*
 * The display, the three windows and the input method. Without an input
 * method we go on with a NULL xic: im_lookup() then reads keys with
 * XLookupString, which is enough for a latin keyboard.
 */
static void
setup_x(void)
{
  WinBox edit, panel, tools;
  Monitor home;
  double ui;                    /* the interface ruler, in px; see below   */
  int cell, tool_h;

  app.scr = DefaultScreen(app.dpy);
  app.dpi = dpi_from_xrm(app.dpy);
  setup_fonts(&app);                       /* the UI font at the real dpi */
  ui = bar_h;                        /* only now does the ruler know itself */
  app.wm_delete = XInternAtom(app.dpy, "WM_DELETE_WINDOW", False);
  present_monitors(&app);             /* the windows go on one monitor */
  home = home_monitor(&app);

  /* all three windows sized from that monitor, 90% of it in total */
  cell = (int)(bar_h * 1.35 + 0.5);              /* a square tool button   */
  if (cell < bar_h * 1.4) cell = (int)(bar_h * 1.4);
  if (cell > home.w / 25) cell = home.w / 25;   /* ... nor wider than a row */
  tools_size(cell, &tools.w, &tool_h);
  initial_layout(home.x, home.y, home.w, home.h, tools.w, &tools, &edit,
                 &panel);
  tools.h = tool_h < edit.h ? tool_h : edit.h;

  app.win_tools = mk_win(tools.x, tools.y, tools.w, tools.h,
                         tools.w, cell, APP_NAME " - tools");
  set_no_focus(app.win_tools);
  app.tools_w = tools.w;
  app.tools_h = tools.h;
  app.tools_hover = -1;
  app.win_edit = mk_win(edit.x, edit.y, edit.w, edit.h,
                        (int)(edit.w < MIN_W ? edit.w : MIN_W),
                        (int)(edit.h < MIN_H ? edit.h : MIN_H),
                        APP_NAME " - untitled");
  app.win_panel = mk_win(panel.x, panel.y, panel.w, panel.h,
                         (int)(panel.w < ui * 9.5 ? panel.w : ui * 9.5),
                         (int)(panel.h < ui * 14 ? panel.h : ui * 14),
                         APP_NAME " - slides");
  app.screen_w = edit.w;
  app.screen_h = edit.h;
  app.panel_w = panel.w;
  app.panel_h = panel.h;

  if ((XSetLocaleModifiers("") &&
       (app.xim = XOpenIM(app.dpy, NULL, NULL, NULL))) ||
      (XSetLocaleModifiers("@im=none") &&
       (app.xim = XOpenIM(app.dpy, NULL, NULL, NULL))))
    app.xic = XCreateIC(app.xim, XNInputStyle,
                        XIMPreeditNothing | XIMStatusNothing,
                        XNClientWindow, app.win_edit,
                        XNFocusWindow, app.win_edit, NULL);
  if (!app.xic) app.xic = NULL;

  set_icon(app.win_tools);
  set_icon(app.win_edit);
  set_icon(app.win_panel);
  XMapWindow(app.dpy, app.win_tools);
  XMapWindow(app.dpy, app.win_edit);
  XMapWindow(app.dpy, app.win_panel);
  if (app.xic) XSetICFocus(app.xic);
  XFlush(app.dpy);
}

/* --------------------------------------------------- headless exporting */

/*
 * A slide that lost a picture looks exactly like a slide with a dashed box
 * in it; whoever runs this from a script has to be told. Non-zero exit, so
 * `veda --render ... && deploy` does not ship a broken deck.
 *
 * render_missing() hands back and empties what render.c collected, so this
 * runs once per exported slide, with the slide number the note names.
 */
static int
report_missing(const char *file, long n)
{
  char miss[4][PATH_MAX];
  int nm = render_missing(miss, 4);

  for (int i = 0; i < 4 && miss[i][0]; i++)
    fprintf(stderr, APP_NAME ": missing file: %s\n", miss[i]);
  if (nm)
    fprintf(stderr, APP_NAME ": %d object(s) on slide %ld of %s could not "
            "read their file\n", nm, n, file);
  return nm;
}

/*
 * veda --render FILE [N] OUT.png: write slide N (1-based, clamped) of
 * FILE to a PNG at the document's own slide size. Needs no display.
 */
static int
do_render(int argc, char **argv)
{
  const char *file, *out;
  cairo_status_t st;
  cairo_surface_t *sf;
  long n = 1;
  int w, h;

  if (argc < 4 || argc > 5) {
    fprintf(stderr, "usage: veda --render FILE [N] OUT.png\n");
    return 1;
  }
  file = argv[2];
  if (argc == 5) {
    char *end;
    n = strtol(argv[3], &end, 10);
    if (!end || *end || n < 1) {
      fprintf(stderr, APP_NAME ": '%s' is not a slide number\n", argv[3]);
      return 1;
    }
    out = argv[4];
  } else
    out = argv[3];

  app.dpi = 96;
  doc_init(&app.doc);
  setup_fonts(&app);
  if (doc_open(&app.doc, file) != 0) {
    fprintf(stderr, APP_NAME ": %s\n", model_err());
    return 1;
  }
  if (n > app.doc.n) n = app.doc.n;
  if (n < 1 || app.doc.n < 1) {
    fprintf(stderr, APP_NAME ": %s has no slides\n", file);
    return 1;
  }
  w = (int)(app.doc.w > 0 ? app.doc.w : SLIDE_W);
  h = (int)(app.doc.h > 0 ? app.doc.h : SLIDE_H);
  sf = render_thumb(&app, app.doc.slides[n - 1], w, h);
  if (!sf || cairo_surface_status(sf) != CAIRO_STATUS_SUCCESS) {
    fprintf(stderr, APP_NAME ": cannot render slide %ld of %s\n", n, file);
    return 1;
  }
  st = cairo_surface_write_to_png(sf, out);
  cairo_surface_destroy(sf);
  if (st != CAIRO_STATUS_SUCCESS) {
    fprintf(stderr, APP_NAME ": cannot write %s: %s\n", out,
            cairo_status_to_string(st));
    return 1;
  }
  printf("wrote %s\n", out);

  return report_missing(file, n) ? 1 : 0;
}

/*
 * veda --pdf FILE [OUTDIR]: write every slide of FILE to its own one-page
 * PDF, slide-01.pdf, slide-02.pdf ..., into OUTDIR - the current directory
 * when that is left out, made on the way when it is not there yet. Needs no
 * display.
 *
 * The same render_slide() as --render, only against a PDF surface the size
 * of the slide: a slide unit is a pixel at 96 dpi, a PDF point one at 72,
 * so a page is doc.w x doc.h units times 3/4 points wide and tall - a
 * 1280x720 slide becomes a 960x540 pt page, 13.3 x 7.5 inch, the slide's
 * own aspect - and the picture is scaled by that same 3/4. Rasterized back
 * at 96 dpi it lands on exactly the pixels --render writes, while text and
 * SVG stay real text and real vectors in the file.
 */
static int
do_pdf(int argc, char **argv)
{
  const char *file, *outdir = ".";
  char out[PATH_MAX];
  double k = 72.0 / 96.0;                /* slide units -> PDF points   */
  long missed = 0;
  int i, w, h;

  if (argc < 3 || argc > 4) {
    fprintf(stderr, "usage: veda --pdf FILE [OUTDIR]\n");
    return 1;
  }
  file = argv[2];
  if (argc == 4) outdir = argv[3];

  app.dpi = 96;
  doc_init(&app.doc);
  setup_fonts(&app);
  if (doc_open(&app.doc, file) != 0) {
    fprintf(stderr, APP_NAME ": %s\n", model_err());
    return 1;
  }
  if (app.doc.n < 1) {
    fprintf(stderr, APP_NAME ": %s has no slides\n", file);
    return 1;
  }
  if (g_mkdir_with_parents(outdir, 0777) != 0) {
    fprintf(stderr, APP_NAME ": cannot create %s: %s\n", outdir,
            strerror(errno));
    return 1;
  }
  w = (int)(app.doc.w > 0 ? app.doc.w : SLIDE_W);
  h = (int)(app.doc.h > 0 ? app.doc.h : SLIDE_H);

  /* one file per slide, so that each page is its slide and nothing else */
  for (i = 0; i < app.doc.n; i++) {
    cairo_surface_t *sf;
    cairo_t *cr;
    cairo_status_t st;

    snprintf(out, sizeof out, "%s/slide-%02d.pdf", outdir, i + 1);
    sf = cairo_pdf_surface_create(out, w * k, h * k);
    if (cairo_surface_status(sf) != CAIRO_STATUS_SUCCESS) {
      fprintf(stderr, APP_NAME ": cannot write %s: %s\n", out,
              cairo_status_to_string(cairo_surface_status(sf)));
      cairo_surface_destroy(sf);
      return 1;
    }
    cr = cairo_create(sf);
    cairo_scale(cr, k, k);              /* the page is slide units again */
    render_slide(&app, app.doc.slides[i], cr, w, h);
    cairo_destroy(cr);
    st = cairo_surface_status(sf);      /* destroying it writes the file */
    cairo_surface_destroy(sf);
    if (st != CAIRO_STATUS_SUCCESS) {
      fprintf(stderr, APP_NAME ": cannot write %s: %s\n", out,
              cairo_status_to_string(st));
      return 1;
    }
    printf("wrote %s\n", out);

    /* a picture that cannot be read costs the exit status, not the slide */
    missed += report_missing(file, i + 1);
  }
  return missed ? 1 : 0;
}

/* --------------------------------------------------------- --selftest */

static void
note_gone(gpointer data, GObject *obj)
{
  (void)obj;
  *(int *)data = 1;
}

static int nfail;

__attribute__((format(printf, 2, 3)))
static void
check(int cond, const char *fmt, ...)
{
  va_list ap;

  fputs(cond ? "ok: " : "not ok: ", stdout);
  va_start(ap, fmt);
  vprintf(fmt, ap);
  va_end(ap);
  putchar('\n');
  if (!cond) nfail++;
}

static long
file_size(const char *path)
{
  struct stat sb;

  return stat(path, &sb) == 0 ? (long)sb.st_size : -1;
}

/* a small gradient PNG, so that the image object has something real */
static int
make_png(const char *path, int w, int h)
{
  cairo_surface_t *sf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
  cairo_pattern_t *pat;
  cairo_status_t st;
  cairo_t *cr;

  cr = cairo_create(sf);
  pat = cairo_pattern_create_linear(0, 0, w, h);
  cairo_pattern_add_color_stop_rgb(pat, 0, 0.4, 0.8, 1.0);
  cairo_pattern_add_color_stop_rgb(pat, 1, 0.85, 0.2, 0.6);
  cairo_set_source(cr, pat);
  cairo_paint(cr);
  cairo_pattern_destroy(pat);
  cairo_destroy(cr);
  st = cairo_surface_write_to_png(sf, path);
  cairo_surface_destroy(sf);
  return st == CAIRO_STATUS_SUCCESS;
}

/* tests/badge.svg when it is there, a scratch one when it is not */
static const char *
test_svg(char out[PATH_MAX])
{
  static const char mini[] =
    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"64\" height=\"64\">"
    "<circle cx=\"32\" cy=\"32\" r=\"30\" fill=\"#66ccff\"/></svg>\n";
  FILE *f;

  if (realpath("tests/badge.svg", out)) return out;
  snprintf(out, PATH_MAX, "/tmp/veda_selftest.svg");
  if (!(f = fopen(out, "wb"))) return NULL;
  fputs(mini, f);
  fclose(f);
  return out;
}

/* model.c keeps doc_slide_add() to itself; the test needs a 2nd slide */
static void
add_slide(Doc *d, Slide *s)
{
  if (d->n == d->cap) {
    d->cap = d->cap ? d->cap * 2 : 8;
    d->slides = xrealloc(d->slides, (size_t)d->cap * sizeof *d->slides);
  }
  d->slides[d->n++] = s;
}

static Obj *
add_shape(Slide *s, ShapeKind kind, double x, double y, double w, double h,
          int line_up)
{
  Obj *o = obj_new(OBJ_SHAPE);

  o->shape = kind;
  o->x = x; o->y = y; o->w = w; o->h = h;
  o->line_up = line_up;
  o->r = 0.2; o->g = 0.45; o->b = 0.7;
  o->fr = o->r; o->fg = o->g; o->fb = o->b;
  o->fa = kind == SHAPE_RECT || kind == SHAPE_ELLIPSE;
  o->stroke_w = 4;
  slide_add(s, o, -1);
  return o;
}

/* obj_new() hands out defaults; replace both strings of a text object */
static Obj *
add_text(Slide *s, const char *text, const char *font, Align align, int rtl,
         double x, double y, double w, double h)
{
  Obj *o = obj_new(OBJ_TEXT);

  free(o->text);
  o->text = xstrdup(text);
  free(o->font);
  o->font = xstrdup(font);
  o->align = align;
  o->rtl = rtl;
  o->x = x; o->y = y; o->w = w; o->h = h;
  slide_add(s, o, -1);
  return o;
}

/*
 * Headless smoke test: no display, no window. Everything runs over the
 * module APIs: build a document with latin and Arabic text, the four
 * basic shapes, an SVG and an image, morph-copy two objects to a second
 * slide, save it, read it back, compare, and render a slide and a
 * morphing frame to /tmp.
 */
static int
selftest(void)
{
  const char *arab = "مرحبا بالعالم";     /* "hello world", RTL */
  App *a = &app;
  Doc *d = &a->doc;
  Slide *s0, *s1, *copy;
  Obj *title, *ar, *rect, *ell, *o;
  char svg[PATH_MAX], tid[33], rid[33], eid[33];
  double sw = 0, sh = 0;
  int n0, w, h;
  cairo_surface_t *srf = NULL;

  a->dpi = 96;
  setup_fonts(a);
  doc_init(d);
  doc_reset(d);
  check(d->n == 1 && d->master && d->master->n == 0,
        "a new document holds one empty slide and a master");
  s0 = d->slides[0];

  /* --- master: the bar every slide is drawn over */
  o = obj_new(OBJ_SHAPE);
  o->shape = SHAPE_RECT;
  o->x = 0; o->y = d->h - 60; o->w = d->w; o->h = 60;
  o->r = 0.4; o->g = 0.8; o->b = 1.0;
  o->fr = o->r; o->fg = o->g; o->fb = o->b; o->fa = 1;
  slide_add(d->master, o, -1);

  /* --- slide 1: latin and Arabic text, the four shapes, svg, image */
  title = add_text(s0, "Hello Veda", "Sans 48", ALIGN_CENTER, 0,
                   100, 80, d->w - 200, 100);
  ar = add_text(s0, arab, "Noto Sans Arabic 40", ALIGN_RIGHT, 1,
                100, 200, d->w - 200, 80);
  check(ar && ar->rtl && !strcmp(ar->text, arab),
        "the Arabic object holds its text, base direction RTL");
  snprintf(tid, sizeof tid, "%s", title->id);
  rect = add_shape(s0, SHAPE_RECT, 100, 340, 200, 140, 0);
  snprintf(rid, sizeof rid, "%s", rect->id);
  add_shape(s0, SHAPE_ELLIPSE, 360, 340, 200, 140, 0);
  ell = s0->objs[s0->n - 1];
  ell->fr = 1; ell->fg = 0; ell->fb = 0.5;      /* fill apart from ink  */
  ell->fa = 0.25; ell->stroke_w = 7;
  snprintf(eid, sizeof eid, "%s", ell->id);
  add_shape(s0, SHAPE_LINE, 620, 340, 200, 140, 1);
  add_shape(s0, SHAPE_ARROW, 880, 340, 200, 140, 1);

  if (test_svg(svg)) {
    o = obj_new(OBJ_SVG);
    free(o->path);
    o->path = xstrdup(svg);
    o->x = 100; o->y = 520; o->w = 128; o->h = 128;
    slide_add(s0, o, -1);
    int svgok = svg_natural_size(svg, &sw, &sh) == 0 && sw > 0 && sh > 0;
    check(svgok, "the svg reports %gx%g of its own", sw, sh);
  } else
    check(0, "no svg to test with: %s cannot be written", svg);

  check(make_png(ST_IMG, 120, 80) && file_size(ST_IMG) > 0,
        "a %dx%d test image is written to %s", 120, 80, ST_IMG);
  sw = sh = 0;
  check(image_natural_size(ST_IMG, &sw, &sh) == 0 &&
        (int)sw == 120 && (int)sh == 80, "the image reports 120x80");
  o = obj_new(OBJ_IMAGE);
  free(o->path);
  o->path = xstrdup(ST_IMG);
  o->x = 300; o->y = 520; o->w = 240; o->h = 160;
  slide_add(s0, o, -1);
  n0 = s0->n;

  /* --- slide 2: the title and the rect morph from slide 1 */
  s1 = slide_new();
  o = obj_copy(title, 1);
  o->x = 500; o->y = 420; o->w = 640; o->h = 200; o->rot = 0.4;
  slide_add(s1, o, -1);
  o = obj_copy(rect, 1);
  o->x = 60; o->y = 60; o->w = 600; o->h = 80; o->rot = -0.3;
  slide_add(s1, o, -1);
  add_slide(d, s1);
  check(d->n == 2, "the document now holds two slides");

  /* --- save it, then read the file with fresh eyes */
  o = NULL;
  char *json = doc_to_json(d);
  check(json && *json, "doc_to_json writes %zu bytes",
        json ? strlen(json) : (size_t)0);
  free(json);
  check(doc_save(d, ST_DOC) == 0, "doc_save writes %s", ST_DOC);
  doc_free(d);
  check(doc_open(d, ST_DOC) == 0, "doc_open reads it back (%s)", model_err());
  check(d->n == 2, "%d slides after the round trip", d->n);
  check(d->master && d->master->n == 1, "the master kept its bar");
  if (d->n < 2 || !d->master) {
    fputs("selftest: the document did not survive the file\n", stdout);
    return 1;
  }
  s0 = d->slides[0];
  s1 = d->slides[1];
  check(s0->n == n0, "slide 1 still has its %d objects", n0);
  check(s1->n == 2, "slide 2 has its two morphed objects");

  o = slide_find_id(s0, tid);
  check(o && !strcmp(o->text, "Hello Veda"), "the latin text survived");
  check(o && !strcmp(o->font, "Sans 48") && o->align == ALIGN_CENTER,
        "font and alignment survived");
  o = slide_find_id(s1, tid);
  check(o && o != slide_find_id(s0, tid),
        "the title keeps its id across slides (morph match)");
  check(o && o->x > 400 && o->w > 500 && o->rot > 0.3,
        "and carries its new box and rotation");
  o = slide_find_id(s1, rid);
  check(o && o->w > 500 && o->rot < 0, "the rect morphs too");

  o = slide_find_id(s0, eid);
  check(o && fabs(o->fa - 0.25) < 1e-3 && o->fr > 0.9 && o->fg < 0.1 &&
        fabs(o->fb - 0.5) < 1e-3 && fabs(o->stroke_w - 7) < 1e-3 &&
        o->r < 0.5,
        "an ellipse keeps a see-through fill over an opaque outline");

  for (int i = 0; i < s0->n; i++)
    if (s0->objs[i]->rtl) o = s0->objs[i];
  check(o && o->rtl && !strcmp(o->text, arab),
        "the Arabic text survived byte for byte (%d bytes)",
        o ? (int)strlen(o->text) : 0);
  check(o && !strcmp(o->font, "Noto Sans Arabic 40") && o->align == ALIGN_RIGHT,
        "the Arabic font, its rtl flag and its alignment survived");

  /*
   * What the guides and their numbers measure is the ink of a text, not the
   * layout frame around it - and that ink has to land exactly where it is
   * drawn, on the edge the text is aligned to.
   */
  {
    Obj *t = obj_new(OBJ_TEXT);
    double fb[4], ib[4];

    free(t->text);
    t->text = xstrdup("Ink box");
    free(t->font);
    t->font = xstrdup("DejaVu Sans 40");
    t->x = 100; t->y = 600; t->w = 480; t->h = 100;
    t->align = ALIGN_LEFT;
    obj_bbox(t, fb);
    obj_ink_bbox(t, ib);
    check(ib[0] >= fb[0] - 1 && ib[1] >= fb[1] - 1 &&
          ib[2] <= fb[2] + 1 && ib[3] <= fb[3] + 1 &&
          ib[2] - ib[0] > 20 && ib[3] - ib[1] > 10,
          "the ink of a text stays inside its box (%.0f..%.0f in %.0f..%.0f)",
          ib[0], ib[2], fb[0], fb[2]);
    check(ib[2] - ib[0] < (fb[2] - fb[0]) * 0.8,
          "and is far narrower than the frame it wraps in (%.0f of %.0f)",
          ib[2] - ib[0], fb[2] - fb[0]);
    check(fabs(ib[0] - fb[0]) <= 4, "left ink starts at the box edge (%.1f)",
          ib[0] - fb[0]);
    t->align = ALIGN_RIGHT;
    obj_ink_bbox(t, ib);
    check(fabs(ib[2] - fb[2]) <= 4, "right ink ends at the box edge (%.1f)",
          fb[2] - ib[2]);
    t->align = ALIGN_CENTER;
    obj_ink_bbox(t, ib);
    check(fabs((ib[0] - fb[0]) - (fb[2] - ib[2])) <= 4,
          "centered ink sits in the middle (%.1f apart)",
          (ib[0] - fb[0]) - (fb[2] - ib[2]));

    /*
     * A sentence that does not fit on one line is the case that matters for
     * the guides: the measuring layout has to wrap exactly like the painted
     * one, or a guide number would speak about a line that was never drawn.
     */
    free(t->text);
    t->text = xstrdup("Veda lays a long sentence over several lines inside "
                      "the frame it was given, and never a word beyond it.");
    t->align = ALIGN_LEFT;
    obj_ink_bbox(t, ib);
    check(ib[0] >= fb[0] - 2 && ib[2] <= fb[2] + 2 &&
          ib[1] >= fb[1] - 2 && ib[3] <= fb[3] + 2,
          "a wrapped text keeps its ink inside the frame (%.0f..%.0f of "
          "%.0f..%.0f)", ib[0], ib[2], fb[0], fb[2]);
    check(ib[3] - ib[1] >= 20, "and it really is more than a line (%.0f tall)",
          ib[3] - ib[1]);
    obj_free(t);
  }

  /* a box as wide as the text is exactly as wide as the text: it must
     show the whole label and never trade it for an ellipsis (the tight
     toolbar buttons and picker rows depend on it). The +/- bp mirrors
     the toolbar arithmetic whose float residue once floored a hair too
     far and ellipsized "<" away. */
  {
    cairo_surface_t *sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                                     64, 64);
    cairo_t *cr = cairo_create(sf);
    static const char *lbl[] = { "add", "del", "down", "master",
                                 "F1 help   M-x any command" };
    for (unsigned i = 0; i < sizeof lbl / sizeof *lbl; i++) {
      const double bp = bar_h * 0.28;
      double w = text_w(cr, lbl[i]);
      double got = draw_text(cr, lbl[i], 1, 1, (w + 2 * bp) - 2 * bp, 0,
                             &c_fg);
      check(got >= w - 0.5 && got <= w + 0.5,
            "\"%s\" fits its exact box (%.1f of %.1f)", lbl[i], got, w);
    }
    cairo_destroy(cr);
    cairo_surface_destroy(sf);
  }

  /* the keys are emacs's, and each place has its own meaning for some */
  {
    const char *c1 = keys_lookup("C-x C-s", CX_CANVAS);
    const char *c2 = keys_lookup("M-<", CX_TEXT), *c3 = keys_lookup("M-<", CX_CANVAS);
    const char *c4 = keys_lookup("C-f", CX_TEXT), *c5 = keys_lookup("C-f", CX_CANVAS);
    check(c1 && !strcmp(c1, "save-buffer"), "C-x C-s saves (%s)", c1 ? c1 : "-");
    check(c2 && c3 && !strcmp(c2, "beginning-of-text") && !strcmp(c3, "first-slide"),
          "M-< is the start of the text while typing, the first slide else");
    check(c4 && c5 && !strcmp(c4, "forward-char") && !strcmp(c5, "nudge-right"),
          "C-f moves the caret in a text, the object on the canvas");
    check(keys_is_prefix("C-x", CX_PANEL) && keys_is_prefix("C-c", CX_CANVAS) &&
          !keys_is_prefix("C-x C-s", CX_CANVAS), "C-x and C-c are prefix keys");
    check(keys_selfcheck() == 0, "every key names a command that exists");
  }

  /* --- a text scale lets go of the pango context it replaces */
  {
    cairo_surface_t *ts = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 8, 8);
    cairo_t *tc = cairo_create(ts);
    int gone = 0;
    text_w(tc, "x");                       /* a layout on the old context */
    g_object_weak_ref(G_OBJECT(a->pctx), note_gone, &gone);
    setup_fonts(a);
    text_w(tc, "x");                       /* the layout moves to the new */
    check(gone, "a new font setup frees the old pango context");
    cairo_destroy(tc);
    cairo_surface_destroy(ts);
  }

  /* --- the kill ring: kills in a row join, M-y goes round */
  {
    const char *y;
    kill_command_begin(); kill_push("one", 3, 1);
    kill_command_begin(); kill_push(" two", 4, 1);   /* joins after   */
    kill_command_begin(); kill_push("zero ", 5, -1); /* joins before  */
    kill_command_begin();                            /* another command */
    kill_command_begin(); kill_push("three", 5, 1);
    kill_command_begin(); y = kill_yank();
    check(!strcmp(y, "three"), "C-y yanks the newest kill (%s)", y);
    kill_command_begin(); y = kill_yank_pop();
    check(y && !strcmp(y, "zero one two"),
          "kills in a row are one entry, M-y reaches it (%s)", y ? y : "-");
    kill_command_begin(); kill_push("x", 1, 1);
    kill_command_begin();
    check(!kill_yank_pop(), "M-y does nothing when the key before was no yank");
  }

  for (int i = 0; i < s0->n; i++)
    if (s0->objs[i]->type == OBJ_SHAPE && s0->objs[i]->line_up) o = s0->objs[i];
  check(o && o->line_up, "a line's line_up flag survived");
  for (int i = 0; i < s0->n; i++)
    if (s0->objs[i]->type == OBJ_IMAGE) o = s0->objs[i];
  check(o && o->path && !strcmp(o->path, ST_IMG), "the image path survived");

  /*
   * A shape without a fill is only its outline: the middle of the box is
   * empty for the click, the stroke is not. This is what makes "transparent
   * fill, opaque outline" usable rather than a picture you cannot grab.
   */
  {
    Obj *tri = obj_new(OBJ_SHAPE);
    tri->shape = SHAPE_TRI;
    tri->x = 100; tri->y = 100; tri->w = 200; tri->h = 200;
    tri->fa = 0; tri->stroke_w = 4;
    check(!obj_hit(tri, 200, 250),
          "an unfilled shape is not clicked in the middle");
    check(obj_hit(tri, 200, 100), "but its outline is");
    tri->fa = 1;
    check(obj_hit(tri, 200, 250), "and the same shape is, once it is filled");
    obj_free(tri);
  }

  check(doc_open(d, "/tmp/veda_no_such_file.veda") != 0,
        "a missing file is refused: %s", model_err());

  /* --- render: a slide, then a morphing frame at half time */
  w = (int)(d->w > 0 ? d->w : SLIDE_W);
  h = (int)(d->h > 0 ? d->h : SLIDE_H);
  cairo_surface_destroy(render_thumb(a, s0, w, h));
  check(render_thumb(a, s0, w, h) != NULL &&
        cairo_surface_status(srf = render_thumb(a, s0, w, h)) ==
          CAIRO_STATUS_SUCCESS,
        "slide 1 renders at %dx%d", w, h);
  if (srf) {
    long sz = -1;
    int wr = cairo_surface_write_to_png(srf, ST_S1) == CAIRO_STATUS_SUCCESS
             && (sz = file_size(ST_S1)) > 0;
    check(wr, "wrote %s (%ld bytes)", ST_S1, sz);
    cairo_surface_destroy(srf);
  }

  copy = slide_new();
  for (int i = 0; i < s0->n; i++)
    slide_add(copy, obj_copy(s0->objs[i], 1), -1);
  copy->has_bg = s0->has_bg;
  memcpy(copy->bg, s0->bg, sizeof copy->bg);
  o = NULL;
  cairo_surface_t *sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
  cairo_t *cr = cairo_create(sf);
  render_slide_morph(a, copy, s1, 0.5, cr, w, h);
  cairo_surface_flush(sf);
  check(cairo_surface_status(sf) == CAIRO_STATUS_SUCCESS,
        "a morph frame between the two slides renders");
  long szm = -1;
  int wm = cairo_surface_write_to_png(sf, ST_MORPH) == CAIRO_STATUS_SUCCESS
           && (szm = file_size(ST_MORPH)) > 0;
  check(wm, "wrote %s (%ld bytes)", ST_MORPH, szm);
  cairo_destroy(cr);
  cairo_surface_destroy(sf);
  slide_free(copy);

  render_flush_images();
  srf = render_thumb(a, s1, 320, 180);
  check(srf && cairo_surface_status(srf) == CAIRO_STATUS_SUCCESS,
        "thumbnails survive render_flush_images()");
  cairo_surface_destroy(srf);

  /* --- the three windows keep their proportions on any screen */
  check(bar_h >= 16 && pad > 0 && pad <= bar_h,
        "the interface follows the font: bar_h %.1f, pad %.1f", bar_h, pad);
  {
    static const int scr[][2] = { {640, 480}, {800, 600}, {1024, 768},
                                  {1366, 768},
                                  {1920, 1080}, {2560, 1440}, {3840, 2160} };
    double was = bar_h, pad_was = pad;
    int tw = 0, th = 0, small = 0, small_t = 0;

    tools_size(40, &tw, &th);
    check(tw > 60 && th > 60, "the tools palette asks for %dx%d", tw, th);
    for (size_t i = 0; i < sizeof scr / sizeof *scr; i++) {
      WinBox tools, edit, panel;
      int sw2 = scr[i][0], sh2 = scr[i][1], ok;

      tools_size(40, &tw, &th);
      initial_layout(0, 0, sw2, sh2, tw, &tools, &edit, &panel);
      ok = tools.w > 0 && edit.w >= 100 && panel.w > 0 &&
           tools.x >= 0 && edit.x >= tools.x + tools.w &&
           panel.x >= edit.x + edit.w &&
           panel.x + panel.w <= sw2 && tools.y >= 0 &&
           tools.y + edit.h <= sh2;
      check(ok, "%dx%d: tools %d + canvas %d + strip %d fit at x%d y%d",
            sw2, sh2, tools.w, edit.w, panel.w, tools.x, tools.y);
      if (!i) {
        int tw0, th0;                       /* the palette at this font */
        tools_size((int)(was * 1.35), &tw0, &th0);
        small = panel.w, small_t = tw0;
      }
    }
    /*
     * A 4K panel at Xft.dpi 220 holds 2.3 times the pixels of the same panel
     * at 96 dpi and has to show the same interface 2.3 times bigger: no
     * window may keep a width it was handed in device pixels.
     */
    bar_h = was * 2.3; pad = bar_h / 10;
    { WinBox tools, edit, panel;
      tools_size((int)(bar_h * 1.35), &tw, &th);
      initial_layout(0, 0, 3840, 2160, tw, &tools, &edit, &panel);
      check(panel.w > small * 2 && edit.w > 1000 && tools.w > small_t * 3 / 2,
            "a 220 dpi 4K panel scales the layout with the font: strip %d, "
            "canvas %d, tools %d (was strip %d, tools %d at 96 dpi)",
            panel.w, edit.w, tools.w, small, small_t); }
    bar_h = was; pad = pad_was;
  }

  {
    /* the paste-the-selection helper must not lose bytes either way */
    char *p = NULL;
    int c = increase_text("ab ef", 2, "cd", &p);
    check(p && c == 4 && !strcmp(p, "abcd ef"), "increase_text inserts: %s",
          p ? p : "(null)");
    free(p); p = NULL;
    c = increase_text("ab ef", 5, "!", &p);
    check(p && c == 6 && !strcmp(p, "ab ef!"), "increase_text appends: %s",
          p ? p : "(null)");
    free(p);
  }

  doc_free(d);
  if (nfail) printf("FAIL: %d problems\n", nfail);
  else printf("selftest: PASS\n");
  fflush(stdout);
  return nfail ? 1 : 0;
}

/* ----------------------------------------------------------------- main */

static void
usage(FILE *f)
{
  fputs("usage: veda [options] [FILE" DOC_EXT "]\n"
        "\n"
        "  FILE                open this presentation\n"
        "  --render FILE [N] OUT.png\n"
        "                      write slide N (1-based, default 1) of FILE\n"
        "                      to a PNG; needs no display\n"
        "  --pdf FILE [OUTDIR] write every slide of FILE to its own\n"
        "                      one-page PDF slide-NN.pdf in OUTDIR\n"
        "                      (the current one); needs no display\n"
        "  --selftest          run the headless self test\n"
        "  -h, --help          this help\n"
        "\n"
        "The keys are emacs's: C-x C-f open  C-x C-s save  C-x C-w save as\n"
        "C-c C-p present  C-/ undo  C-x C-c quit  M-x any command  F1 help\n", f);
}

int
main(int argc, char **argv)
{
  const char *path = NULL;

  setlocale(LC_ALL, "");          /* UTF-8 text and the XIM modifiers */

  if (argc > 1 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help"))) {
    usage(stdout);
    return 0;
  }
  if (argc > 1 && !strcmp(argv[1], "--render")) return do_render(argc, argv);
  if (argc > 1 && !strcmp(argv[1], "--pdf")) return do_pdf(argc, argv);
  if (argc > 1 && !strcmp(argv[1], "--selftest")) return selftest();

  for (int i = 1; i < argc; i++) {
    if (argv[i][0] == '-' && argv[i][1]) {
      fprintf(stderr, APP_NAME ": unknown option '%s'\n", argv[i]);
      usage(stderr);
      return 1;
    }
    if (!path) path = argv[i];
  }

  app.dpi = 96;
  app.view_fit = 1;                 /* the slide fills the canvas at start */
  doc_init(&app.doc);
  setup_fonts(&app);              /* fonts exist before the display does */
  if (!(app.dpy = XOpenDisplay(NULL))) {
    const char *dn = getenv("DISPLAY");
    fprintf(stderr, APP_NAME ": cannot open the X display '%s'\n",
            dn ? dn : "(unset)");
    return 1;
  }
  XSetErrorHandler(x_err);         /* a refused request must not be fatal */
  setup_x();                       /* dpi_from_xrm(), then setup_fonts() */

  if (path) app_open_path(&app, path);
  else app_new_doc(&app);
  app.message[0] = 0;              /* the bar shows "F1 help   M-x ..." */
  redraw(W_EDIT | W_PANEL);
  run();
  return 0;
}
