/*
 * keys.c - the keys of veda, emacs's: a table of key sequences, a table of
 * named commands, prefix keys (C-x, C-c, C-h), M-x, C-h k / C-h f and the
 * help pane, which lists the table and so is never out of date.
 *
 * The same key may run different commands in different places: C-f moves
 * the caret while a text box is being typed into, nudges the selected
 * object on the canvas and is nothing in the slides window. A key entry
 * therefore carries the contexts it is good for (CX_CANVAS, CX_TEXT,
 * CX_PANEL); the entries meant for one place are looked at before the
 * ones that hold everywhere (CX_ALL), so M-< is the beginning of the text
 * while typing and the first slide otherwise.
 *
 * Meta is Alt (Mod1) or Super (Mod4): the desktop this was made for has
 * x-super-keysym set to meta in emacs.
 *
 * See INTERFACE.md, section 5. MIT License.
 */
#include "veda.h"

#include <ctype.h>

/* ---------------------------------------------------------------- naming */

static const char *
special_name(KeySym ks)
{
  static char fk[8];
  switch (ks) {
  case XK_Return: case XK_KP_Enter: return "RET";
  case XK_Tab: case XK_KP_Tab:      return "TAB";
  case XK_ISO_Left_Tab:             return "<backtab>";
  case XK_Escape:                   return "ESC";
  case XK_BackSpace:                return "DEL";
  case XK_space: case XK_KP_Space:  return "SPC";
  case XK_Delete: case XK_KP_Delete: return "<delete>";
  case XK_Insert: case XK_KP_Insert: return "<insert>";
  case XK_Left: case XK_KP_Left:    return "<left>";
  case XK_Right: case XK_KP_Right:  return "<right>";
  case XK_Up: case XK_KP_Up:        return "<up>";
  case XK_Down: case XK_KP_Down:    return "<down>";
  case XK_Prior: case XK_KP_Prior:  return "<prior>";
  case XK_Next: case XK_KP_Next:    return "<next>";
  case XK_Home: case XK_KP_Home:    return "<home>";
  case XK_End: case XK_KP_End:      return "<end>";
  case XK_KP_Add:                   return "+";
  case XK_KP_Subtract:              return "-";
  case XK_KP_Multiply:              return "*";
  case XK_KP_Divide:                return "/";
  default: break;
  }
  if (ks >= XK_F1 && ks <= XK_F35) {
    snprintf(fk, sizeof fk, "<f%d>", (int)(ks - XK_F1 + 1));
    return fk;
  }
  return NULL;
}

int
key_name(XKeyEvent *e, char *out, size_t n)
{
  XKeyEvent k = *e;
  char buf[16], one[2] = { 0, 0 };
  const char *nm;
  KeySym ks = NoSymbol;
  int ctrl = e->state & ControlMask, meta = e->state & (Mod1Mask | Mod4Mask);
  int shift = e->state & ShiftMask, special;

  /* the symbol with Shift applied but no Control or Meta: C-c D is a
     capital D, C-x C-+ is the plus of the keyboard's layout */
  k.state &= ~(ControlMask | Mod1Mask | Mod4Mask);
  XLookupString(&k, buf, (int)sizeof buf, &ks, NULL);
  switch (ks) {
  case NoSymbol:
  case XK_Shift_L: case XK_Shift_R: case XK_Control_L: case XK_Control_R:
  case XK_Alt_L: case XK_Alt_R: case XK_Super_L: case XK_Super_R:
  case XK_Meta_L: case XK_Meta_R: case XK_Hyper_L: case XK_Hyper_R:
  case XK_ISO_Level3_Shift: case XK_Caps_Lock: case XK_Num_Lock:
  case XK_Mode_switch:
    return 0;
  default: break;
  }
  nm = special_name(ks);
  special = nm != NULL && ks != XK_ISO_Left_Tab && ks != XK_space;
  if (!nm) {
    if (ks >= 0x21 && ks <= 0x7e) { one[0] = (char)ks; nm = one; }
    else if (!(nm = XKeysymToString(ks))) return 0;
  }
  snprintf(out, n, "%s%s%s%s", ctrl ? "C-" : "", meta ? "M-" : "",
           shift && special ? "S-" : "", nm);
  return 1;
}

/* ------------------------------------------------------------- commands */

typedef void (*CmdFn)(App *a, int op, int arg);
typedef struct { const char *name; CmdFn fn; int op; const char *doc; } Cmd;
typedef struct { const char *seq; const char *cmd; int ctx; int arg; } Key;

int keys_shift;                    /* the key had S- that no entry wanted */
static int kb_win = W_EDIT;        /* the window the key was typed in     */
static char pending[240];          /* a prefix typed: "C-x", "C-c", "C-h" */
static int describing;             /* C-h k: describe the next key        */

enum {
  G_MX = 1, G_KQUIT, G_QUIT, G_FIND, G_SAVE, G_WRITE, G_NEW, G_HELP,
  G_DKEY, G_DFN, G_UNDO, G_PRESENT, G_SCALE_UP, G_SCALE_DOWN, G_SCALE_0,
  G_SCROLL_UP, G_SCROLL_DOWN
};

static void global_cmd(App *a, int op, int arg);
static void act_cmd(App *a, int op, int arg) { (void)arg; editor_action(a, op); }
static void isearch_cmd(App *a, int op, int arg) { (void)arg; editor_isearch_begin(a, op); }

static const Cmd cmds[] = {
  /* everywhere */
  { "execute-extended-command", global_cmd, G_MX, "run a command by its name" },
  { "keyboard-quit", global_cmd, G_KQUIT,
    "leave a prefix, the help, the text being typed, the mark or the selection" },
  { "save-buffer", global_cmd, G_SAVE, "write the presentation to its file" },
  { "write-file", global_cmd, G_WRITE, "write the presentation to another file" },
  { "find-file", global_cmd, G_FIND, "open a presentation" },
  { "new-presentation", global_cmd, G_NEW,
    "start an empty presentation (asks again when there are unsaved changes)" },
  { "quit", global_cmd, G_QUIT, "quit veda (asks again when there are unsaved changes)" },
  { "help", global_cmd, G_HELP, "show or hide the list of keys" },
  { "isearch-forward", isearch_cmd, 1,
    "search the text of the slides as you type; C-s again finds the next" },
  { "isearch-backward", isearch_cmd, -1,
    "search the text of the slides backward as you type; C-r again" },
  { "describe-key", global_cmd, G_DKEY, "say what the next key does" },
  { "describe-function", global_cmd, G_DFN, "say what a command does and its keys" },
  { "undo", global_cmd, G_UNDO, "take back the last change (64 steps)" },
  { "present", global_cmd, G_PRESENT,
    "show the presentation from the current slide (ESC or q leaves it)" },
  { "next-slide", panel_cmd, PC_NEXT, "go to the next slide" },
  { "previous-slide", panel_cmd, PC_PREV, "go to the previous slide" },
  { "first-slide", panel_cmd, PC_FIRST, "go to the first slide" },
  { "last-slide", panel_cmd, PC_LAST, "go to the last slide" },
  { "scroll-up-command", global_cmd, G_SCROLL_UP,
    "scroll the help down while it is open, else the next slide" },
  { "scroll-down-command", global_cmd, G_SCROLL_DOWN,
    "scroll the help up while it is open, else the previous slide" },
  { "new-slide", panel_cmd, PC_ADD, "add an empty slide after this one" },
  { "duplicate-slide", panel_cmd, PC_DUP,
    "copy this slide after it; its objects keep their ids and morph" },
  { "delete-slide", panel_cmd, PC_DEL, "delete this slide" },
  { "move-slide-up", panel_cmd, PC_UP, "swap this slide with the one before it" },
  { "move-slide-down", panel_cmd, PC_DOWN, "swap this slide with the one after it" },
  { "toggle-master", panel_cmd, PC_MASTER,
    "edit the master slide, drawn under every slide, or go back to the slides" },
  { "set-talk-length", editor_cmd, EC_TALK_LENGTH,
    "give the talk a length; the presenter screen counts it down" },
  { "text-scale-increase", global_cmd, G_SCALE_UP, "make the interface bigger" },
  { "text-scale-decrease", global_cmd, G_SCALE_DOWN, "make the interface smaller" },
  { "text-scale-reset", global_cmd, G_SCALE_0, "the interface at its own size" },

  /* the canvas */
  { "tool-select", editor_tool, TOOL_SELECT, "the pointer: select, move, resize, rotate" },
  { "tool-text", editor_tool, TOOL_TEXT, "a click on the canvas makes a text box" },
  { "tool-rectangle", editor_tool, TOOL_RECT, "drag a rectangle" },
  { "tool-rounded-rectangle", editor_tool, TOOL_RRECT, "drag a rounded rectangle" },
  { "tool-ellipse", editor_tool, TOOL_ELLIPSE, "drag an ellipse" },
  { "tool-line", editor_tool, TOOL_LINE, "drag a line" },
  { "tool-arrow", editor_tool, TOOL_ARROW, "drag an arrow" },
  { "tool-triangle", editor_tool, TOOL_TRI, "drag a triangle" },
  { "tool-star", editor_tool, TOOL_STAR, "drag a star" },
  { "insert-image", act_cmd, ACT_IMG, "put a picture on the slide (a file name)" },
  { "insert-svg", act_cmd, ACT_SVG, "put an SVG drawing on the slide, it stays vector" },
  { "edit-text", editor_cmd, EC_EDIT_TEXT, "type into the selected text box" },
  { "next-object", editor_cmd, EC_NEXT_OBJ, "select the next object of the slide" },
  { "previous-object", editor_cmd, EC_PREV_OBJ, "select the previous object" },
  { "nudge-left", editor_cmd, EC_NUDGE_L, "move the selection left (a unit, or ten)" },
  { "nudge-right", editor_cmd, EC_NUDGE_R, "move the selection right" },
  { "nudge-up", editor_cmd, EC_NUDGE_U, "move the selection up" },
  { "nudge-down", editor_cmd, EC_NUDGE_D, "move the selection down" },
  { "delete-object", act_cmd, ACT_DEL, "delete the selected object" },
  { "duplicate-object", act_cmd, ACT_DUP,
    "copy the selection on this slide, with a new id (it does not morph)" },
  { "copy-to-next-slide", editor_cmd, EC_MORPH,
    "copy the selection to the next slide with the same id: it morphs there" },
  { "kill-object", editor_cmd, EC_KILL_OBJ, "cut the selected object" },
  { "copy-object", editor_cmd, EC_COPY_OBJ, "copy the selected object" },
  { "yank-object", editor_cmd, EC_YANK_OBJ, "paste the copied object at the centre" },
  { "bring-forward", act_cmd, ACT_FR, "raise the selection one step" },
  { "send-backward", act_cmd, ACT_BK, "lower the selection one step" },
  { "text-size-increase", editor_cmd, EC_SIZE_UP, "the selected text bigger" },
  { "text-size-decrease", editor_cmd, EC_SIZE_DOWN, "the selected text smaller" },
  { "font-picker", act_cmd, ACT_FONT, "choose the font and its size" },
  { "color-picker", act_cmd, ACT_CLR, "choose the colour" },
  { "toggle-direction", act_cmd, ACT_DIR, "a text right-to-left (Arabic) or left-to-right" },
  { "align-left", act_cmd, ACT_ALN_L, "the text flush left in its box" },
  { "align-center", act_cmd, ACT_ALN_C, "the text centred in its box" },
  { "align-right", act_cmd, ACT_ALN_R, "the text flush right in its box" },
  { "toggle-fill", act_cmd, ACT_NOFILL, "a shape filled or only its outline" },
  { "outline-width", act_cmd, ACT_STROKE, "the width of a shape's outline" },
  { "flip-line", editor_cmd, EC_FLIP_LINE, "a line or arrow along its other diagonal" },
  { "toggle-fit", act_cmd, ACT_FIT, "fit the slide to the window, or a free view" },

  /* typing into a text box */
  { "forward-char", editor_cmd, ET_FWD_CHAR, "the caret one character on" },
  { "backward-char", editor_cmd, ET_BACK_CHAR, "the caret one character back" },
  { "next-line", editor_cmd, ET_NEXT_LINE, "the caret one line down" },
  { "previous-line", editor_cmd, ET_PREV_LINE, "the caret one line up" },
  { "forward-word", editor_cmd, ET_FWD_WORD, "the caret to the end of the word" },
  { "backward-word", editor_cmd, ET_BACK_WORD, "the caret to the start of the word" },
  { "move-beginning-of-line", editor_cmd, ET_BOL, "the caret to the start of the line" },
  { "move-end-of-line", editor_cmd, ET_EOL, "the caret to the end of the line" },
  { "beginning-of-text", editor_cmd, ET_BOT, "the caret to the start of the text" },
  { "end-of-text", editor_cmd, ET_EOT, "the caret to the end of the text" },
  { "delete-char", editor_cmd, ET_DEL_CHAR, "delete the character after the caret" },
  { "delete-backward-char", editor_cmd, ET_BACK_DEL, "delete the character before the caret" },
  { "kill-word", editor_cmd, ET_KILL_WORD, "cut to the end of the word" },
  { "backward-kill-word", editor_cmd, ET_BACK_KILL_WORD, "cut to the start of the word" },
  { "kill-line", editor_cmd, ET_KILL_LINE, "cut to the end of the line" },
  { "kill-region", editor_cmd, ET_KILL_REGION, "cut the region" },
  { "kill-ring-save", editor_cmd, ET_COPY_REGION, "copy the region" },
  { "yank", editor_cmd, ET_YANK, "paste what was cut or copied last" },
  { "yank-pop", editor_cmd, ET_YANK_POP,
    "right after C-y: the next older entry of the kill ring instead" },
  { "set-mark-command", editor_cmd, ET_SET_MARK, "start a region at the caret" },
  { "mark-whole-text", editor_cmd, ET_MARK_ALL, "the whole text is the region" },
  { "newline", editor_cmd, ET_NEWLINE, "break the line" },
};
enum { N_CMD = sizeof cmds / sizeof *cmds };

#define CE (CX_CANVAS | CX_TEXT)
static const Key keys[] = {
  /* everywhere */
  { "M-x", "execute-extended-command", CX_ALL, 0 },
  { "C-g", "keyboard-quit", CX_ALL, 0 },
  { "ESC", "keyboard-quit", CX_ALL, 0 },
  { "C-x C-s", "save-buffer", CX_ALL, 0 },
  { "C-x C-w", "write-file", CX_ALL, 0 },
  { "C-x C-f", "find-file", CX_ALL, 0 },
  { "C-c C-n", "new-presentation", CX_ALL, 0 },
  { "C-x C-c", "quit", CX_ALL, 0 },
  { "<f1>", "help", CX_ALL, 0 },
  { "C-s", "isearch-forward", CX_ALL, 0 },
  { "C-r", "isearch-backward", CX_ALL, 0 },
  { "C-h b", "help", CX_ALL, 0 },
  { "C-h ?", "help", CX_ALL, 0 },
  { "C-h k", "describe-key", CX_ALL, 0 },
  { "C-h f", "describe-function", CX_ALL, 0 },
  { "C-/", "undo", CX_ALL, 0 },
  { "C-_", "undo", CX_ALL, 0 },
  { "C-x u", "undo", CX_ALL, 0 },
  { "C-z", "undo", CX_ALL, 0 },
  { "C-c C-p", "present", CX_ALL, 0 },
  { "<f5>", "present", CX_ALL, 0 },
  { "M-n", "next-slide", CX_ALL, 0 },
  { "C-x ]", "next-slide", CX_ALL, 0 },
  { "<next>", "next-slide", CX_ALL, 0 },
  { "M-p", "previous-slide", CX_ALL, 0 },
  { "C-x [", "previous-slide", CX_ALL, 0 },
  { "<prior>", "previous-slide", CX_ALL, 0 },
  { "M-<", "first-slide", CX_ALL, 0 },
  { "M->", "last-slide", CX_ALL, 0 },
  { "C-v", "scroll-up-command", CX_ALL, 0 },
  { "M-v", "scroll-down-command", CX_ALL, 0 },
  { "C-c n", "new-slide", CX_ALL, 0 },
  { "C-c C-d", "duplicate-slide", CX_ALL, 0 },
  { "C-c C-k", "delete-slide", CX_ALL, 0 },
  { "M-<up>", "move-slide-up", CX_ALL, 0 },
  { "C-c <up>", "move-slide-up", CX_ALL, 0 },
  { "M-<down>", "move-slide-down", CX_ALL, 0 },
  { "C-c <down>", "move-slide-down", CX_ALL, 0 },
  { "C-c m", "toggle-master", CX_ALL, 0 },
  { "C-c l", "set-talk-length", CX_ALL, 0 },
  { "C-x C-=", "text-scale-increase", CX_ALL, 0 },
  { "C-x C-+", "text-scale-increase", CX_ALL, 0 },
  { "C-x C--", "text-scale-decrease", CX_ALL, 0 },
  { "C-x C-0", "text-scale-reset", CX_ALL, 0 },

  /* the canvas, and also while typing */
  { "C-c C-l", "align-left", CE, 0 },
  { "C-c C-e", "align-center", CE, 0 },
  { "C-c C-r", "align-right", CE, 0 },
  { "C-c C-f", "toggle-fill", CE, 0 },
  { "C-c C-t", "outline-width", CE, 0 },
  { "C-c f", "font-picker", CE, 0 },
  { "C-c c", "color-picker", CE, 0 },

  /* the canvas: no text is typed there, so plain letters are tools */
  { "v", "tool-select", CX_CANVAS, 0 },
  { "t", "tool-text", CX_CANVAS, 0 },
  { "r", "tool-rectangle", CX_CANVAS, 0 },
  { "q", "tool-rounded-rectangle", CX_CANVAS, 0 },
  { "e", "tool-ellipse", CX_CANVAS, 0 },
  { "l", "tool-line", CX_CANVAS, 0 },
  { "a", "tool-arrow", CX_CANVAS, 0 },
  { "i", "insert-image", CX_CANVAS, 0 },
  { "C-c i", "insert-image", CX_CANVAS, 0 },
  { "s", "insert-svg", CX_CANVAS, 0 },
  { "C-c s", "insert-svg", CX_CANVAS, 0 },
  { "f", "font-picker", CX_CANVAS, 0 },
  { "c", "color-picker", CX_CANVAS, 0 },
  { "d", "toggle-direction", CX_CANVAS, 0 },
  { "g", "flip-line", CX_CANVAS, 0 },
  { "m", "toggle-fit", CX_CANVAS, 0 },
  { "C-l", "toggle-fit", CX_CANVAS, 0 },
  { "RET", "edit-text", CX_CANVAS, 0 },
  { "TAB", "next-object", CX_CANVAS, 0 },
  { "<backtab>", "previous-object", CX_CANVAS, 0 },
  { "C-f", "nudge-right", CX_CANVAS, 1 },
  { "<right>", "nudge-right", CX_CANVAS, 1 },
  { "S-<right>", "nudge-right", CX_CANVAS, 10 },
  { "M-f", "nudge-right", CX_CANVAS, 10 },
  { "C-b", "nudge-left", CX_CANVAS, 1 },
  { "<left>", "nudge-left", CX_CANVAS, 1 },
  { "S-<left>", "nudge-left", CX_CANVAS, 10 },
  { "M-b", "nudge-left", CX_CANVAS, 10 },
  { "C-p", "nudge-up", CX_CANVAS, 1 },
  { "<up>", "nudge-up", CX_CANVAS, 1 },
  { "S-<up>", "nudge-up", CX_CANVAS, 10 },
  { "C-n", "nudge-down", CX_CANVAS, 1 },
  { "<down>", "nudge-down", CX_CANVAS, 1 },
  { "S-<down>", "nudge-down", CX_CANVAS, 10 },
  { "C-d", "delete-object", CX_CANVAS, 0 },
  { "<delete>", "delete-object", CX_CANVAS, 0 },
  { "DEL", "delete-object", CX_CANVAS, 0 },
  { "C-c d", "duplicate-object", CX_CANVAS, 0 },
  { "C-c D", "copy-to-next-slide", CX_CANVAS, 0 },
  { "C-w", "kill-object", CX_CANVAS, 0 },
  { "M-w", "copy-object", CX_CANVAS, 0 },
  { "C-y", "yank-object", CX_CANVAS, 0 },
  { "]", "bring-forward", CX_CANVAS, 0 },
  { "[", "send-backward", CX_CANVAS, 0 },
  { "+", "text-size-increase", CX_CANVAS, 0 },
  { "=", "text-size-increase", CX_CANVAS, 0 },
  { "-", "text-size-decrease", CX_CANVAS, 0 },

  /* typing into a text box */
  { "C-f", "forward-char", CX_TEXT, 0 },
  { "<right>", "forward-char", CX_TEXT, 0 },
  { "C-b", "backward-char", CX_TEXT, 0 },
  { "<left>", "backward-char", CX_TEXT, 0 },
  { "C-n", "next-line", CX_TEXT, 0 },
  { "<down>", "next-line", CX_TEXT, 0 },
  { "C-p", "previous-line", CX_TEXT, 0 },
  { "<up>", "previous-line", CX_TEXT, 0 },
  { "M-f", "forward-word", CX_TEXT, 0 },
  { "C-<right>", "forward-word", CX_TEXT, 0 },
  { "M-b", "backward-word", CX_TEXT, 0 },
  { "C-<left>", "backward-word", CX_TEXT, 0 },
  { "C-a", "move-beginning-of-line", CX_TEXT, 0 },
  { "<home>", "move-beginning-of-line", CX_TEXT, 0 },
  { "C-e", "move-end-of-line", CX_TEXT, 0 },
  { "<end>", "move-end-of-line", CX_TEXT, 0 },
  { "M-<", "beginning-of-text", CX_TEXT, 0 },
  { "M->", "end-of-text", CX_TEXT, 0 },
  { "C-d", "delete-char", CX_TEXT, 0 },
  { "<delete>", "delete-char", CX_TEXT, 0 },
  { "DEL", "delete-backward-char", CX_TEXT, 0 },
  { "M-d", "kill-word", CX_TEXT, 0 },
  { "M-DEL", "backward-kill-word", CX_TEXT, 0 },
  { "C-DEL", "backward-kill-word", CX_TEXT, 0 },
  { "C-k", "kill-line", CX_TEXT, 0 },
  { "C-w", "kill-region", CX_TEXT, 0 },
  { "M-w", "kill-ring-save", CX_TEXT, 0 },
  { "C-y", "yank", CX_TEXT, 0 },
  { "M-y", "yank-pop", CX_TEXT, 0 },
  { "C-SPC", "set-mark-command", CX_TEXT, 0 },
  { "C-@", "set-mark-command", CX_TEXT, 0 },
  { "C-x h", "mark-whole-text", CX_TEXT, 0 },
  { "RET", "newline", CX_TEXT, 0 },
  { "C-j", "newline", CX_TEXT, 0 },

  /* the slides window */
  { "C-n", "next-slide", CX_PANEL, 1 },
  { "<down>", "next-slide", CX_PANEL, 1 },
  { "C-p", "previous-slide", CX_PANEL, 1 },
  { "<up>", "previous-slide", CX_PANEL, 1 },
  { "RET", "present", CX_PANEL, 0 },
  { "n", "new-slide", CX_PANEL, 0 },
  { "d", "duplicate-slide", CX_PANEL, 0 },
  { "m", "toggle-master", CX_PANEL, 0 },
  { "C-d", "delete-slide", CX_PANEL, 0 },
  { "<delete>", "delete-slide", CX_PANEL, 0 },
  { "DEL", "delete-slide", CX_PANEL, 0 },
};
enum { N_KEY = sizeof keys / sizeof *keys };

int cmd_count(void) { return N_CMD; }
const char *cmd_name(int i) { return i >= 0 && i < N_CMD ? cmds[i].name : NULL; }

static const Cmd *
find_cmd(const char *name)
{
  for (int i = 0; i < N_CMD; i++)
    if (!strcmp(cmds[i].name, name)) return &cmds[i];
  return NULL;
}

int
keys_selfcheck(void)
{
  int bad = 0;
  for (int i = 0; i < N_KEY; i++)
    if (!find_cmd(keys[i].cmd)) {
      fprintf(stderr, "veda: %s runs %s, which is no command\n", keys[i].seq,
              keys[i].cmd);
      bad++;
    }
  return bad;
}

const char *
cmd_doc(const char *name)
{
  const Cmd *c = find_cmd(name);
  return c ? c->doc : NULL;
}

/* entries for one place first, then those for everywhere */
static const Key *
lookup(const char *seq, int ctx)
{
  for (int pass = 0; pass < 2; pass++)
    for (int i = 0; i < N_KEY; i++) {
      const Key *k = &keys[i];
      int here = pass == 0 ? (k->ctx != CX_ALL && (k->ctx & ctx))
                           : k->ctx == CX_ALL;
      if (here && !strcmp(k->seq, seq)) return k;
    }
  return NULL;
}

const char *
keys_lookup(const char *seq, int ctx)
{
  const Key *k = lookup(seq, ctx);
  return k ? k->cmd : NULL;
}

int
keys_is_prefix(const char *seq, int ctx)
{
  size_t l = strlen(seq);
  for (int i = 0; i < N_KEY; i++)
    if ((keys[i].ctx & ctx) && !strncmp(keys[i].seq, seq, l) &&
        keys[i].seq[l] == ' ')
      return 1;
  return 0;
}

void
keys_for(const char *cmd, int ctx, char *out, size_t n)
{
  size_t used = 0;
  out[0] = 0;
  for (int i = 0; i < N_KEY; i++) {
    const Key *k = &keys[i];
    int want = !ctx || (ctx == CX_ALL ? k->ctx == CX_ALL
                                      : k->ctx != CX_ALL && (k->ctx & ctx));
    if (!want || strcmp(k->cmd, cmd)) continue;
    /* the same sequence once, even when it is bound in several places */
    {
      char probe[80];
      snprintf(probe, sizeof probe, "%s", k->seq);
      int seen = 0;
      for (int j = 0; j < i; j++)
        if (!strcmp(keys[j].seq, probe) && !strcmp(keys[j].cmd, cmd) &&
            (!ctx || (ctx == CX_ALL ? keys[j].ctx == CX_ALL
                      : keys[j].ctx != CX_ALL && (keys[j].ctx & ctx))))
          seen = 1;
      if (seen) continue;
    }
    used += (size_t)snprintf(out + used, used < n ? n - used : 0, "%s%s",
                             used ? ", " : "", k->seq);
    if (used >= n) { out[n - 1] = 0; return; }
  }
}

const char *keys_pending(void) { return pending; }
int keys_describing(void) { return describing; }

/* ------------------------------------------------------------- running */

static void
run_cmd(App *a, const Cmd *c, int arg)
{
  if (strcmp(c->name, "quit")) a->quit_armed = 0;
  if (strcmp(c->name, "new-presentation")) a->new_armed = 0;
  c->fn(a, c->op, arg ? arg : 1);
  redraw(W_EDIT | W_PANEL);
  redraw(W_TOOLS);
}

int
keys_run(App *a, const char *name)
{
  const Cmd *c = find_cmd(name);
  if (!c) { msg(a, &c_err, "%s is not a command", name); return 0; }
  keys_shift = 0;
  run_cmd(a, c, 0);
  return 1;
}

void
keys_describe_fn(App *a, const char *name)
{
  const Cmd *c = find_cmd(name);
  char k[256];
  if (!c) { msg(a, &c_err, "%s is not a command", name); return; }
  keys_for(c->name, 0, k, sizeof k);
  msg(a, &c_accent, "%s (%s) - %s", c->name, *k ? k : "M-x only", c->doc);
}

static int
ctx_of(App *a, Window win)
{
  if (win == a->win_panel) return CX_PANEL;
  return a->editing ? CX_TEXT : CX_CANVAS;
}

/* "C-x S-<left>" -> "C-x <left>": 1 when there was an S- to drop */
static int
drop_shift(const char *seq, char *out, size_t n)
{
  const char *last = strrchr(seq, ' ');
  const char *s = strstr(last ? last : seq, "S-");
  if (!s) return 0;
  snprintf(out, n, "%.*s%s", (int)(s - seq), seq, s + 2);
  return 1;
}

void
keys_press(App *a, XKeyEvent *e, Window win)
{
  char kn[64], seq[sizeof pending + 72], alt[sizeof pending + 72];
  const Key *k;
  int ctx;

  if (!key_name(e, kn, sizeof kn)) return;
  kb_win = win == a->win_panel ? W_PANEL : W_EDIT;
  ctx = ctx_of(a, win);
  if (*pending) snprintf(seq, sizeof seq, "%s %s", pending, kn);
  else snprintf(seq, sizeof seq, "%s", kn);

  /* C-g leaves a prefix (and C-h k) before it is anything else */
  if ((*pending || describing) && (!strcmp(kn, "C-g") || !strcmp(kn, "ESC"))) {
    pending[0] = 0;
    describing = 0;
    msg(a, &c_dim, "quit");
    redraw(W_EDIT | W_PANEL);
    return;
  }

  keys_shift = 0;
  k = lookup(seq, ctx);
  if (!k && drop_shift(seq, alt, sizeof alt) && (k = lookup(alt, ctx)))
    keys_shift = 1;
  if (!k && keys_is_prefix(seq, ctx)) {
    snprintf(pending, sizeof pending, "%.200s", seq);
    redraw(W_EDIT | W_PANEL);
    return;
  }
  pending[0] = 0;

  if (describing) {
    describing = 0;
    if (k) {
      const Cmd *c = find_cmd(k->cmd);
      msg(a, &c_accent, "%s runs %s - %s", seq, k->cmd, c ? c->doc : "");
    } else
      msg(a, &c_dim, "%s is undefined", seq);
    redraw(W_EDIT | W_PANEL);
    return;
  }
  kill_command_begin();             /* a command, or a typed character */
  if (k) {
    const Cmd *c = find_cmd(k->cmd);
    if (c) run_cmd(a, c, k->arg);
    return;
  }
  /* a plain key in a text box is the text itself */
  if (ctx == CX_TEXT && !strchr(seq, ' ') && strncmp(kn, "C-", 2) &&
      strncmp(kn, "M-", 2)) {
    editor_key(a, e);
    return;
  }
  msg(a, &c_dim, "%s is undefined", seq);
  redraw(W_EDIT | W_PANEL);
}

/* the default directory of the file prompts: the document's, with a / */
static void
doc_dir(App *a, char *out, size_t n)
{
  const char *p = a->doc.path, *sl = strrchr(p, '/');
  const char *home = getenv("HOME");
  out[0] = 0;
  if (!p[0] || !sl) return;
  if (home && *home && !strncmp(p, home, strlen(home)) && p[strlen(home)] == '/')
    snprintf(out, n, "~%.*s", (int)(sl - p - strlen(home) + 1), p + strlen(home));
  else
    snprintf(out, n, "%.*s", (int)(sl - p + 1), p);
}

static void
global_cmd(App *a, int op, int arg)
{
  char init[PATH_MAX];

  switch (op) {
  case G_MX:
    a->prompt_win = kb_win;
    app_ask(a, MP_COMMAND, "M-x", "", CMP_COMMANDS);
    break;
  case G_KQUIT:
    if (a->help) a->help = 0;
    else if (kb_win == W_PANEL) panel_cmd(a, PC_QUIT, 0);
    else if (a->editing) editor_cmd(a, ET_QUIT, 0);
    else editor_cmd(a, EC_DESELECT, 0);
    msg(a, &c_dim, "quit");
    break;
  case G_QUIT: app_quit(a); break;
  case G_FIND:
    doc_dir(a, init, sizeof init);
    a->prompt_win = kb_win;
    app_ask(a, MP_OPEN, "find file", init, CMP_FILES);
    break;
  case G_SAVE: app_save(a, NULL); break;
  case G_WRITE:
    if (a->doc.path[0]) {
      const char *home = getenv("HOME");
      if (home && *home && !strncmp(a->doc.path, home, strlen(home)) &&
          a->doc.path[strlen(home)] == '/')
        snprintf(init, sizeof init, "~%s", a->doc.path + strlen(home));
      else snprintf(init, sizeof init, "%s", a->doc.path);
    } else
      snprintf(init, sizeof init, "untitled" DOC_EXT);
    a->prompt_win = kb_win;
    app_ask(a, MP_SAVEAS, "write file", init, CMP_FILES);
    break;
  case G_NEW: app_new_cmd(a); break;
  case G_HELP:
    a->help = !a->help;
    a->help_scroll = 0;
    break;
  case G_DKEY:
    describing = 1;
    break;
  case G_DFN:
    a->prompt_win = kb_win;
    app_ask(a, MP_DESCRIBE, "describe function", "", CMP_COMMANDS);
    break;
  case G_UNDO: app_undo(a); break;
  case G_PRESENT:
    if (a->editing) editor_cmd(a, ET_FINISH, 0);
    present_enter(a, a->cur);
    break;
  case G_SCALE_UP: app_text_scale(a, 1.1); break;
  case G_SCALE_DOWN: app_text_scale(a, 1 / 1.1); break;
  case G_SCALE_0: app_text_scale(a, 0); break;
  case G_SCROLL_UP:
    if (a->help) help_scroll_by(a, a->screen_h * 0.8);
    else panel_cmd(a, PC_NEXT, arg);
    break;
  case G_SCROLL_DOWN:
    if (a->help) help_scroll_by(a, -a->screen_h * 0.8);
    else panel_cmd(a, PC_PREV, arg);
    break;
  default: break;
  }
}

/* ------------------------------------------------------------ the help */

static double help_total;           /* height of the whole list, px */

void
help_scroll_by(App *a, double dy)
{
  double h = a->screen_h - 2 * bar_h, maxs = help_total - h;
  a->help_scroll += dy;
  if (a->help_scroll > maxs) a->help_scroll = maxs;
  if (a->help_scroll < 0) a->help_scroll = 0;
}

/*
 * The pane on the right of the editor: a line of how to use it, then
 * every key, by the place it works in, and the commands that only M-x
 * reaches. Keys in c_accent, the command they run in c_text.
 */
void
help_draw(App *a, cairo_t *cr, double x, double y, double w, double h)
{
  static const struct { int ctx; const char *title; } sec[] = {
    { CX_ALL, "everywhere" }, { CX_CANVAS, "on the canvas" },
    { CX_TEXT, "typing in a text box" }, { CX_PANEL, "in the slides window" },
  };
  static const char *mouse[] = {
    "double click: a text box, or type into one",
    "drag: move - handles: resize - top handle: rotate",
    "wheel: zoom at the pointer - middle button: pan",
    "middle click in a text: paste the selection",
    "slides window: drag a slide to reorder",
  };
  double rh = ui_row_h, yy, kc = fmin(char_w * 18, w * 0.45), ix = x + 2 * pad;
  double iw = w - 3 * pad;
  char kb[256];

  fill_rect(cr, x, y, w, h, &c_bg);
  fill_rect(cr, x, y, lw, h, &c_grid);
  cairo_save(cr);
  cairo_rectangle(cr, x, y, w, h);
  cairo_clip(cr);
  yy = y + pad - a->help_scroll;
#define LINE_Y (yy - (bar_h - rh) / 2)
  draw_text(cr, "help", ix, LINE_Y, iw, 0, &c_accent);
  draw_text(cr, "F1 closes", ix + char_w * 6, LINE_Y, iw - char_w * 6, 0, &c_dim);
  yy += rh;
  draw_text(cr, "C-h k a key   C-h f a command   M-x any command", ix, LINE_Y,
            iw, 0, &c_dim);
  yy += rh * 1.5;
  for (size_t s = 0; s < sizeof sec / sizeof *sec; s++) {
    heading(cr, sec[s].title, ix, LINE_Y, iw);
    yy += rh;
    for (int i = 0; i < N_CMD; i++) {
      keys_for(cmds[i].name, sec[s].ctx, kb, sizeof kb);
      if (!*kb) continue;
      /* keys too long for their column get a line of their own */
      if (text_w(cr, kb) > kc - pad) {
        draw_text(cr, kb, ix, LINE_Y, iw, 0, &c_accent);
        yy += rh;
      } else
        draw_text(cr, kb, ix, LINE_Y, kc - pad, 0, &c_accent);
      draw_text(cr, cmds[i].name, ix + kc, LINE_Y, iw - kc, 0, &c_text);
      yy += rh;
    }
    yy += rh / 2;
  }
  heading(cr, "only by M-x", ix, LINE_Y, iw);
  yy += rh;
  for (int i = 0; i < N_CMD; i++) {
    keys_for(cmds[i].name, 0, kb, sizeof kb);
    if (*kb) continue;
    draw_text(cr, cmds[i].name, ix + kc, LINE_Y, iw - kc, 0, &c_text);
    yy += rh;
  }
  yy += rh / 2;
  heading(cr, "mouse", ix, LINE_Y, iw);
  yy += rh;
  for (size_t i = 0; i < sizeof mouse / sizeof *mouse; i++) {
    draw_text(cr, mouse[i], ix, LINE_Y, iw, 0, &c_text);
    yy += rh;
  }
#undef LINE_Y
  help_total = yy + a->help_scroll + pad - y;
  cairo_restore(cr);
  (void)h;
}
