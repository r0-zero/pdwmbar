/*
 * blocks - runs the dwmblocks status blocks, each on its own, so a slow one
 * (weather, crypto) never holds the others back.
 *
 * Same contract as dwmblocks: a block's command prints a line; it runs every
 * "interval" seconds, when SIGRTMIN+"signal" arrives (pkill -RTMIN+N pdwmbar),
 * and on a click with BLOCK_BUTTON set (1 left, 2 middle, 3 right, 4/5 wheel),
 * after which it runs again to show the new state. Blocks with "audio" set
 * (pOS-volume by default) also run when the default sound output's volume or
 * mute changes. dwmblocks.cfg is watched and read again when it changes.
 */
#include "pdwmbar.h"

#include "blockcfg.h"

#include <errno.h>
#include <fcntl.h>
#include <glib-unix.h>
#include <signal.h>
#include <unistd.h>

#define RUN_TIMEOUT 60 /* seconds before a hung command is killed */

struct Block {
	BlockDef def;
	char *text;
	gboolean critical;
	GSubprocess *proc; /* the refresh that is running */
	pid_t pid; /* its sh, kept here: proc forgets it when sh ends */
	gboolean again; /* refresh once more when it ends */
	guint kill_id;
};

static GPtrArray *blocks; /* Block * */
static const Conf *conf;
static guint64 ticks;
static int sigpipe[2] = { -1, -1 };
static GFileMonitor *mon_cfg, *mon_dir;
static guint reload_id;

/* the whole session of the run (see child_setup): killing only sh would leave
 * a hung curl holding the pipe, and the block would never run again */
static void kill_run(Block *b)
{
	if (b->pid > 0) kill(-b->pid, SIGKILL);
}

static void block_free(gpointer p)
{
	Block *b = p;

	if (b->kill_id) g_source_remove(b->kill_id);
	if (b->proc) {
		kill_run(b);
		g_object_unref(b->proc);
	}
	free(b->def.name);
	free(b->def.cmd);
	g_free(b->text);
	g_free(b);
}

guint blocks_count(void)
{
	return blocks ? blocks->len : 0;
}

static Block *nth(guint i)
{
	return blocks && i < blocks->len ? g_ptr_array_index(blocks, i) : NULL;
}

const char *blocks_text(guint i)
{
	Block *b = nth(i);

	return b && b->text ? b->text : "";
}

const char *blocks_name(guint i)
{
	Block *b = nth(i);

	return b ? b->def.name : "";
}

gboolean blocks_critical(guint i)
{
	Block *b = nth(i);

	return b && b->critical;
}

static guint index_of(Block *b)
{
	guint i;

	return g_ptr_array_find(blocks, b, &i) ? i : G_MAXUINT;
}

static void child_setup(gpointer p)
{
	(void)p;
	setsid(); /* clicks start programs that should outlive the bar */
}

static GSubprocess *spawn_block(Block *b, int button, GError **err)
{
	GSubprocessLauncher *l = g_subprocess_launcher_new(
		/* nobody reads a click's output; on a pipe, a program it starts would
		 * die of SIGPIPE at its first line once the click is done */
		(button ? G_SUBPROCESS_FLAGS_STDOUT_SILENCE : G_SUBPROCESS_FLAGS_STDOUT_PIPE) |
		G_SUBPROCESS_FLAGS_STDERR_SILENCE | G_SUBPROCESS_FLAGS_STDIN_INHERIT);
	GSubprocess *p;

	if (button) {
		char btn[4];

		g_snprintf(btn, sizeof btn, "%d", button);
		g_subprocess_launcher_setenv(l, "BLOCK_BUTTON", btn, TRUE);
	} else {
		g_subprocess_launcher_unsetenv(l, "BLOCK_BUTTON");
	}
	g_subprocess_launcher_set_child_setup(l, child_setup, NULL, NULL);
	p = g_subprocess_launcher_spawn(l, err, "/bin/sh", "-c", b->def.cmd, NULL);
	g_object_unref(l);
	return p;
}

static void block_set(Block *b, const char *out)
{
	char *line, *nl;
	gboolean crit;
	int pct;
	guint i;

	line = g_utf8_make_valid(out ? out : "", -1);
	if ((nl = strchr(line, '\n'))) *nl = '\0';
	g_strstrip(line);
	pct = blockcfg_percent(line);
	crit = b->def.critical >= 0 && pct >= 0 && pct <= b->def.critical;
	if (b->text && !strcmp(b->text, line) && crit == b->critical) {
		g_free(line);
		return;
	}
	g_free(b->text);
	b->text = line;
	b->critical = crit;
	if ((i = index_of(b)) != G_MAXUINT) pdwmbar_block_changed(i);
}

static void block_refresh(Block *b);

static gboolean kill_hung(gpointer p)
{
	Block *b = p;

	b->kill_id = 0;
	if (b->proc) kill_run(b);
	return G_SOURCE_REMOVE;
}

static void refresh_done(GObject *src, GAsyncResult *res, gpointer p)
{
	GSubprocess *proc = G_SUBPROCESS(src);
	char *out = NULL;
	Block *b = p;

	g_subprocess_communicate_utf8_finish(proc, res, &out, NULL, NULL);
	if (!g_ptr_array_find(blocks, b, NULL) || b->proc != proc) {
		/* the block was dropped by a reload while this ran */
		g_free(out);
		g_object_unref(proc);
		return;
	}
	if (b->kill_id) {
		g_source_remove(b->kill_id);
		b->kill_id = 0;
	}
	block_set(b, out);
	g_free(out);
	g_clear_object(&b->proc);
	g_object_unref(proc);
	if (b->again) {
		b->again = FALSE;
		block_refresh(b);
	}
}

static void block_refresh(Block *b)
{
	GError *err = NULL;
	const char *pid;

	if (b->proc) {
		b->again = TRUE;
		return;
	}
	if (!(b->proc = spawn_block(b, 0, &err))) {
		g_warning("pdwmbar: %s: %s", b->def.cmd, err->message);
		g_error_free(err);
		return;
	}
	pid = g_subprocess_get_identifier(b->proc);
	b->pid = pid ? atoi(pid) : 0;
	g_object_ref(b->proc); /* one ref for the async call */
	b->kill_id = g_timeout_add_seconds(RUN_TIMEOUT, kill_hung, b);
	g_subprocess_communicate_utf8_async(b->proc, NULL, NULL, refresh_done, b);
}

typedef struct {
	char *name; /* the block may be gone or replaced when the click ends */
} ClickRun;

static void click_done(GObject *src, GAsyncResult *res, gpointer p)
{
	ClickRun *c = p;
	guint i;

	g_subprocess_wait_finish(G_SUBPROCESS(src), res, NULL);
	for (i = 0; i < blocks_count(); i++)
		if (!strcmp(nth(i)->def.name, c->name)) block_refresh(nth(i));
	g_free(c->name);
	g_free(c);
	g_object_unref(src);
}

void blocks_click(guint i, int button)
{
	Block *b = nth(i);
	GSubprocess *p;
	GError *err = NULL;
	ClickRun *c;

	if (!b) return;
	if (!(p = spawn_block(b, button, &err))) {
		g_warning("pdwmbar: %s: %s", b->def.cmd, err->message);
		g_error_free(err);
		return;
	}
	c = g_new0(ClickRun, 1);
	c->name = g_strdup(b->def.name);
	/* the output of the click run is not shown, like dwmblocks; a normal
	 * refresh follows */
	g_subprocess_wait_async(p, NULL, click_done, c);
}

static gboolean tick(gpointer p)
{
	guint i;
	(void)p;

	ticks++;
	for (i = 0; i < blocks_count(); i++) {
		Block *b = nth(i);

		if (b->def.interval > 0 && ticks % (guint64)b->def.interval == 0) block_refresh(b);
	}
	return G_SOURCE_CONTINUE;
}

/* ---- SIGRTMIN+N ---- */

static void on_rtsig(int sig)
{
	unsigned char n = (unsigned char)(sig - SIGRTMIN);
	int saved = errno;

	if (write(sigpipe[1], &n, 1) < 0) {
		/* pipe full: refreshes are already queued */
	}
	errno = saved;
}

static gboolean sig_ready(gint fd, GIOCondition cond, gpointer p)
{
	unsigned char buf[64];
	ssize_t n, k;
	guint i;
	(void)cond;
	(void)p;

	while ((n = read(fd, buf, sizeof buf)) > 0)
		for (k = 0; k < n; k++)
			for (i = 0; i < blocks_count(); i++)
				if (nth(i)->def.signal == buf[k]) block_refresh(nth(i));
	return G_SOURCE_CONTINUE;
}

static void setup_signals(void)
{
	struct sigaction sa;
	int n;

	if (sigpipe[0] >= 0) return;
	if (!g_unix_open_pipe(sigpipe, FD_CLOEXEC, NULL)) return;
	g_unix_set_fd_nonblocking(sigpipe[0], TRUE, NULL);
	g_unix_set_fd_nonblocking(sigpipe[1], TRUE, NULL);
	g_unix_fd_add(sigpipe[0], G_IO_IN, sig_ready, NULL);
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_rtsig;
	sa.sa_flags = SA_RESTART;
	sigemptyset(&sa.sa_mask);
	/* every signal a block may use, so a pkill for a block that is not
	 * listed does not kill the bar */
	for (n = 1; n <= BLOCK_SIGNAL_MAX && SIGRTMIN + n <= SIGRTMAX; n++)
		sigaction(SIGRTMIN + n, &sa, NULL);
}

/* ---- volume changes ---- */

static void on_audio(void)
{
	guint i;

	for (i = 0; i < blocks_count(); i++)
		if (nth(i)->def.audio) block_refresh(nth(i));
}

/* ---- config ---- */

static void load(void)
{
	BlockList l;
	GPtrArray *old = blocks;
	size_t i;
	guint j;

	blockcfg_load(&l, conf->blocks_path);
	if (l.error) g_message("pdwmbar: %s: %s", conf->blocks_path, l.error);
	blocks = g_ptr_array_new_with_free_func(block_free);
	for (i = 0; i < l.n; i++) {
		Block *b = g_new0(Block, 1);

		b->def = l.v[i];
		l.v[i].name = l.v[i].cmd = NULL;
		/* keep the last text while the first run is on its way */
		if (old)
			for (j = 0; j < old->len; j++) {
				Block *o = g_ptr_array_index(old, j);

				if (!strcmp(o->def.cmd, b->def.cmd) && o->text) {
					b->text = g_strdup(o->text);
					b->critical = o->critical;
					break;
				}
			}
		g_ptr_array_add(blocks, b);
	}
	blockcfg_free(&l);
	if (old) g_ptr_array_unref(old);
	pdwmbar_blocks_changed(TRUE);
	for (j = 0; j < blocks->len; j++) block_refresh(g_ptr_array_index(blocks, j));
}

static gboolean reload(gpointer p)
{
	(void)p;
	reload_id = 0;
	load();
	return G_SOURCE_REMOVE;
}

static void on_changed(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent ev, gpointer p)
{
	(void)m;
	(void)f;
	(void)o;
	(void)p;
	if (ev != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT && ev != G_FILE_MONITOR_EVENT_CREATED &&
	    ev != G_FILE_MONITOR_EVENT_DELETED && ev != G_FILE_MONITOR_EVENT_RENAMED &&
	    ev != G_FILE_MONITOR_EVENT_MOVED_IN)
		return;
	/* physettings writes several files at once: read them once it is done */
	if (reload_id) g_source_remove(reload_id);
	reload_id = g_timeout_add(300, reload, NULL);
}

static GFileMonitor *watch(const char *path, gboolean dir)
{
	GFile *f = g_file_new_for_path(path);
	GFileMonitor *m = dir ? g_file_monitor_directory(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL)
			      : g_file_monitor_file(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);

	g_object_unref(f);
	if (m) g_signal_connect(m, "changed", G_CALLBACK(on_changed), NULL);
	return m;
}

void blocks_start(const Conf *c)
{
	char *dir, *blockdir;

	conf = c;
	setup_signals();
	load();
	if (c->blocks_path && *c->blocks_path) {
		mon_cfg = watch(c->blocks_path, FALSE);
		dir = g_path_get_dirname(c->blocks_path);
		blockdir = g_build_filename(dir, "statusbar", NULL);
		mon_dir = watch(blockdir, TRUE);
		g_free(blockdir);
		g_free(dir);
	}
	g_timeout_add_seconds(1, tick, NULL);
	if (c->audio_watch) audio_watch_start(on_audio);
}
