/*
 * blockcfg - reads the dwmblocks block list.
 *
 * pdwmbar runs the same blocks as dwmblocks did, from the same files, so the
 * physettings bar page and pOS-make-bar keep working unchanged:
 *
 *   $XDG_CONFIG_HOME/phyos/dwmblocks/dwmblocks.cfg
 *     blocks = ( @include "statusbar/pOS-clock.cfg", { cmd = "x"; ... } );
 *   statusbar/<name>.cfg
 *     { cmd = "pOS-clock"; interval = 60; signal = 1; }
 *
 * Only the part of libconfig syntax these files use is understood: comments
 * (#, //, C style), "key = value;" with string and integer values, lists,
 * groups and @include lines. Blocks may also set "critical = N;": an output
 * like "25%" at or below N gets the critical style. pOS-battery gets 20 when
 * it sets nothing. "audio = 1;" runs a block again when the volume or mute of
 * the default sound output changes; pOS-volume gets it when it sets nothing.
 * An @include that is not in the user's folder is read from the block files
 * phyOS ships, /usr/share/phyos/dwmblocks (PHYOS_DWMBLOCKS_SYSTEM_DIR).
 *
 * No GTK in here, so the tests can use it on its own.
 */
#ifndef BLOCKCFG_H
#define BLOCKCFG_H

#include <stddef.h>

#define BLOCK_SIGNAL_MAX 30

typedef struct {
	char *name; /* "pOS-clock": include file name, or the command's first word */
	char *cmd;
	int interval; /* seconds, 0 = only on signal or click */
	int signal; /* SIGRTMIN + signal refreshes the block, 0 = none */
	int critical; /* percent threshold for the critical style, -1 = none */
	int audio; /* 1: refresh when the default output's volume or mute changes */
} BlockDef;

typedef struct {
	BlockDef *v;
	size_t n;
	char *path; /* the dwmblocks.cfg that was read */
	char *error; /* first problem found, NULL when none */
} BlockList;

/* $XDG_CONFIG_HOME/phyos/dwmblocks/dwmblocks.cfg (or ~/.config/...), malloc'd */
char *blockcfg_default_path(void);

/* reads path; returns 0 or -1 when the file cannot be read or parsed (error set).
 * Blocks that parsed are kept even when a later one fails. */
int blockcfg_load(BlockList *l, const char *path);
void blockcfg_free(BlockList *l);

/* the first number in text when it is followed by '%', or -1 */
int blockcfg_percent(const char *text);

#endif
