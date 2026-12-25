# Veda

A minimal presentation tool for X11 — C, cairo, pango, librsvg,
jansson, XRandR. Black, white text, `#66ccff`, DejaVu Sans Mono and emacs keys,
like its siblings [nebu](https://github.com/haschka/nebu),
[pinsel](https://github.com/haschka/pinsel),
[xfiles](https://github.com/haschka/xfiles) and
[netglobe](https://github.com/haschka/global-network).

![Veda editing a slide](docs/screenshot.png)

Slides hold text, images, vector shapes and SVG at arbitrary positions, and
objects that keep their `id` across two slides **morph** from one to the next
— animated transitions, see below. Documents are JSON, saved atomically. The
interface is a handful of small windows (editor, slide list, tool palette) that
step aside while the show runs. MIT licensed.

## Morph transitions

Every object carries an id. When the **same id** appears on two consecutive
slides, the transition does not fade one into the other — it tweens it:
position, size, rotation, colour, fill, stroke width and text size animate over
0.6 s, while objects that merely appear or disappear cross-fade. The whole
morph is one interpolated draw per frame, so it is smooth at any resolution and
with images and SVG as well as shapes.

How you use it:

* select an object, press `C-c D` — it is copied to the next slide under
  the **same id** (a slide is added when there is none); move, resize, rotate or
  recolour it there;
* `C-c C-p` (or `<f5>`) and step with the right arrow — the difference animates;
* `dup` in the slide list copies a whole slide with its ids, which is the other
  way to set up a moving scene.

Objects that should *not* morph just get a fresh id (delete and redraw them,
or duplicate with `C-c d`, which re-ids).

## Principal properties

* **Resolution-independent geometry.** There are no hardcoded pixel values:
  the UI font is laid out at the screen resolution (`Xft.dpi`), and every bar,
  button, chip, gap and icon grid is derived from its line height. The same
  build is correct on a 96 dpi laptop and a 220 dpi panel.
* **SVG is first-class.** Inserted SVG stays vector (librsvg), keeps its
  `preserveAspectRatio` inside the box and never paints outside it — even when
  the file carries no width, height or viewBox.
* **Smart guides that talk.** Dragging snaps edges and centers to the slide,
  its center and the neighbours — a text snaps by its visible letters, not its
  invisible box — and prints yellow chips while it does: one chip per side with
  the exact gap to what faces it, one chip with `x, y` (or `w x h` while
  resizing).
* **Text anywhere.** Double click drops a text box onto the slide; it grows to
  what you type, keeps the slide's ink colour unless you give it its own, and
  supports right-to-left paragraphs. Selecting with the left button over the
  edited text takes the X11 **PRIMARY** selection (other programs can
  middle-click-paste it); a middle click in a text pastes whatever is PRIMARY.
* **Arabic, properly.** Pango shaping and bidi, per-paragraph RTL (`d`),
  alignment, a font panel that renders every family *in that family* so an
  Arabic font is recognisable before you pick it, and input through the system
  XIM/IBus source — with a keysym fallback when the input method gives nothing.
* **Presenter view on a real second screen.** XRandR monitors are named; the
  projection fills one, the presenter window on the other shows current slide,
  next slide, an elapsed clock and — when the talk got a length (`C-c l`) —
  that length counting down, yellow for the last minute, red once it is over.
  `m` and `p` switch which screen shows what, and the HUD always says. Entering
  the presentation re-reads the monitors, so plugging in the projector late is
  fine.
* **Master slide** (backgrounds, logos) edited over a ghost of the real slide;
  per-slide background colour; new documents are black slides with white ink —
  both settings, per slide and per object, nothing fixed.
* **One interface with its siblings.** The chrome is nebu's: DejaVu Sans Mono 8
  at `Xft.dpi`, black bars set apart by hairlines, white text, `#66ccff` for
  focus and selection. The keys are emacs's, with M-x, C-h k, C-h f and a help
  pane, as in pinsel.
* **Nothing flickers.** No window is painted directly: every window keeps a
  back buffer and only the finished picture reaches the screen in one blit —
  no flash on caret blink, no tear on a morph frame.
* **Headless friends.** `--render` writes any slide to PNG and `--pdf` writes
  the whole deck as one-page PDFs per slide (text and SVG stay vectors), both
  without a display and with honest exit codes; `--selftest` covers model,
  layout, RTL and geometry.

![Presenter view](docs/presenter.png)

## Build and run

```sh
./autogen.sh                     # first time: autoreconf -i -f
./configure && make              # -> ./veda
make check                       # ./veda --selftest
sudo make install

veda [file.veda]                 # -h, --help for usage
veda --render FILE [N] OUT.png   # slide N (1-based, default 1), headless; ends
                                 # 1 and says so when a picture cannot be read
veda --pdf FILE [OUTDIR]         # every slide as its own one-page PDF
                                 # slide-01.pdf, slide-02.pdf ... in OUTDIR
                                 # (the current one); text and SVG stay vectors
```

Needs a C compiler, `pkg-config` and the development packages `x11`, `xext`,
`xrandr`, `cairo`, `pangocairo`, `librsvg-2.0`, `jansson`, `gdk-pixbuf-2.0`.

### Gentoo

`gentoo/app-office/veda/` carries a live ebuild (`veda-9999.ebuild`, builds
the default branch straight from GitHub — push this repository there first).
To install it into a local repository, `/var/db/repos/local` below:

```sh
sudo mkdir -p /etc/portage/repos.conf
sudo eselect repository create local         # app-eselect/eselect-repository
sudo mkdir -p /var/db/repos/local/app-office
sudo cp -r gentoo/app-office/veda /var/db/repos/local/app-office/

sudo mkdir -p /etc/portage/package.accept_keywords
echo 'app-office/veda **' | sudo tee /etc/portage/package.accept_keywords/veda
sudo emerge -av app-office/veda
```

The `**` line is needed because a live ebuild carries no KEYWORDS;
run `sudo ebuild /var/db/repos/local/app-office/veda/veda-9999.ebuild
manifest` first if your repository does not use thin manifests. The ebuild
pulls in `dev-vcs/git`, autoconf/automake and every library listed above by
itself.

## The interface

veda shares its interface with nebu, pinsel, xfiles and netglobe: black, white
text, `#66ccff`, the font DejaVu Sans Mono 8 at the resolution of `Xft.dpi`,
every length derived from the font's line, and emacs keys with M-x. Each window
has a **top bar**: the `veda` chip, the document, ` *` while it has unsaved
changes, the slide and, on the right, the tool and the zoom. Its rule is
`#66ccff` while the window has the keyboard and white when it has not, as fvwm
draws a border and emacs a mode line. Each window also has a **bottom bar**,
which is the echo area and the minibuffer. It shows the state (`edit`, `text`,
`master`), messages and the selection's font and `x,y wxh rot`. Every prompt
opens there, with completion of commands and file names listed above it.

There are four windows. The **editor** shows the slide centred and fitted, and
F1 opens the help pane on its right. The **slide list** has the buttons `add`
`del` `dup` `up` `down` `master` `show` and a card per slide: a click selects
and a drag reorders. The floating **tool palette** has neon vector icons and no
keyboard of its own; pointing at a button names its command and keys. The
**font / colour panels** open over the canvas (`f`, `c`); C-g closes them. The
colour panel rings the colours already in the document and takes an exact hex
value, and the font panel filters while you type. Each window carries a neon
window icon, a slide on a stand.

## Keys

The keys are emacs's. Meta is Alt or Super. Prefix keys wait in the bottom bar
(`C-x-`). **M-x** runs any command by name, `C-h k` tells what a key does,
`C-h f` what a command does, and **F1** (or `C-h b`) lists every key in the
help pane. That list is made from the keymap itself, so it is complete. The
tables below are the main ones.

| everywhere (editor, slide list) | command |
|---|---|
| `M-x` | execute-extended-command |
| `C-g`, `ESC` | keyboard-quit: a prefix, the help, the text being typed, the region, the selection |
| `C-x C-f` / `C-x C-s` / `C-x C-w` | find-file / save-buffer / write-file (file names complete with TAB) |
| `C-c C-n` | new-presentation (asks again when unsaved) |
| `C-x C-c` | quit (asks again when unsaved) |
| `<f1>`, `C-h b`, `C-h ?` / `C-h k` / `C-h f` | help pane / describe-key / describe-function |
| `C-s` / `C-r` | isearch-forward / isearch-backward: the text of every slide, as you type |
| `C-/`, `C-_`, `C-x u`, `C-z` | undo (64 snapshots) |
| `C-c C-p`, `<f5>` | present from the current slide |
| `M-n` `M-p`, `C-x ]` `C-x [`, `<next>` `<prior>` | next / previous slide |
| `M-<` `M->` | first / last slide |
| `C-v` `M-v` | scroll the help pane, else next / previous slide |
| `C-c n` / `C-c C-d` / `C-c C-k` | new-slide / duplicate-slide (ids kept: it morphs) / delete-slide |
| `M-<up>` `M-<down>`, `C-c <up>` `C-c <down>` | move the slide up / down |
| `C-c m` | toggle-master |
| `C-c l` | set-talk-length (minutes or `m:s`; the presenter counts it down) |
| `C-x C-=` `C-x C--` `C-x C-0` | the interface bigger, smaller, its own size |

| on the canvas | command |
|---|---|
| `v` `t` `r` `q` `e` `l` `a` | tool: select, text, rectangle, rounded rectangle, ellipse, line, arrow (triangle and star: palette or M-x) |
| `i`, `C-c i` / `s`, `C-c s` | insert an image / an SVG: a path relative to the document works |
| `f`, `C-c f` / `c`, `C-c c` | font panel / colour panel |
| `d` / `g` | toggle right-to-left / flip a line's diagonal |
| `RET` | type into the selected text box |
| `TAB` `<backtab>` | next / previous object |
| `C-f` `C-b` `C-n` `C-p`, arrows | nudge 1 unit; `M-f` `M-b`, `S-`arrows: 10 |
| `C-d`, `<delete>`, `DEL` | delete the object |
| `C-w` / `M-w` / `C-y` | cut / copy / paste the object (at the centre) |
| `C-c d` / `C-c D` | duplicate (a new id) / copy to the next slide with the same id: it morphs |
| `]` `[` / `+` `-` | forward / backward in the stack; the text size ±15% |
| `C-c C-l` `C-c C-e` `C-c C-r` | align the text left, centred, right (also while typing) |
| `C-c C-f` / `C-c C-t` | fill on/off / the outline width |
| `m`, `C-l` | fit the slide to the window, or the free view |

| typing in a text box | command |
|---|---|
| `C-f` `C-b` `C-n` `C-p`, arrows / `M-f` `M-b` | a character, a line / a word |
| `C-a` `C-e`, `<home>` `<end>` / `M-<` `M->` | the line's start, end / the text's start, end |
| `C-d` `DEL` / `M-d` `M-DEL` / `C-k` | delete a character / kill a word / kill to the end of the line |
| `C-SPC`, `C-@`, `S-`motion / `C-x h` | set the mark / the whole text is the region |
| `C-w` / `M-w` / `C-y` | kill the region / copy it / yank (PRIMARY when nothing was killed) |
| `M-y` | right after `C-y`: yank the next older kill instead (the kill ring keeps 16) |
| `RET`, `C-j` | newline |
| `C-g`, `ESC` | drop the region, then finish typing |

| slide list | command |
|---|---|
| `C-n` `C-p`, `<down>` `<up>` | next / previous slide |
| `RET` | present |
| `n` / `d` / `m` | new slide / duplicate slide / toggle master |
| `C-d`, `<delete>`, `DEL` | delete the slide |

| presenting | action |
|---|---|
| `<right>` `<down>` `<next>` `RET` `SPC`, `C-n` `C-f`, click | next slide |
| `<left>` `<up>` `<prior>` `DEL`, `C-p` `C-b`, right click | previous slide |
| `b` `r` | black the projection, reset the clocks |
| `m` `p` | switch the screens (swap with exactly two) |
| `ESC`, `q`, `C-g`, the exit corner | leave the presentation |

| minibuffer | |
|---|---|
| `TAB` / `C-n` `C-p` | complete / choose a candidate |
| `RET` / `C-g` | accept / cancel |
| `C-a` `C-e` `C-f` `C-b` `M-f` `M-b` `C-d` `DEL` `M-DEL` `C-k` `C-y` `M-y` | edit, as in emacs; `C-u` clears, `~` is home |

**Searching.** `C-s` opens the minibuffer as `i-search`: every letter typed jumps
to the next slide whose text holds the string, and shows the match as the
region of that text box. `C-s` / `C-r` again go to the next / previous match;
at the last one the label says `failing`, and one more `C-s` starts over at the
first slide (`wrapped`). Lower case matches both cases. `RET` stays at the match,
typing into the box with the caret after it; `C-g` goes back to where the search
began; any other key ends the search where it is and then does what it does.
`C-s C-s` searches for the previous string again.

**The kill ring** holds the last 16 kills of text (`C-k`, `C-w`, `M-w`, `M-d`,
`M-DEL`, in text boxes and in the minibuffer). Kills in a row join into one, as
in emacs, so `C-k C-k` yanks back as one piece; `M-y` right after `C-y` swaps
the yanked text for the next older kill, round the ring. Cut and copied objects
(`C-w` / `M-w` on the canvas) are kept apart from it.

## Mouse

Drag moves, the 8 handles resize, the handle on the stalk rotates. A drag with a
shape tool draws it, a click makes a box a quarter of the slide and returns to
the select tool. Double click edits text inline, right click selects without
moving. While editing, a left drag inside that text selects a range — veda then
owns the X11 PRIMARY selection and other programs (xterm-like ones) can
middle-click-paste it; middle-clicking in a veda text pastes whatever is PRIMARY
at the caret. The wheel zooms at the pointer (`Ctrl` fine), a wheel outside the
slide pans, a middle button drag pans (a middle click pastes, as just said); the
palette's `fit` switches between filling the window and that free view, keeping
the scale you are on. The wheel over the help pane scrolls it.

## File format

Saved atomically; relative `path`s resolve next to the document, which is also
where an inserted image or SVG is looked for when it is typed in relative — the
object stores what you typed, so moving a whole folder keeps it working. The
optional `"duration"` (seconds) is the talk length from `C-c l`. An image is
stretched into its box; an SVG keeps its proportions inside it and never paints
outside it.

```json
{ "veda": 1, "w": 1280.0, "h": 720.0,
  "master": { "id": "…", "bg": [1,1,1], "objs": [] },
  "slides": [ { "id": "…", "bg": [1,1,1], "objs": [
    { "id": "0d0f…", "type": "text", "x": 120.0, "y": 90.0, "w": 700.0, "h": 120.0, "rot": 0.0,
      "text": "مرحبا", "font": "Noto Sans Arabic 48", "align": "right", "rtl": 1,
      "color": [1.0,1.0,1.0,1.0] },
    { "id": "b7c1…", "type": "shape", "shape": "arrow", "x": 200.0, "y": 320.0, "w": 300.0, "h": 80.0,
      "line_up": 1, "color": [0.4,0.8,1.0,1.0], "fill": [0.2,0.2,0.6,1.0], "stroke": 3.0 },
    { "id": "9a3e…", "type": "svg", "path": "tests/badge.svg", "x": 820.0, "y": 400.0, "w": 200.0, "h": 200.0 } ] } ] }
```

## Arabic

Select a text, press `f` and pick a family that has the glyphs — the panel
shows every one of them in its own face, so an Arabic family is recognisable as
Arabic before it is chosen. Press `d` for a right-to-left paragraph and
`C-c C-r` to align it right. Typing follows the system input source
(XIM / IBus); shaping and bidi are pango's. While a text has the caret every
plain key is text: only keys with Control or Meta are commands.

## License

MIT — see [LICENSE](LICENSE).
