/* blockcfg - reads the dwmblocks block list. See blockcfg.h. */
#include "blockcfg.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define MAX_DEPTH 4
#define SYSTEM_DIR "/usr/share/phyos/dwmblocks" /* block files phyOS ships */

typedef struct {
	const char *p;
	const char *dir; /* for @include */
	BlockList *out;
	int depth;
} Lexer;

static char *xstrdup(const char *s)
{
	char *p = strdup(s ? s : "");

	if (!p) abort();
	return p;
}

static void seterr(BlockList *l, const char *fmt, ...)
{
	va_list ap;
	char buf[512];

	if (l->error) return;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	l->error = xstrdup(buf);
}

static char *read_file(const char *path)
{
	FILE *f = fopen(path, "r");
	char *buf = NULL;
	size_t len = 0, cap = 0, n;

	if (!f) return NULL;
	for (;;) {
		if (cap - len < 4096) {
			cap = cap ? cap * 2 : 8192;
			if (!(buf = realloc(buf, cap))) abort();
		}
		n = fread(buf + len, 1, cap - len - 1, f);
		len += n;
		if (n == 0) break;
	}
	fclose(f);
	buf[len] = '\0';
	return buf;
}

char *blockcfg_default_path(void)
{
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	const char *tail = "/phyos/dwmblocks/dwmblocks.cfg";
	char *p;
	size_t n;

	if (xdg && *xdg) {
		n = strlen(xdg) + strlen(tail) + 1;
		if (!(p = malloc(n))) abort();
		snprintf(p, n, "%s%s", xdg, tail);
		return p;
	}
	if (!home || !*home) return NULL;
	n = strlen(home) + strlen("/.config") + strlen(tail) + 1;
	if (!(p = malloc(n))) abort();
	snprintf(p, n, "%s/.config%s", home, tail);
	return p;
}

static void skip_space(Lexer *lx)
{
	for (;;) {
		while (isspace((unsigned char)*lx->p)) lx->p++;
		if (*lx->p == '#' || (lx->p[0] == '/' && lx->p[1] == '/')) {
			while (*lx->p && *lx->p != '\n') lx->p++;
		} else if (lx->p[0] == '/' && lx->p[1] == '*') {
			const char *e = strstr(lx->p + 2, "*/");
			lx->p = e ? e + 2 : lx->p + strlen(lx->p);
		} else {
			return;
		}
	}
}

/* "..." with the usual escapes; adjacent strings are joined like libconfig does */
static char *lex_string(Lexer *lx)
{
	size_t cap = 64, len = 0;
	char *s = malloc(cap);

	if (!s) abort();
	while (*lx->p == '"') {
		lx->p++;
		while (*lx->p && *lx->p != '"') {
			char c = *lx->p++;

			if (c == '\\' && *lx->p) {
				c = *lx->p++;
				if (c == 'n') c = '\n';
				else if (c == 't') c = '\t';
				else if (c == 'r') c = '\r';
				else if (c == 'f') c = '\f';
			}
			if (len + 2 > cap && !(s = realloc(s, cap *= 2))) abort();
			s[len++] = c;
		}
		if (*lx->p != '"') {
			free(s);
			return NULL;
		}
		lx->p++;
		skip_space(lx);
	}
	s[len] = '\0';
	return s;
}

static int lex_ident(Lexer *lx, char *out, size_t size)
{
	size_t n = 0;

	if (!isalpha((unsigned char)*lx->p) && *lx->p != '_' && *lx->p != '*') return -1;
	while (isalnum((unsigned char)*lx->p) || *lx->p == '_' || *lx->p == '-' ||
	       *lx->p == '*') {
		if (n + 1 < size) out[n++] = *lx->p;
		lx->p++;
	}
	out[n] = '\0';
	return 0;
}

static const char *base_name(const char *path)
{
	const char *s = strrchr(path, '/');

	return s ? s + 1 : path;
}

/* "statusbar/pOS-clock.cfg" -> "pOS-clock" */
static char *include_name(const char *path)
{
	char *n = xstrdup(base_name(path));
	size_t len = strlen(n);

	if (len > 4 && !strcmp(n + len - 4, ".cfg")) n[len - 4] = '\0';
	return n;
}

/* "pOS-clock --short" -> "pOS-clock" */
static char *cmd_name(const char *cmd)
{
	const char *s = cmd, *e;
	char *n, *slash;

	while (isspace((unsigned char)*s)) s++;
	for (e = s; *e && !isspace((unsigned char)*e); e++)
		;
	n = strndup(s, e - s);
	if (!n) abort();
	if ((slash = strrchr(n, '/')) && slash[1]) memmove(n, slash + 1, strlen(slash));
	return n;
}

static int parse_value_list(Lexer *lx, char close);
static int parse_include(Lexer *lx);

/* true, false or a number, for settings like "audio" */
static int lex_flag(Lexer *lx, int *out)
{
	char word[8];

	if (*lx->p == '-' || isdigit((unsigned char)*lx->p)) {
		char *end;

		*out = strtol(lx->p, &end, 0) != 0;
		lx->p = end;
		if (*lx->p == 'L') lx->p++;
		return 0;
	}
	if (lex_ident(lx, word, sizeof word) < 0) return -1;
	if (!strcasecmp(word, "true")) *out = 1;
	else if (!strcasecmp(word, "false")) *out = 0;
	else return -1;
	return 0;
}

/* { cmd = "..."; interval = N; signal = N; critical = N; audio = 1; } after the '{' */
static int parse_group(Lexer *lx, const char *name)
{
	BlockDef b = { NULL, NULL, 0, 0, -1, 0 };
	int have_cmd = 0, have_crit = 0, have_audio = 0;
	char key[32];

	for (;;) {
		skip_space(lx);
		if (*lx->p == '}') {
			lx->p++;
			break;
		}
		if (lex_ident(lx, key, sizeof key) < 0) {
			seterr(lx->out, "expected a setting name or '}'");
			free(b.cmd);
			return -1;
		}
		skip_space(lx);
		if (*lx->p != '=' && *lx->p != ':') {
			seterr(lx->out, "expected '=' after %s", key);
			free(b.cmd);
			return -1;
		}
		lx->p++;
		skip_space(lx);
		if (!strcmp(key, "audio") && lex_flag(lx, &b.audio) == 0) {
			have_audio = 1;
		} else if (*lx->p == '"') {
			char *s = lex_string(lx);

			if (!s) {
				seterr(lx->out, "unfinished string in %s", key);
				free(b.cmd);
				return -1;
			}
			if (!strcmp(key, "cmd")) {
				free(b.cmd);
				b.cmd = s;
				have_cmd = 1;
			} else {
				free(s);
			}
		} else if (*lx->p == '-' || isdigit((unsigned char)*lx->p)) {
			char *end;
			long v = strtol(lx->p, &end, 0);

			lx->p = end;
			if (*lx->p == 'L') lx->p++;
			if (!strcmp(key, "interval")) b.interval = v < 0 ? 0 : (int)v;
			else if (!strcmp(key, "signal"))
				b.signal = v < 0 || v > BLOCK_SIGNAL_MAX ? 0 : (int)v;
			else if (!strcmp(key, "critical")) {
				b.critical = v < 0 ? -1 : (int)v;
				have_crit = 1;
			}
		} else {
			/* true/false or something else we do not use */
			while (*lx->p && *lx->p != ';' && *lx->p != ',' && *lx->p != '}') lx->p++;
		}
		skip_space(lx);
		if (*lx->p == ';' || *lx->p == ',') lx->p++;
	}
	if (!have_cmd) {
		seterr(lx->out, "a block has no cmd");
		return 0; /* skip it, keep the others */
	}
	b.name = name ? xstrdup(name) : cmd_name(b.cmd);
	if (!have_crit && !strcmp(b.name, "pOS-battery")) b.critical = 20;
	if (!have_audio) {
		char *cmd = cmd_name(b.cmd);

		b.audio = !strcmp(b.name, "pOS-volume") || !strcmp(cmd, "pOS-volume");
		free(cmd);
	}
	if (!(lx->out->v = realloc(lx->out->v, (lx->out->n + 1) * sizeof(BlockDef))))
		abort();
	lx->out->v[lx->out->n++] = b;
	return 0;
}

static int parse_file_blocks(BlockList *l, const char *path, const char *name, int depth);

static int parse_include(Lexer *lx)
{
	char *file, *path, *name;
	size_t n;
	int r;

	lx->p += 8; /* @include */
	skip_space(lx);
	if (*lx->p != '"' || !(file = lex_string(lx))) {
		seterr(lx->out, "@include needs a file name");
		return -1;
	}
	if (file[0] == '/') {
		path = xstrdup(file);
	} else {
		const char *sys = getenv("PHYOS_DWMBLOCKS_SYSTEM_DIR");

		n = strlen(lx->dir) + strlen(file) + 2;
		if (!(path = malloc(n))) abort();
		snprintf(path, n, "%s/%s", lx->dir, file);
		/* not in the user's folder: use the file phyOS ships, if there is one */
		if (access(path, F_OK) != 0) {
			char *alt;

			if (!sys || !*sys) sys = SYSTEM_DIR;
			n = strlen(sys) + strlen(file) + 2;
			if (!(alt = malloc(n))) abort();
			snprintf(alt, n, "%s/%s", sys, file);
			if (access(alt, F_OK) == 0) {
				free(path);
				path = alt;
			} else {
				free(alt);
			}
		}
	}
	name = include_name(file);
	r = parse_file_blocks(lx->out, path, name, lx->depth + 1);
	free(name);
	free(path);
	free(file);
	return r;
}

/* elements of a list or a file: groups, @include lines and nested lists */
static int parse_value_list(Lexer *lx, char close)
{
	for (;;) {
		skip_space(lx);
		if (!*lx->p) {
			if (close) {
				seterr(lx->out, "missing '%c'", close);
				return -1;
			}
			return 0;
		}
		if (close && *lx->p == close) {
			lx->p++;
			return 0;
		}
		if (*lx->p == '{') {
			lx->p++;
			if (parse_group(lx, NULL) < 0) return -1;
		} else if (!strncmp(lx->p, "@include", 8)) {
			if (parse_include(lx) < 0) return -1;
		} else if (*lx->p == '(' || *lx->p == '[') {
			char c = *lx->p == '(' ? ')' : ']';

			lx->p++;
			if (parse_value_list(lx, c) < 0) return -1;
		} else {
			seterr(lx->out, "unexpected '%c'", *lx->p);
			return -1;
		}
		skip_space(lx);
		if (*lx->p == ',' || *lx->p == ';') lx->p++;
	}
}

/* an included block file: one group, maybe with a name given by the file */
static int parse_block_file(Lexer *lx, const char *name)
{
	skip_space(lx);
	if (*lx->p == '{') {
		lx->p++;
		return parse_group(lx, name);
	}
	return parse_value_list(lx, 0);
}

static char *dir_of(const char *path)
{
	char *d = xstrdup(path), *s = strrchr(d, '/');

	if (s && s != d) *s = '\0';
	else if (s) s[1] = '\0';
	else strcpy(d, ".");
	return d;
}

static int parse_file_blocks(BlockList *l, const char *path, const char *name, int depth)
{
	Lexer lx;
	char *text, *maindir;
	char key[32];
	int r = 0;

	if (depth > MAX_DEPTH) {
		seterr(l, "@include nested too deep at %s", path);
		return -1;
	}
	if (!(text = read_file(path))) {
		seterr(l, "cannot read %s: %s", path, strerror(errno));
		return depth ? 0 : -1; /* a missing block file only drops that block */
	}
	/* like libconfig, every @include is relative to the main file's folder */
	maindir = dir_of(l->path);
	lx.p = text;
	lx.dir = maindir;
	lx.out = l;
	lx.depth = depth;
	if (depth) {
		r = parse_block_file(&lx, name);
		goto done;
	}
	skip_space(&lx);
	while (*lx.p && r == 0) {
		if (lex_ident(&lx, key, sizeof key) < 0) {
			seterr(l, "expected \"blocks = ( ... );\"");
			r = -1;
			break;
		}
		skip_space(&lx);
		if (*lx.p == '=' || *lx.p == ':') lx.p++;
		skip_space(&lx);
		if (!strcmp(key, "blocks") && (*lx.p == '(' || *lx.p == '[')) {
			char c = *lx.p == '(' ? ')' : ']';

			lx.p++;
			r = parse_value_list(&lx, c);
		} else {
			while (*lx.p && *lx.p != ';') lx.p++; /* a setting we do not use */
		}
		skip_space(&lx);
		if (*lx.p == ';') lx.p++;
		skip_space(&lx);
	}
done:
	free(maindir);
	free(text);
	return r;
}

int blockcfg_load(BlockList *l, const char *path)
{
	memset(l, 0, sizeof *l);
	if (!path) {
		seterr(l, "no config folder (HOME is not set)");
		return -1;
	}
	l->path = xstrdup(path);
	return parse_file_blocks(l, path, NULL, 0);
}

void blockcfg_free(BlockList *l)
{
	size_t i;

	for (i = 0; i < l->n; i++) {
		free(l->v[i].name);
		free(l->v[i].cmd);
	}
	free(l->v);
	free(l->path);
	free(l->error);
	memset(l, 0, sizeof *l);
}

int blockcfg_percent(const char *text)
{
	const char *p;

	for (p = text; *p; p++) {
		if (isdigit((unsigned char)*p)) {
			char *end;
			long v = strtol(p, &end, 10);

			if (*end == '%') return v > 1000 ? 1000 : (int)v;
			p = end - 1;
		}
	}
	return -1;
}
