# Veda

A minimal presentation tool for X11 — C, cairo, pango, librsvg,
jansson, XRandR. Black background, cyan accent, monospaced read-outs, in the
spirit of [nebu](https://github.com/haschka/nebu).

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

* select an object, press `Ctrl+Shift+D` — it is copied to the next slide under
  the **same id** (a slide is added when there is none); move, resize, rotate or
  recolour it there;
* `Ctrl+P` and step with the right arrow — the difference animates;
* `dup` in the slide list copies a whole slide with its ids, which is the other
  way to set up a moving scene.

Objects that should *not* morph just get a fresh id (delete and redraw them,
or duplicate with plain `Ctrl+D`, which re-ids).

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
  next slide, an elapsed clock and — when the talk got a length (`Ctrl+I`) —
  that length counting down, yellow for the last minute, red once it is over.
  `m` and `p` switch which screen shows what, and the HUD always says. Entering
  the presentation re-reads the monitors, so plugging in the projector late is
  fine.
* **Master slide** (backgrounds, logos) edited over a ghost of the real slide;
  per-slide background colour; new documents are black slides with white ink —
  both settings, per slide and per object, nothing fixed.
* **nebu's read-out font.** Status bars, prompts, indicator chips and the
  presenter rows are set in nebu's DejaVu Sans Mono, so numbers do not jitter
  when they change; buttons and labels stay proportional.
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

## Windows

Four windows, each with its own bar: the **editor** (slide centered and
fitted, a `MASTER` chip while the master is edited, the message left in the
status bar and the font and `x y w h rot` of the selection right), the
**slide list** (toolbar `+ add` `- del` `dup` `<` `>` `master` `show`, a card
per slide, click selects, drag reorders), the floating **tool palette** (neon
vector icons, no keyboard of its own, `fit` toggles fill-window/free-view) and
the **font / colour panels** that open over the canvas (`f`, `c`). The palette's
buttons toggle master mode, insert image/SVG, black the projection, help and
present; the colour panel rings the colours already in the document and takes
an exact hex value; the font panel filters while you type.

## Keys

| global (editor, slide list) | action |
|---|---|
| `Ctrl+S` / `Ctrl+Shift+S` | save / save as (prompt) |
| `Ctrl+O` / `Ctrl+N` | open (prompt) / new document |
| `Ctrl+P` / `Ctrl+Z` | present the current slide / undo (64 snapshots) |
| `Ctrl+I` | the talk's length (minutes or `m:s`; the presenter counts it down) |
| `Ctrl+Q` `Ctrl+W` | quit, asking again when unsaved |
| `?` or `Ctrl+/` | help over the slide: `?` for the other page, any key closes |

| editor | action |
|---|---|
| `Esc` | deselect, or commit the text being edited |
| `Delete` `Backspace` / `Tab` | delete the selection / cycle it (`Shift` back) |
| arrows, `Shift`+arrows / `+` `-` | nudge 1 / 10 units / selected text ±15% |
| `[` `]` | a step back / forward in the stack |
| `v` `t` `r` `q` `e` `l` `a` | select, text, rect, rounded rect, ellipse, line, arrow |
| `i` / `s` | insert an image / an SVG: a path relative to the document works (an `.svg` named at `i` is still inserted as an SVG) |
| `f` `c` `d` `g` | font panel, color panel, toggle RTL, flip a line's diagonal |
| `Ctrl+L` `Ctrl+E` `Ctrl+R` | align the text left, centered, right (also while typing) |
| `Ctrl+F` / `Ctrl+T` | fill on, off / the outline width (prompt) |
| `m` | fit the slide to the window |
| `Ctrl+C` `X` `V` | copy, cut, paste (at the center) |
| `Ctrl+D` / `Ctrl+Shift+D` | duplicate on this slide / morph copy to the next |
| typing | edits a selected text (`Enter` newline, `Esc` done) |

| slide list | action |
|---|---|
| `Up` `Down`, `PgUp` `PgDn` | pick a slide (±1, ±3), `Enter` presents |
| `Delete` / `Ctrl+D` `n` | delete the slide / duplicate / add a slide |
| `m` / `Esc` | edit the master / drop a thumbnail drag |

| presenting | action |
|---|---|
| `Right` `Down` `PgDn` `Enter` `Space`, click | next slide |
| `Left` `Up` `PgUp`, right click | previous slide |
| `b` `r` | black the projection, reset the clocks |
| `m` `p` | switch the screens (swap with exactly two) |
| `Esc`, `q`, the EXIT corner | leave the presentation |

## Mouse

Drag moves, the 8 handles resize, the handle on the stalk rotates. A drag with a
shape tool draws it, a click makes a box a quarter of the slide and returns to
`SEL`. Double click edits text inline, right click selects without moving. While
editing, a left drag inside that text selects a range — veda then owns the X11
PRIMARY selection and other programs (xterm-like ones) can middle-click-paste
it; middle-clicking in a veda text pastes whatever is PRIMARY at the caret. The
wheel zooms at the pointer (`Ctrl` fine), a wheel outside the slide pans, a
middle button drag pans (a middle click pastes, as just said); the palette's
`fit` switches between filling the window and that free view, keeping the scale
you are on. Prompts sit in the bottom bar: `Enter` accepts, `Esc` cancels,
`Ctrl+U` clears, `~` is your home directory.

## File format

Saved atomically; relative `path`s resolve next to the document, which is also
where an inserted image or SVG is looked for when it is typed in relative — the
object stores what you typed, so moving a whole folder keeps it working. The
optional `"duration"` (seconds) is the talk length from `Ctrl+I`. An image is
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
`Ctrl+R` to align it right. Typing follows the system input source
(XIM / IBus); shaping and bidi are pango's. While a text has the caret only
`Ctrl+S`, `Ctrl+Q` and `Ctrl+W` are taken from the keyboard, so `?` lands in
the text rather than on the help screen.

## License

MIT — see [LICENSE](LICENSE).
