/*
 * audio - tells the blocks when the volume or mute of the default sound
 * output changes, so a volume block follows pavucontrol, headphones and the
 * volume keys of any program, not only its own signal or a click.
 *
 * It listens to PulseAudio events with "pactl subscribe" (pipewire-pulse
 * answers the same way) and does not poll. A "change on sink" event also
 * comes when a sink only goes idle or wakes up, so after each sink or server
 * event it reads the default sink, its volume and its mute, and calls back
 * only when one of those differs from what it saw last. When the sound
 * server is not there yet or goes away, pactl is started again later.
 */
#include "pdwmbar.h"

#define SETTLE_MS 60 /* events come in bursts: read the state once they stop */
#define RETRY_MIN 1 /* seconds before pactl subscribe is started again */
#define RETRY_MAX 30
#define LIVED_LONG 10 /* a subscribe that ran this long resets the wait */

static const char *state_cmd =
	"pactl get-default-sink && pactl get-sink-volume @DEFAULT_SINK@ && "
	"pactl get-sink-mute @DEFAULT_SINK@";

static AudioChanged on_change;
static GSubprocess *sub;
static GDataInputStream *sub_in;
static gint64 sub_started;
static guint retry_s = RETRY_MIN, settle_id;
static gboolean reading, read_again; /* a state read is running / one more is due */
static gboolean lost; /* the server was not there at some point */
static char *last_state; /* NULL until the first read */

static void start_subscribe(void);

static GSubprocessLauncher *launcher(GSubprocessFlags flags)
{
	GSubprocessLauncher *l = g_subprocess_launcher_new(flags);

	/* pactl translates "Event 'change' on sink" */
	g_subprocess_launcher_setenv(l, "LC_ALL", "C", TRUE);
	return l;
}

static void read_state(void);

static void state_done(GObject *src, GAsyncResult *res, gpointer p)
{
	GSubprocess *proc = G_SUBPROCESS(src);
	char *out = NULL;
	gboolean changed;
	(void)p;

	if (!g_subprocess_communicate_utf8_finish(proc, res, &out, NULL, NULL)) out = NULL;
	/* no server, no sink or an old pactl: keep "" so a failure that lasts
	 * does not refresh the blocks again and again */
	if (!out || !g_subprocess_get_if_exited(proc) || g_subprocess_get_exit_status(proc) != 0) {
		g_free(out);
		out = g_strdup("");
	}
	g_object_unref(proc);
	/* the first read only learns the state: the blocks ran at start. If the
	 * server was missing then, their output was wrong, so refresh them. */
	changed = last_state ? strcmp(last_state, out) != 0 : (lost && *out);
	g_free(last_state);
	last_state = out;
	reading = FALSE;
	if (changed && on_change) on_change();
	if (read_again) {
		read_again = FALSE;
		read_state();
	}
}

static void read_state(void)
{
	GSubprocessLauncher *l;
	GSubprocess *p;

	if (reading) {
		read_again = TRUE;
		return;
	}
	l = launcher(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE);
	p = g_subprocess_launcher_spawn(l, NULL, "/bin/sh", "-c", state_cmd, NULL);
	g_object_unref(l);
	if (!p) return;
	reading = TRUE;
	g_subprocess_communicate_utf8_async(p, NULL, NULL, state_done, NULL);
}

static gboolean settled(gpointer p)
{
	(void)p;
	settle_id = 0;
	read_state();
	return G_SOURCE_REMOVE;
}

static void event_line(const char *line)
{
	/* "Event 'change' on sink #56", "Event 'change' on server #-1";
	 * not "on sink-input" (a program's own stream) */
	if (!strstr(line, " on sink #") && !strstr(line, " on server")) return;
	if (settle_id) g_source_remove(settle_id);
	settle_id = g_timeout_add(SETTLE_MS, settled, NULL);
}

static gboolean retry(gpointer p)
{
	(void)p;
	start_subscribe();
	return G_SOURCE_REMOVE;
}

static void subscribe_ended(void)
{
	gboolean long_run = g_get_monotonic_time() - sub_started > LIVED_LONG * G_USEC_PER_SEC;

	if (sub) {
		g_subprocess_force_exit(sub);
		g_clear_object(&sub);
	}
	g_clear_object(&sub_in);
	lost = TRUE;
	if (long_run) retry_s = RETRY_MIN;
	g_timeout_add_seconds(retry_s, retry, NULL);
	if (!long_run) retry_s = MIN(retry_s * 2, RETRY_MAX);
}

static void got_line(GObject *src, GAsyncResult *res, gpointer p)
{
	char *line = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(src), res, NULL, NULL);
	(void)p;

	if (G_DATA_INPUT_STREAM(src) != sub_in) {
		/* an old subscribe that was already given up */
		g_free(line);
		return;
	}
	if (!line) {
		subscribe_ended();
		return;
	}
	event_line(line);
	g_free(line);
	g_data_input_stream_read_line_async(sub_in, G_PRIORITY_DEFAULT, NULL, got_line, NULL);
}

static void start_subscribe(void)
{
	GSubprocessLauncher *l = launcher(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE);
	GError *err = NULL;

	sub = g_subprocess_launcher_spawn(l, &err, "pactl", "subscribe", NULL);
	g_object_unref(l);
	if (!sub) {
		g_message("pdwmbar: volume changes are not followed: %s", err->message);
		g_error_free(err);
		return;
	}
	sub_started = g_get_monotonic_time();
	sub_in = g_data_input_stream_new(g_subprocess_get_stdout_pipe(sub));
	g_data_input_stream_read_line_async(sub_in, G_PRIORITY_DEFAULT, NULL, got_line, NULL);
	/* learn the state now; after a lost server this also refreshes the blocks */
	read_state();
}

void audio_watch_start(AudioChanged cb)
{
	char *pactl;

	if (on_change) return;
	if (!(pactl = g_find_program_in_path("pactl"))) {
		g_message("pdwmbar: no pactl (libpulse): volume blocks refresh only on their signal");
		return;
	}
	g_free(pactl);
	on_change = cb;
	start_subscribe();
}
