# sentex

`sentex` is a small fullscreen plaintext slide presenter inspired by
[suckless sent](https://tools.suckless.org/sent/). Support for LaTeX math rendering, bold and italic text, and PNG images.

### Build requirements

- A C99 compiler (`cc`, `gcc`, or `clang`).
- `make`.
- Xlib headers and library (`libX11`).
- libpng headers and library (`libpng`).

The Makefile links directly against `libX11`, `libpng`, and `libm`; `pkg-config`
is not required.

### Runtime requirements

- An X11 display server. On a Wayland desktop, XWayland must be available.
- X11 core fonts. `sentex` requests a scalable core font and falls back to
  `fixed` if the requested font is unavailable. Bold and italic require
  corresponding X11 core font faces; italic can fall back to oblique, and
  missing styles fall back to regular text with a warning. No new library
  is needed.
- A TeX Live installation providing `latex` and the packages `fix-cm`,
  `amsmath`, `amssymb`, and `mathtools`.
- `dvipng`, to convert the generated DVI files into PNG images.

The compiler, headers, `make`, and X11/libpng development packages are needed
only to build. `latex`, `dvipng`, an X11 display, and X11 fonts are needed at
runtime.

## Installation

### Debian / Ubuntu

```sh
sudo apt update
sudo apt install build-essential libx11-dev libpng-dev \
    texlive-latex-base texlive-latex-recommended dvipng xfonts-base
```

### Fedora

```sh
sudo dnf install gcc make libX11-devel libpng-devel \
    texlive texlive-dvipng xorg-x11-fonts-misc
```

### Arch Linux

```sh
sudo pacman -S --needed base-devel libx11 libpng \
    texlive-bin texlive-basic texlive-latex \
    texlive-latexrecommended xorg-fonts-misc
```

## Run

Present a file:

```sh
./sentex example
```

## Slide syntax

- Each paragraph is one slide. Separate slides with one or more blank lines.
- Each non-empty line within a paragraph is a line on that slide.
- Lines beginning with `#` are comments and are not displayed.
- Inline mathematics is enclosed in single dollar signs: `$...$`.
- Display mathematics begins and ends with a line containing only `$$`.
- Display-math blocks can span multiple lines. Standard LaTeX math
  environments such as `aligned`, `gathered`, `cases`, and `matrix` can be used
  inside them.
- Use `*italic*`, `**bold**`, and `***bold italic***` on a single line.
- A line beginning with `@` loads a PNG image.
- Escape a literal dollar sign, asterisk, at sign, or backslash as `\$`,
  `\*`, `\@`, or `\\`, respectively.
