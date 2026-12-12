#ifdef __OpenBSD__
#define _BSD_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include <sys/types.h>
#include <sys/wait.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <png.h>

#include <err.h>
#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BASE_FONT_PX 48
#define MARGIN       72
#define BG_R         255
#define BG_G         255
#define BG_B         255
#define FG_R         0
#define FG_G         0
#define FG_B         0

struct bitmap {
	unsigned char *rgba;
	int w, h;
};

enum style {
	NORMAL = 0, ITALIC = 1, BOLD = 2, BOLD_ITALIC = 3, NSTYLES
};

enum kind {
	TEXT, MATH, IMAGE
};

struct segment {
	enum kind kind;
	enum style style;
	char *text;
	struct bitmap image;
};

struct line {
	struct segment *segments;
	size_t nsegments;
};

struct slide {
	struct line *lines;
	size_t nlines;
};

struct deck {
	struct slide *slides;
	size_t nslides;
};

struct buffer {
	char *data;
	size_t len, cap;
};

struct fonts {
	XFontSet set[NSTYLES];
	int height, ascent;
};

struct metrics {
	int width, height;
};

static Display *dpy;
static int screen;
static Window win;
static Atom wm_delete_window;
static GC gc;
static int win_w, win_h;
static struct deck deck;
static size_t current_slide;
static char tempdir[] = "/tmp/sentex.XXXXXX";
static unsigned int formula_count;

static void *	xreallocarray(void *, size_t, size_t);
static char *	xstrndup(const char *, size_t);
static void	buf_addn(struct buffer *, const char *, size_t);
static void	buf_add(struct buffer *, const char *);
static void	buf_reset(struct buffer *);
static int	run_program(char *const [], const char *);
static struct bitmap	load_png(const char *);
static struct bitmap	render_math(const char *, int);
static struct slide *	add_slide(struct deck *);
static struct line *	add_line(struct slide *);
static void	add_text(struct line *, const char *, size_t, enum style);
static void	add_math(struct line *, const char *, int);
static void	parse_inline(struct line *, const char *);
static int	is_blank(const char *);
static int	is_math_delimiter(const char *);
static void	parse_stream(FILE *, struct deck *, const char *);
static void	open_fonts(struct fonts *, int);
static void	close_fonts(struct fonts *);
static int	text_width(XFontSet, const char *);
static int	scaled_dimension(int, int, int);
static struct metrics	measure_slide(const struct slide *, const struct fonts *,
	    int, int);
static unsigned long	rgb_pixel(unsigned char, unsigned char, unsigned char);
static void	draw_bitmap(const struct bitmap *, int, int, int, int);
static void	draw_current(void);
static void	set_fullscreen(Window);
static void	free_deck(void);
static void	quit(void);
static void	handle_key(XKeyEvent *);
static void	usage(void);

/* Allocate an array without allowing the size multiplication to overflow. */
static void *
xreallocarray(void *ptr, size_t nmemb, size_t size)
{
	void *newptr;

	if (size != 0 && nmemb > SIZE_MAX / size)
		errx(1, "sentex: allocation size overflow");
	newptr = realloc(ptr, nmemb * size);
	if (newptr == NULL)
		err(1, "realloc");
	return newptr;
}

/* Duplicate a bounded string and append a terminating NUL byte. */
static char *
xstrndup(const char *str, size_t len)
{
	char *copy;

	if (len == SIZE_MAX)
		errx(1, "sentex: string size overflow");
	copy = malloc(len + 1);
	if (copy == NULL)
		err(1, "malloc");
	memcpy(copy, str, len);
	copy[len] = '\0';
	return copy;
}

/* Append bytes to a dynamically sized string buffer. */
static void
buf_addn(struct buffer *buf, const char *str, size_t len)
{
	size_t cap, need;

	if (buf->len == SIZE_MAX || len > SIZE_MAX - buf->len - 1)
		errx(1, "sentex: buffer size overflow");
	need = buf->len + len + 1;
	if (need > buf->cap) {
		cap = buf->cap ? buf->cap : 128;
		while (cap < need) {
			if (cap > SIZE_MAX / 2) {
				cap = need;
				break;
			}
			cap *= 2;
		}
		buf->data = xreallocarray(buf->data, cap, sizeof(*buf->data));
		buf->cap = cap;
	}
	memcpy(buf->data + buf->len, str, len);
	buf->len += len;
	buf->data[buf->len] = '\0';
}

/* Append a NUL-terminated string to a buffer. */
static void
buf_add(struct buffer *buf, const char *str)
{
	buf_addn(buf, str, strlen(str));
}

/* Reset a buffer while retaining its allocated storage. */
static void
buf_reset(struct buffer *buf)
{
	buf->len = 0;
	if (buf->data != NULL)
		buf->data[0] = '\0';
}

/* Run a program without invoking a shell and wait for its exit status. */
static int
run_program(char *const argv[], const char *cwd)
{
	pid_t pid;
	int status;

	pid = fork();
	if (pid == -1)
		err(1, "fork");
	if (pid == 0) {
		int fd;

		fd = open("/dev/null", O_WRONLY);
		if (fd == -1 || dup2(fd, STDOUT_FILENO) == -1)
			_exit(126);
		if (fd != STDOUT_FILENO)
			(void)close(fd);
		if (cwd != NULL && chdir(cwd) == -1)
			_exit(126);
		execvp(argv[0], argv);
		_exit(127);
	}
	while (waitpid(pid, &status, 0) == -1) {
		if (errno != EINTR)
			err(1, "waitpid");
	}
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	if (WIFSIGNALED(status))
		return 128 + WTERMSIG(status);
	return 1;
}

/* Decode a PNG into an RGBA bitmap. */
static struct bitmap
load_png(const char *path)
{
	png_image image;
	struct bitmap out;
	size_t size;

	memset(&image, 0, sizeof(image));
	memset(&out, 0, sizeof(out));
	image.version = PNG_IMAGE_VERSION;
	if (!png_image_begin_read_from_file(&image, path))
		errx(1, "sentex: cannot read PNG %s: %s",
		    path, image.message);
	if (image.width == 0 || image.height == 0 ||
	    image.width > INT_MAX || image.height > INT_MAX ||
	    image.width > SIZE_MAX / image.height / 4)
		errx(1, "sentex: invalid PNG dimensions in %s", path);
	image.format = PNG_FORMAT_RGBA;
	size = PNG_IMAGE_SIZE(image);
	out.w = (int)image.width;
	out.h = (int)image.height;
	out.rgba = malloc(size);
	if (out.rgba == NULL)
		err(1, "malloc");
	if (!png_image_finish_read(&image, NULL, out.rgba, 0, NULL)) {
		free(out.rgba);
		png_image_free(&image);
		errx(1, "sentex: cannot decode PNG %s: %s", path,
		    image.message);
	}
	png_image_free(&image);
	return out;
}

/* Typeset one LaTeX expression and rasterise it with dvipng. */
static struct bitmap
render_math(const char *source, int display)
{
	char texname[64], dviname[64], pngname[64];
	char texpath[512], dvipath[512], pngpath[512];
	char fg[128];
	FILE *fp;
	struct bitmap image;
	int n, rc;

	if (formula_count == UINT_MAX)
		errx(1, "sentex: too many formulas");
	++formula_count;
	n = snprintf(texname, sizeof(texname), "formula%04u.tex", formula_count);
	if (n < 0 || (size_t)n >= sizeof(texname))
		errx(1, "sentex: formula filename is too long");
	n = snprintf(dviname, sizeof(dviname), "formula%04u.dvi", formula_count);
	if (n < 0 || (size_t)n >= sizeof(dviname))
		errx(1, "sentex: formula filename is too long");
	n = snprintf(pngname, sizeof(pngname), "formula%04u.png", formula_count);
	if (n < 0 || (size_t)n >= sizeof(pngname))
		errx(1, "sentex: formula filename is too long");
	n = snprintf(texpath, sizeof(texpath), "%s/%s", tempdir, texname);
	if (n < 0 || (size_t)n >= sizeof(texpath))
		errx(1, "sentex: temporary path is too long");
	n = snprintf(dvipath, sizeof(dvipath), "%s/%s", tempdir, dviname);
	if (n < 0 || (size_t)n >= sizeof(dvipath))
		errx(1, "sentex: temporary path is too long");
	n = snprintf(pngpath, sizeof(pngpath), "%s/%s", tempdir, pngname);
	if (n < 0 || (size_t)n >= sizeof(pngpath))
		errx(1, "sentex: temporary path is too long");
	/* dvipng expects the colour model and all components as one argument. */
	n = snprintf(fg, sizeof(fg), "rgb %.6f %.6f %.6f",
	    (double)FG_R / 255.0, (double)FG_G / 255.0,
	    (double)FG_B / 255.0);
	if (n < 0 || (size_t)n >= sizeof(fg))
		errx(1, "sentex: invalid formula foreground colour");

	fp = fopen(texpath, "w");
	if (fp == NULL)
		err(1, "sentex: cannot create %s", texpath);
	if (fputs("\\documentclass{article}\n"
	    "\\usepackage{fix-cm}\n"
	    "\\usepackage{amsmath,amssymb,mathtools}\n"
	    "\\pagestyle{empty}\n"
	    "\\setlength{\\parindent}{0pt}\n"
	    "\\begin{document}\n"
	    "\\fontsize{24}{29}\\selectfont\n", fp) == EOF ||
	    fputs(display ? "\\[\\displaystyle\n" : "\\(\\textstyle\n", fp) == EOF ||
	    fputs(source, fp) == EOF ||
	    fputs(display ? "\n\\]\n\\end{document}\n" :
	    "\n\\)\n\\end{document}\n", fp) == EOF)
		err(1, "sentex: failed writing %s", texpath);
	if (fclose(fp) == EOF)
		err(1, "sentex: failed writing %s", texpath);

	{
		char *args[] = {
			"latex", "-no-shell-escape", "-interaction=batchmode",
			"-file-line-error", "-halt-on-error", texname, NULL
		};

		rc = run_program(args, tempdir);
	}
	if (rc != 0)
		errx(1, "sentex: LaTeX failed for formula %u; see %s/formula%04u.log",
		    formula_count, tempdir, formula_count);

	{
		char *args[] = {
			"dvipng", "-q", "-D", "144", "-T", "tight", "-fg", fg,
			"-bg", "Transparent", "-o", pngname, dviname, NULL
		};

		rc = run_program(args, tempdir);
	}
	if (rc != 0)
		errx(1, "sentex: dvipng failed for formula %u", formula_count);

	image = load_png(pngpath);
	(void)unlink(texpath);
	(void)unlink(dvipath);
	(void)unlink(pngpath);
	{
		char path[512];

		n = snprintf(path, sizeof(path), "%s/formula%04u.log",
		    tempdir, formula_count);
		if (n >= 0 && (size_t)n < sizeof(path))
			(void)unlink(path);
		n = snprintf(path, sizeof(path), "%s/formula%04u.aux",
		    tempdir, formula_count);
		if (n >= 0 && (size_t)n < sizeof(path))
			(void)unlink(path);
	}
	return image;
}

/* Append an empty slide to a presentation deck. */
static struct slide *
add_slide(struct deck *d)
{
	if (d->nslides == SIZE_MAX)
		errx(1, "sentex: too many slides");
	d->slides = xreallocarray(d->slides, d->nslides + 1,
	    sizeof(*d->slides));
	memset(&d->slides[d->nslides], 0, sizeof(*d->slides));
	return &d->slides[d->nslides++];
}

/* Append an empty line to a slide. */
static struct line *
add_line(struct slide *s)
{
	if (s->nlines == SIZE_MAX)
		errx(1, "sentex: too many lines on a slide");
	s->lines = xreallocarray(s->lines, s->nlines + 1,
	    sizeof(*s->lines));
	memset(&s->lines[s->nlines], 0, sizeof(*s->lines));
	return &s->lines[s->nlines++];
}

/* Append a text segment to a line. */
static void
add_text(struct line *l, const char *s, size_t n, enum style style)
{
	struct segment seg;

	if (n == 0)
		return;
	if (l->nsegments == SIZE_MAX)
		errx(1, "sentex: too many segments on a line");
	memset(&seg, 0, sizeof(seg));
	seg.kind = TEXT;
	seg.style = style;
	seg.text = xstrndup(s, n);
	l->segments = xreallocarray(l->segments, l->nsegments + 1,
	    sizeof(*l->segments));
	l->segments[l->nsegments++] = seg;
}

/* Typeset and append a mathematical segment to a line. */
static void
add_math(struct line *l, const char *s, int display)
{
	struct segment seg;

	if (l->nsegments == SIZE_MAX)
		errx(1, "sentex: too many segments on a line");
	memset(&seg, 0, sizeof(seg));
	seg.kind = MATH;
	seg.image = render_math(s, display);
	l->segments = xreallocarray(l->segments, l->nsegments + 1,
	    sizeof(*l->segments));
	l->segments[l->nsegments++] = seg;
}

/* Find a matching dollar, ignoring escaped characters. */
static const char *
math_end(const char *p)
{
	for (++p; *p; ++p) {
		if (*p == '\\' && p[1])
			++p;
		else if (*p == '$')
			return p;
	}
	return NULL;
}

/* Find a matching run of stars, without inspecting LaTeX contents. */
static const char *
style_end(const char *p, size_t n)
{
	const char *end;
	size_t len;

	for (; *p; ++p) {
		if (*p == '\\' && p[1])
			++p;
		else if (*p == '$' && (end = math_end(p)) != NULL &&
		    end > p + 1)
			p = end;
		else if (*p == '*') {
			len = strspn(p, "*");
			if (len == n)
				return p;
			p += len - 1;
		}
	}
	return NULL;
}

/* Split a source line into styled text and inline mathematics. */
static void
parse_inline(struct line *line, const char *s)
{
	struct buffer text = {0};
	const char *p, *end, *close = NULL;
	enum style style = NORMAL;
	size_t n, marker = 0;
	char *formula;

	for (p = s; *p;) {
		if (p == close) {
			add_text(line, text.data, text.len, style);
			buf_reset(&text);
			p += marker;
			close = NULL;
			style = NORMAL;
			continue;
		}
		if (*p == '\\' && (p[1] == '$' || p[1] == '*' ||
		    p[1] == '\\' || p[1] == '@')) {
			buf_addn(&text, p + 1, 1);
			p += 2;
			continue;
		}
		if (*p == '$' && (end = math_end(p)) != NULL &&
		    end > p + 1) {
			add_text(line, text.data, text.len, style);
			buf_reset(&text);
			formula = xstrndup(p + 1, (size_t)(end - p - 1));
			add_math(line, formula, 0);
			free(formula);
			p = end + 1;
			continue;
		}
		if (*p == '*') {
			n = strspn(p, "*");
			if (close == NULL && n <= 3 &&
			    (end = style_end(p + n, n)) != NULL) {
				add_text(line, text.data, text.len, style);
				buf_reset(&text);
				style = (enum style)n;
				marker = n;
				close = end;
				p += n;
				continue;
			}
			buf_addn(&text, p, n);
			p += n;
			continue;
		}
		buf_addn(&text, p++, 1);
	}
	add_text(line, text.data, text.len, style);
	free(text.data);
}

/* Load an image relative to the presentation file, or the working directory. */
static void
add_image(struct line *line, const char *name, const char *source)
{
	struct buffer path = {0};
	struct segment seg = {0};
	const char *slash;

	if (*name == '\0')
		errx(1, "empty image path");
	if (*name != '/' && source != NULL &&
	    (slash = strrchr(source, '/')) != NULL)
		buf_addn(&path, source, (size_t)(slash - source) + 1);
	buf_add(&path, name);
	seg.kind = IMAGE;
	seg.image = load_png(path.data);
	free(path.data);
	line->segments = xreallocarray(NULL, 1, sizeof(*line->segments));
	line->segments[0] = seg;
	line->nsegments = 1;
}

/* Return nonzero when a source line contains only whitespace. */
static int
is_blank(const char *s)
{
	while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
		++s;
	return *s == '\0';
}

/* Recognise a line containing only the display-math delimiter. */
static int
is_math_delimiter(const char *s)
{
	while (*s == ' ' || *s == '\t' || *s == '\r')
		++s;
	if (s[0] != '$' || s[1] != '$')
		return 0;
	s += 2;
	while (*s == ' ' || *s == '\t' || *s == '\r')
		++s;
	return *s == '\0';
}

/* Read the plaintext slide format and typeset all mathematical segments. */
static void
parse_stream(FILE *fp, struct deck *d, const char *source)
{
	char *raw = NULL;
	size_t cap = 0;
	ssize_t n;
	struct slide *slide = add_slide(d);
	int in_math = 0;
	struct buffer math = {0};

	while ((n = getline(&raw, &cap, fp)) != -1) {
		while (n > 0 && (raw[n - 1] == '\n' || raw[n - 1] == '\r'))
			raw[--n] = '\0';

		if (in_math) {
			if (is_math_delimiter(raw)) {
				struct line *line = add_line(slide);
				add_math(line, math.data ? math.data : "", 1);
				buf_reset(&math);
				in_math = 0;
			} else {
				if (math.len)
					buf_add(&math, "\n");
				buf_add(&math, raw);
			}
			continue;
		}

		if (is_math_delimiter(raw)) {
			in_math = 1;
			buf_reset(&math);
			continue;
		}
		if (is_blank(raw)) {
			if (slide->nlines)
				slide = add_slide(d);
			continue;
		}
		if (raw[0] == '#')
			continue;
		if (raw[0] == '\\' && raw[1] == '#')
			memmove(raw, raw + 1, (size_t)n);

		if (raw[0] == '@')
			add_image(add_line(slide), raw + 1, source);
		else
			parse_inline(add_line(slide), raw);
	}
	if (ferror(fp))
		err(1, "sentex: reading presentation");
	free(raw);
	free(math.data);
	if (in_math)
		errx(1, "sentex: unterminated display-math block (missing closing $$)");
	if (d->nslides && d->slides[d->nslides - 1].nlines == 0)
		--d->nslides;
	if (!d->nslides)
		errx(1, "sentex: presentation contains no slides");
}

/* Request one X core font set with a particular weight and slant. */
static XFontSet
open_fontset(int pixels, const char *family, const char *weight,
    const char *slant)
{
	char pattern[160];
	char **missing = NULL, *def = NULL;
	int nmissing = 0, n;
	XFontSet fs;

	n = snprintf(pattern, sizeof(pattern),
	    "-*-%s-%s-%s-normal--%d-*-*-*-*-*-*-*",
	    family, weight, slant, pixels);
	if (n < 0 || (size_t)n >= sizeof(pattern))
		errx(1, "X font pattern is too long");
	fs = XCreateFontSet(dpy, pattern, &missing, &nmissing, &def);
	if (missing != NULL)
		XFreeStringList(missing);
	return fs;
}

/* Use a common font family and align all styles on the same baseline. */
static void
open_fonts(struct fonts *fonts, int pixels)
{
	const char *families[] = {"helvetica", "times", "*"};
	const char *weight, *family = NULL;
	XFontSetExtents *ext;
	char **missing = NULL, *def = NULL;
	int nmissing = 0, descent = 0, d;
	size_t i;
	static int warned[NSTYLES];

	memset(fonts, 0, sizeof(*fonts));
	for (i = 0; i < sizeof(families) / sizeof(families[0]); ++i) {
		family = families[i];
		fonts->set[NORMAL] = open_fontset(pixels, family, "medium", "r");
		if (fonts->set[NORMAL] != NULL)
			break;
	}
	if (fonts->set[NORMAL] == NULL) {
		fonts->set[NORMAL] = XCreateFontSet(dpy, "fixed", &missing,
		    &nmissing, &def);
		if (missing != NULL)
			XFreeStringList(missing);
	}
	if (fonts->set[NORMAL] == NULL)
		errx(1, "cannot create an X font set (install core X fonts)");
	for (i = 1; i < NSTYLES; ++i) {
		weight = (i & BOLD) ? "bold" : "medium";
		fonts->set[i] = open_fontset(pixels, family, weight,
		    (i & ITALIC) ? "i" : "r");
		if (fonts->set[i] == NULL && (i & ITALIC))
			fonts->set[i] = open_fontset(pixels, family, weight, "o");
		if (fonts->set[i] == NULL && strcmp(family, "*") != 0) {
			fonts->set[i] = open_fontset(pixels, "*", weight,
			    (i & ITALIC) ? "i" : "r");
			if (fonts->set[i] == NULL && (i & ITALIC))
				fonts->set[i] = open_fontset(pixels, "*", weight, "o");
		}
		if (fonts->set[i] == NULL) {
			fonts->set[i] = fonts->set[NORMAL];
			if (!warned[i]) {
				warnx("X font style %zu unavailable; using regular", i);
				warned[i] = 1;
			}
		}
	}
	for (i = 0; i < NSTYLES; ++i) {
		ext = XExtentsOfFontSet(fonts->set[i]);
		d = ext->max_logical_extent.y + ext->max_logical_extent.height;
		if (d > descent)
			descent = d;
		if (-ext->max_logical_extent.y > fonts->ascent)
			fonts->ascent = -ext->max_logical_extent.y;
	}
	fonts->height = fonts->ascent + descent;
}

static void
close_fonts(struct fonts *fonts)
{
	size_t i;

	for (i = 1; i < NSTYLES; ++i)
		if (fonts->set[i] != fonts->set[NORMAL])
			XFreeFontSet(dpy, fonts->set[i]);
	XFreeFontSet(dpy, fonts->set[NORMAL]);
}

/* Return the width of a UTF-8 string in the selected X font set. */
static int
text_width(XFontSet fs, const char *s)
{
	size_t len;

	len = strlen(s);
	if (len > INT_MAX)
		errx(1, "sentex: text line is too long");
	return Xutf8TextEscapement(fs, s, (int)len);
}

/* Scale a positive image dimension without overflowing an int. */
static int
scaled_dimension(int value, int numerator, int denominator)
{
	long long scaled;

	if (value <= 0 || numerator <= 0 || denominator <= 0)
		return 0;
	scaled = ((long long)value * numerator + denominator / 2) / denominator;
	if (scaled > INT_MAX)
		return INT_MAX;
	return scaled < 1 ? 1 : (int)scaled;
}

/* Fit a bitmap inside a box, preserving its aspect ratio. */
static struct metrics
fit_image(const struct bitmap *bmp, int width, int height)
{
	struct metrics m;
	double scale;

	scale = fmin((double)width / bmp->w, (double)height / bmp->h);
	m.width = (int)fmax(1.0, floor(bmp->w * scale));
	m.height = (int)fmax(1.0, floor(bmp->h * scale));
	return m;
}

static struct metrics
segment_metrics(const struct segment *seg, const struct fonts *fonts,
    int num, int den)
{
	struct metrics m;

	if (seg->kind == TEXT) {
		m.width = text_width(fonts->set[seg->style], seg->text);
		m.height = fonts->height;
	} else {
		if (seg->kind == IMAGE)
			m = fit_image(&seg->image, 640, 360);
		else {
			m.width = seg->image.w;
			m.height = seg->image.h;
		}
		m.width = scaled_dimension(m.width, num, den);
		m.height = scaled_dimension(m.height, num, den);
	}
	return m;
}

static struct metrics
measure_line(const struct line *line, const struct fonts *fonts, int num,
    int den)
{
	struct metrics m = {0, fonts->height}, part;
	size_t i;

	for (i = 0; i < line->nsegments; ++i) {
		part = segment_metrics(&line->segments[i], fonts, num, den);
		m.width = part.width > INT_MAX - m.width ? INT_MAX :
		    m.width + part.width;
		if (part.height > m.height)
			m.height = part.height;
	}
	return m;
}

/* Measure a slide using the same metrics as the drawing code. */
static struct metrics
measure_slide(const struct slide *s, const struct fonts *fonts, int num,
    int den)
{
	struct metrics m = {0}, line;
	size_t i;
	int spacing = fonts->height / 4;

	for (i = 0; i < s->nlines; ++i) {
		line = measure_line(&s->lines[i], fonts, num, den);
		if (line.width > m.width)
			m.width = line.width;
		m.height = line.height > INT_MAX - m.height ? INT_MAX :
		    m.height + line.height;
		if (i + 1 < s->nlines)
			m.height = spacing > INT_MAX - m.height ? INT_MAX :
			    m.height + spacing;
	}
	return m;
}

/* Convert 8-bit RGB components to the active X visual's pixel format. */
static unsigned long
rgb_pixel(unsigned char r, unsigned char g, unsigned char b)
{
	Visual *v = DefaultVisual(dpy, screen);
	unsigned long rp = (unsigned long)r * v->red_mask / 255;
	unsigned long gp = (unsigned long)g * v->green_mask / 255;
	unsigned long bp = (unsigned long)b * v->blue_mask / 255;
	return (rp & v->red_mask) | (gp & v->green_mask) | (bp & v->blue_mask);
}

/* Composite and draw a PNG bitmap on the slide background. */
static void
draw_bitmap(const struct bitmap *bmp, int x, int y, int w, int h)
{
	XImage *xi;
	int sx, sy;
	if (w < 1 || h < 1)
		return;
	xi = XCreateImage(dpy, DefaultVisual(dpy, screen),
	    (unsigned int)DefaultDepth(dpy, screen), ZPixmap, 0,
	    NULL, (unsigned int)w, (unsigned int)h, BitmapPad(dpy), 0);
	if (!xi)
		errx(1, "sentex: cannot create X image");
	if (xi->bytes_per_line <= 0) {
		XDestroyImage(xi);
		errx(1, "sentex: invalid X image stride");
	}
	xi->data = calloc((size_t)h, (size_t)xi->bytes_per_line);
	if (!xi->data) {
		XDestroyImage(xi);
		err(1, "calloc");
	}
	for (sy = 0; sy < h; ++sy) {
		int iy = (int)((long long)sy * bmp->h / h);
		for (sx = 0; sx < w; ++sx) {
			int ix = (int)((long long)sx * bmp->w / w);
			const unsigned char *p = bmp->rgba +
			    ((size_t)iy * (size_t)bmp->w + (size_t)ix) * 4;
			unsigned int a = p[3];
			unsigned char r = (unsigned char)((p[0] * a + BG_R * (255 - a)) / 255);
			unsigned char g = (unsigned char)((p[1] * a + BG_G * (255 - a)) / 255);
			unsigned char b = (unsigned char)((p[2] * a + BG_B * (255 - a)) / 255);
			XPutPixel(xi, sx, sy, rgb_pixel(r, g, b));
		}
	}
	XPutImage(dpy, win, gc, xi, 0, 0, x, y, (unsigned int)w, (unsigned int)h);
	XDestroyImage(xi);
}

/* Centre and render the current slide, scaling it to fit the X window. */
static void
draw_current(void)
{
	const struct slide *s;
	const struct line *line;
	const struct segment *seg;
	struct fonts fonts;
	struct metrics base, m, lm, part;
	int width, height, px, x, y, spacing, baseline;
	double scale;
	size_t i, j;

	XSetForeground(dpy, gc, rgb_pixel(BG_R, BG_G, BG_B));
	XFillRectangle(dpy, win, gc, 0, 0, (unsigned int)win_w,
	    (unsigned int)win_h);
	if (!deck.nslides)
		return;
	s = &deck.slides[current_slide];
	width = win_w > 2 * MARGIN ? win_w - 2 * MARGIN : win_w;
	height = win_h > 2 * MARGIN ? win_h - 2 * MARGIN : win_h;

	/* An image-only slide uses the entire available presentation area. */
	if (s->nlines == 1 && s->lines[0].nsegments == 1 &&
	    s->lines[0].segments[0].kind == IMAGE) {
		seg = &s->lines[0].segments[0];
		m = fit_image(&seg->image, width, height);
		draw_bitmap(&seg->image, (win_w - m.width) / 2,
		    (win_h - m.height) / 2, m.width, m.height);
		XFlush(dpy);
		return;
	}

	open_fonts(&fonts, BASE_FONT_PX);
	base = measure_slide(s, &fonts, 1, 1);
	close_fonts(&fonts);
	scale = fmin((double)width / fmax(1, base.width),
	    (double)height / fmax(1, base.height));
	px = (int)fmax(8.0, floor(BASE_FONT_PX * fmin(2.0, scale) + 0.5));
	for (;;) {
		open_fonts(&fonts, px);
		m = measure_slide(s, &fonts, px, BASE_FONT_PX);
		if ((m.width <= width && m.height <= height) || px <= 8)
			break;
		close_fonts(&fonts);
		px -= 1;
	}
	spacing = fonts.height / 4;
	y = (win_h - m.height) / 2;
	XSetForeground(dpy, gc, rgb_pixel(FG_R, FG_G, FG_B));
	for (i = 0; i < s->nlines; ++i) {
		line = &s->lines[i];
		lm = measure_line(line, &fonts, px, BASE_FONT_PX);
		x = (win_w - lm.width) / 2;
		baseline = y + (lm.height - fonts.height) / 2 + fonts.ascent;
		for (j = 0; j < line->nsegments; ++j) {
			seg = &line->segments[j];
			part = segment_metrics(seg, &fonts, px, BASE_FONT_PX);
			if (seg->kind == TEXT)
				Xutf8DrawString(dpy, win, fonts.set[seg->style], gc,
				    x, baseline, seg->text, (int)strlen(seg->text));
			else
				draw_bitmap(&seg->image, x,
				    y + (lm.height - part.height) / 2,
				    part.width, part.height);
			x += part.width;
		}
		y += lm.height + spacing;
	}
	close_fonts(&fonts);
	XFlush(dpy);
}

/* Ask an EWMH-compliant window manager to make the window fullscreen. */
static void
set_fullscreen(Window w)
{
	XEvent ev;
	memset(&ev, 0, sizeof(ev));
	ev.xclient.type = ClientMessage;
	ev.xclient.window = w;
	ev.xclient.message_type = XInternAtom(dpy, "_NET_WM_STATE", False);
	ev.xclient.format = 32;
	ev.xclient.data.l[0] = 1; /* _NET_WM_STATE_ADD */
	ev.xclient.data.l[1] = (long)XInternAtom(dpy,
	    "_NET_WM_STATE_FULLSCREEN", False);
	XSendEvent(dpy, RootWindow(dpy, screen), False,
	    SubstructureRedirectMask | SubstructureNotifyMask, &ev);
}

/* Handle presentation navigation and termination keys. */
static void
handle_key(XKeyEvent *ev)
{
	KeySym sym;
	char buf[16];

	XLookupString(ev, buf, (int)sizeof(buf), &sym, NULL);
	switch (sym) {
	case XK_q:
	case XK_Q:
	case XK_Escape:
		quit();
		break;
	case XK_Right:
	case XK_Down:
	case XK_space:
	case XK_Return:
	case XK_Page_Down:
		if (current_slide + 1 < deck.nslides)
			++current_slide;
		draw_current();
		break;
	case XK_Left:
	case XK_Up:
	case XK_BackSpace:
	case XK_Page_Up:
		if (current_slide > 0)
			--current_slide;
		draw_current();
		break;
	case XK_Home:
		current_slide = 0;
		draw_current();
		break;
	case XK_End:
		current_slide = deck.nslides - 1;
		draw_current();
		break;
	}
}

/* Release all memory owned by the presentation deck. */
static void
free_deck(void)
{
	size_t i, j, k;

	for (i = 0; i < deck.nslides; ++i) {
		for (j = 0; j < deck.slides[i].nlines; ++j) {
			struct line *line = &deck.slides[i].lines[j];

			for (k = 0; k < line->nsegments; ++k) {
				struct segment *seg = &line->segments[k];

				free(seg->text);
				free(seg->image.rgba);
			}
			free(line->segments);
		}
		free(deck.slides[i].lines);
	}
	free(deck.slides);
	memset(&deck, 0, sizeof(deck));
}

/* Close the X11 resources and terminate the presenter. */
static void
quit(void)
{
	free_deck();
	if (gc != NULL)
		XFreeGC(dpy, gc);
	if (win != None)
		XDestroyWindow(dpy, win);
	if (dpy != NULL)
		XCloseDisplay(dpy);
	exit(0);
}

/* Print command-line usage. */
static void
usage(void)
{
	puts("usage: sentex [-h] [FILE]\n"
	    "A minimal plaintext presenter with LaTeX, styled text and PNG images.\n"
	    "If FILE is omitted or '-', read from standard input.");
}

/* Parse the deck, render its formulas, and run the X11 presentation loop. */
int
main(int argc, char *argv[])
{
	FILE *fp;
	XSetWindowAttributes attrs;
	XEvent ev;
	int ch, depth;

	fp = stdin;
	if (argc == 2 && strcmp(argv[1], "--help") == 0) {
		usage();
		return 0;
	}
	while ((ch = getopt(argc, argv, "h")) != -1) {
		switch (ch) {
		case 'h':
			usage();
			return 0;
		default:
			usage();
			return 1;
		}
	}
	argc -= optind;
	argv += optind;
	if (argc > 1) {
		usage();
		return 1;
	}
	if (argc == 1 && strcmp(argv[0], "-") != 0) {
		fp = fopen(argv[0], "r");
		if (fp == NULL)
			err(1, "sentex: cannot open %s", argv[0]);
	}
	if (fcntl(fileno(fp), F_SETFD, FD_CLOEXEC) == -1)
		err(1, "sentex: setting close-on-exec on presentation input");
	(void)setlocale(LC_CTYPE, "");
	if (mkdtemp(tempdir) == NULL)
		err(1, "sentex: cannot create temporary directory");

	parse_stream(fp, &deck, fp == stdin ? NULL : argv[0]);
	if (fp != stdin && fclose(fp) == EOF)
		err(1, "sentex: closing presentation");
	if (rmdir(tempdir) == -1)
		err(1, "sentex: removing temporary directory %s", tempdir);

	dpy = XOpenDisplay(NULL);
	if (dpy == NULL)
		err(1, "sentex: cannot open X display");
	screen = DefaultScreen(dpy);
	win_w = DisplayWidth(dpy, screen);
	win_h = DisplayHeight(dpy, screen);
	depth = DefaultDepth(dpy, screen);
	if (depth != 24 && depth != 32)
		warnx("sentex: non-24/32-bit X visual; formula colours may be inaccurate");

	attrs.background_pixel = rgb_pixel(BG_R, BG_G, BG_B);
	attrs.event_mask = ExposureMask | KeyPressMask | StructureNotifyMask;
	win = XCreateWindow(dpy, RootWindow(dpy, screen), 0, 0,
	    (unsigned int)win_w, (unsigned int)win_h, 0, CopyFromParent,
	    InputOutput, CopyFromParent, CWBackPixel | CWEventMask, &attrs);
	if (win == None)
		errx(1, "sentex: cannot create X window");
	XStoreName(dpy, win, "sentex");
	wm_delete_window = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
	if (!XSetWMProtocols(dpy, win, &wm_delete_window, 1))
		errx(1, "sentex: cannot register window manager protocols");
	gc = XCreateGC(dpy, win, 0, NULL);
	if (gc == NULL)
		errx(1, "sentex: cannot create X graphics context");
	XMapRaised(dpy, win);
	set_fullscreen(win);

#ifdef __OpenBSD__
	/* The UI needs no process creation or filesystem writes. */
	if (pledge("stdio rpath unix inet", NULL) == -1)
		err(1, "pledge");
#endif

	for (;;) {
		XNextEvent(dpy, &ev);
		switch (ev.type) {
		case Expose:
			if (ev.xexpose.count == 0)
				draw_current();
			break;
		case ConfigureNotify:
			if (ev.xconfigure.width != win_w ||
			    ev.xconfigure.height != win_h) {
				win_w = ev.xconfigure.width;
				win_h = ev.xconfigure.height;
				draw_current();
			}
			break;
		case KeyPress:
			handle_key(&ev.xkey);
			break;
		case ClientMessage:
			if ((Atom)ev.xclient.data.l[0] == wm_delete_window)
				quit();
			break;
		}
	}
}
