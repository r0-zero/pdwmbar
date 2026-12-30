/*
 * ipc - pdwm's IPC socket: one connection that subscribes to events, and a
 * short connection per request. Reconnects every second while pdwm is away
 * (pdwm restarts itself in place, which drops the socket for a moment).
 */
#include "pdwmbar.h"

#include <gio/gunixsocketaddress.h>

static PdwmState st;
static GSocketClient *sclient;
static GSocketConnection *subconn;
static GDataInputStream *subin;
static GCancellable *subcancel;
static guint retry_id;
static gboolean synced_monitors, synced_clients;

static char *socket_path(void)
{
	const char *env = g_getenv("PDWM_SOCKET"), *dir = g_getenv("XDG_RUNTIME_DIR");

	if (env && *env) return g_strdup(env);
	if (dir && *dir) return g_build_filename(dir, "pdwm.sock", NULL);
	return g_strdup_printf("/tmp/pdwm-%u.sock", (unsigned int)getuid());
}

static GSocketAddress *socket_address(void)
{
	char *p = socket_path();
	GSocketAddress *a = g_unix_socket_address_new(p);

	g_free(p);
	return a;
}

static void client_free(gpointer p)
{
	ClientState *c = p;

	g_free(c->title);
	g_free(c->klass);
	g_free(c);
}

PdwmState *ipc_state(void)
{
	return &st;
}

const MonState *ipc_monitor(int num)
{
	guint i;

	if (!st.mons) return NULL;
	for (i = 0; i < st.mons->len; i++)
		if (g_array_index(st.mons, MonState, i).num == num)
			return &g_array_index(st.mons, MonState, i);
	return NULL;
}

const ClientState *ipc_client(gulong window)
{
	gint64 k = (gint64)window;

	return st.clients ? g_hash_table_lookup(st.clients, &k) : NULL;
}

static gint64 get_int(JsonObject *o, const char *k, gint64 def)
{
	JsonNode *n = json_object_get_member(o, k);

	if (!n || JSON_NODE_TYPE(n) != JSON_NODE_VALUE) return def;
	if (json_node_get_value_type(n) == G_TYPE_BOOLEAN) return json_node_get_boolean(n);
	if (json_node_get_value_type(n) == G_TYPE_DOUBLE) return (gint64)json_node_get_double(n);
	return json_node_get_int(n);
}

static const char *get_str(JsonObject *o, const char *k)
{
	JsonNode *n = json_object_get_member(o, k);

	if (!n || JSON_NODE_TYPE(n) != JSON_NODE_VALUE ||
	    json_node_get_value_type(n) != G_TYPE_STRING)
		return NULL;
	return json_node_get_string(n);
}

static JsonArray *get_arr(JsonObject *o, const char *k)
{
	JsonNode *n = json_object_get_member(o, k);

	return n && JSON_NODE_HOLDS_ARRAY(n) ? json_node_get_array(n) : NULL;
}

static void read_mon(MonState *m, JsonObject *o)
{
	const char *lt = get_str(o, "layout");

	m->num = (int)get_int(o, "num", 0);
	m->x = (int)get_int(o, "x", 0);
	m->y = (int)get_int(o, "y", 0);
	m->w = (int)get_int(o, "w", 0);
	m->h = (int)get_int(o, "h", 0);
	m->tags = (guint)get_int(o, "tags", 1);
	m->occupied = (guint)get_int(o, "occupied", 0);
	m->urgent = (guint)get_int(o, "urgent", 0);
	m->selected = get_int(o, "selected", 0) != 0;
	m->showbar = get_int(o, "showbar", 1) != 0;
	m->focused = (gulong)get_int(o, "focused", 0);
	g_strlcpy(m->layout, lt ? lt : "", sizeof m->layout);
}

static void store_mon(JsonObject *o)
{
	MonState m = { 0 };
	guint i;

	read_mon(&m, o);
	for (i = 0; i < st.mons->len; i++) {
		MonState *e = &g_array_index(st.mons, MonState, i);

		if (e->num == m.num) {
			*e = m;
			goto selection;
		}
	}
	g_array_append_val(st.mons, m);
selection:
	/* only one monitor is selected */
	if (m.selected)
		for (i = 0; i < st.mons->len; i++) {
			MonState *e = &g_array_index(st.mons, MonState, i);

			if (e->num != m.num) e->selected = FALSE;
		}
}

static void store_client(JsonObject *o)
{
	ClientState *c;
	gint64 w;
	const char *t, *k;

	if (!o || !(w = get_int(o, "window", 0))) return;
	t = get_str(o, "title");
	k = get_str(o, "class");
	if (!(c = g_hash_table_lookup(st.clients, &w))) {
		gint64 *key = g_new(gint64, 1);

		*key = w;
		c = g_new0(ClientState, 1);
		c->window = (gulong)w;
		g_hash_table_insert(st.clients, key, c);
	}
	g_free(c->title);
	g_free(c->klass);
	c->title = g_strdup(t ? t : "");
	c->klass = g_strdup(k ? k : "");
	c->monitor = (int)get_int(o, "monitor", 0);
}

/* ---- requests ---- */

typedef struct {
	IpcReply cb;
	gpointer data;
	char *line;
	GSocketConnection *conn;
	GDataInputStream *in;
} Req;

static void req_done(Req *r, JsonObject *reply)
{
	if (r->cb) r->cb(reply, r->data);
	if (r->in) g_object_unref(r->in);
	if (r->conn) {
		g_io_stream_close(G_IO_STREAM(r->conn), NULL, NULL);
		g_object_unref(r->conn);
	}
	g_free(r->line);
	g_free(r);
}

static void req_read(GObject *src, GAsyncResult *res, gpointer p)
{
	Req *r = p;
	char *line = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(src), res,
							       NULL, NULL);
	JsonParser *parser;
	JsonObject *o = NULL;

	if (!line) {
		req_done(r, NULL);
		return;
	}
	parser = json_parser_new();
	if (json_parser_load_from_data(parser, line, -1, NULL) &&
	    JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser)))
		o = json_node_get_object(json_parser_get_root(parser));
	if (o && !json_object_get_boolean_member_with_default(o, "ok", FALSE)) {
		const char *e = get_str(o, "error");

		g_message("pdwmbar: pdwm said no to %s: %s", r->line, e ? e : "?");
	}
	req_done(r, o);
	g_object_unref(parser);
	g_free(line);
}

static void req_connected(GObject *src, GAsyncResult *res, gpointer p)
{
	Req *r = p;
	GOutputStream *out;

	if (!(r->conn = g_socket_client_connect_finish(G_SOCKET_CLIENT(src), res, NULL))) {
		req_done(r, NULL);
		return;
	}
	out = g_io_stream_get_output_stream(G_IO_STREAM(r->conn));
	if (!g_output_stream_write_all(out, r->line, strlen(r->line), NULL, NULL, NULL) ||
	    !g_output_stream_write_all(out, "\n", 1, NULL, NULL, NULL)) {
		req_done(r, NULL);
		return;
	}
	r->in = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(r->conn)));
	g_data_input_stream_read_line_async(r->in, G_PRIORITY_DEFAULT, NULL, req_read, r);
}

void ipc_request(IpcReply cb, gpointer data, const char *fmt, ...)
{
	Req *r = g_new0(Req, 1);
	GSocketAddress *a = socket_address();
	va_list ap;

	va_start(ap, fmt);
	r->line = g_strdup_vprintf(fmt, ap);
	va_end(ap);
	r->cb = cb;
	r->data = data;
	g_socket_client_connect_async(sclient, G_SOCKET_CONNECTABLE(a), NULL, req_connected, r);
	g_object_unref(a);
}

/* ---- initial state ---- */

static void got_monitors(JsonObject *o, gpointer p)
{
	JsonArray *a;
	guint i;
	(void)p;

	if (!o) return;
	st.ntags = (int)get_int(o, "ntags", 9);
	for (i = 0; i < PDWMBAR_MAXTAGS; i++) g_clear_pointer(&st.tagnames[i], g_free);
	if ((a = get_arr(o, "tagnames"))) {
		for (i = 0; i < json_array_get_length(a) && i < PDWMBAR_MAXTAGS; i++)
			st.tagnames[i] = g_strdup(json_array_get_string_element(a, i));
		st.ntags = (int)MIN(json_array_get_length(a), PDWMBAR_MAXTAGS);
	} else {
		/* an older pdwm: counts the NULL end of tags[] too */
		st.ntags = MIN(MAX(st.ntags - 1, 1), PDWMBAR_MAXTAGS);
		for (i = 0; i < (guint)st.ntags; i++) st.tagnames[i] = g_strdup_printf("%u", i + 1);
	}
	g_ptr_array_set_size(st.layouts, 0);
	if ((a = get_arr(o, "layouts")))
		for (i = 0; i < json_array_get_length(a); i++)
			g_ptr_array_add(st.layouts, g_strdup(json_array_get_string_element(a, i)));
	g_array_set_size(st.mons, 0);
	if ((a = get_arr(o, "monitors")))
		for (i = 0; i < json_array_get_length(a); i++)
			store_mon(json_array_get_object_element(a, i));
	synced_monitors = TRUE;
	pdwmbar_pdwm_changed();
}

static void got_clients(JsonObject *o, gpointer p)
{
	JsonArray *a;
	guint i;
	(void)p;

	if (!o) return;
	g_hash_table_remove_all(st.clients);
	if ((a = get_arr(o, "clients")))
		for (i = 0; i < json_array_get_length(a); i++)
			store_client(json_array_get_object_element(a, i));
	synced_clients = TRUE;
	pdwmbar_pdwm_changed();
}

/* ---- events ---- */

static void sub_reconnect_later(void);

static void handle_event(JsonObject *o)
{
	const char *ev = get_str(o, "event");
	JsonObject *c;

	if (!ev) return;
	if (!strcmp(ev, "monitor")) {
		if ((c = json_object_get_object_member(o, "monitor"))) store_mon(c);
	} else if (!strcmp(ev, "focus") || !strcmp(ev, "manage") || !strcmp(ev, "title")) {
		JsonNode *n = json_object_get_member(o, "client");

		if (n && JSON_NODE_HOLDS_OBJECT(n)) store_client(json_node_get_object(n));
	} else if (!strcmp(ev, "unmanage")) {
		gint64 w = get_int(o, "window", 0);

		g_hash_table_remove(st.clients, &w);
	} else if (!strcmp(ev, "view")) {
		const MonState *m = ipc_monitor((int)get_int(o, "monitor", -1));

		if (m) ((MonState *)m)->tags = (guint)get_int(o, "tags", m->tags);
	} else {
		return;
	}
	pdwmbar_pdwm_changed();
}

static void sub_read(GObject *src, GAsyncResult *res, gpointer p)
{
	GError *err = NULL;
	char *line = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(src), res,
							       NULL, &err);
	JsonParser *parser;
	(void)p;

	if (!line) {
		gboolean cancelled = err && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED);

		g_clear_error(&err);
		if (!cancelled) sub_reconnect_later();
		return;
	}
	parser = json_parser_new();
	if (json_parser_load_from_data(parser, line, -1, NULL) &&
	    JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser)))
		handle_event(json_node_get_object(json_parser_get_root(parser)));
	g_object_unref(parser);
	g_free(line);
	g_data_input_stream_read_line_async(subin, G_PRIORITY_DEFAULT, subcancel, sub_read, NULL);
}

static void sub_connected(GObject *src, GAsyncResult *res, gpointer p)
{
	GOutputStream *out;
	static const char hello[] = "{\"cmd\":\"subscribe\"}\n";
	(void)p;

	if (!(subconn = g_socket_client_connect_finish(G_SOCKET_CLIENT(src), res, NULL))) {
		sub_reconnect_later();
		return;
	}
	out = g_io_stream_get_output_stream(G_IO_STREAM(subconn));
	if (!g_output_stream_write_all(out, hello, sizeof hello - 1, NULL, NULL, NULL)) {
		sub_reconnect_later();
		return;
	}
	subin = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(subconn)));
	st.connected = TRUE;
	/* the first line is subscribe's {"ok":true}; handle_event skips it */
	g_data_input_stream_read_line_async(subin, G_PRIORITY_DEFAULT, subcancel, sub_read, NULL);
	ipc_request(got_monitors, NULL, "{\"cmd\":\"list_monitors\"}");
	ipc_request(got_clients, NULL, "{\"cmd\":\"list_clients\"}");
}

static void sub_connect(void)
{
	GSocketAddress *a = socket_address();

	g_socket_client_connect_async(sclient, G_SOCKET_CONNECTABLE(a), subcancel, sub_connected,
				      NULL);
	g_object_unref(a);
}

static gboolean sub_retry(gpointer p)
{
	(void)p;
	retry_id = 0;
	sub_connect();
	return G_SOURCE_REMOVE;
}

static void sub_reconnect_later(void)
{
	gboolean was = st.connected;

	g_clear_object(&subin);
	if (subconn) {
		g_io_stream_close(G_IO_STREAM(subconn), NULL, NULL);
		g_clear_object(&subconn);
	}
	st.connected = FALSE;
	synced_monitors = synced_clients = FALSE;
	if (was) pdwmbar_pdwm_changed();
	if (!retry_id) retry_id = g_timeout_add_seconds(1, sub_retry, NULL);
}

void ipc_start(void)
{
	st.layouts = g_ptr_array_new_with_free_func(g_free);
	st.mons = g_array_new(FALSE, TRUE, sizeof(MonState));
	st.clients = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, client_free);
	sclient = g_socket_client_new();
	subcancel = g_cancellable_new();
	sub_connect();
}
