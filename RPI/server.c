#include <ctype.h>
#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <orbis/libkernel.h>
#include <fcntl.h>
#include <sys/stat.h>

#include "server.h"
#include "console_share.h"
#include "tv.h"
#include "net.h"
#include "installer.h"
#include "pkg.h"
#include "sfo.h"
#include "http.h"
#include "util.h"
#include "dirent.h"
#include "sandbird.h"
#include "tiny-json.h"

#define CLEANUP_DAY_COUNT 3

/* How long the accept loop waits between polls when no client is connecting. */
#define SERVER_POLL_INTERVAL_US (10 * 1000)

/* Enough for the largest request any endpoint accepts. */
#define JSON_POOL_SIZE 256

/* Upper bound on a GET ?data= payload. */
#define QUERY_DATA_SIZE 2048

enum {
	METHOD_GET = 1 << 0,
	METHOD_POST = 1 << 1,
};

typedef bool handler_cb(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size);

struct handler_desc {
	const char* path;
	handler_cb* handler;
	unsigned int methods;
	bool need_partial_match;
};

union json_value_t {
	const json_t* jval;
	const char* sval;
	int64_t ival;
};

/* Parsed request body. The pool lives in the caller's frame: handlers run on
   per-connection threads, so nothing here may be static. */
struct request {
	sb_Stream* s;
	json_t pool[JSON_POOL_SIZE];
	const json_t* root;
};

#define THROW_ERROR(format, ...) \
	do { \
		kick_errorf(s, 500, "Internal server error", format, ##__VA_ARGS__); \
		goto err; \
	} while (0)

static sb_Server* s_server = NULL;
static char s_ip_address[16];
static pthread_mutex_t s_address_mutex = PTHREAD_MUTEX_INITIALIZER;
/* libhttp's CA store and diagnostic buffer are shared by install/settings. */
static pthread_mutex_t s_http_mutex = PTHREAD_MUTEX_INITIALIZER;
static int s_port = 0;
static char* s_work_dir = NULL;

static bool s_server_started = false;
static bool s_temp_files_cleaned = false;

static int event_handler(sb_Event* e);

static bool handle_api_install(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size);
static bool handle_api_uninstall(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size);
static bool handle_api_is_exists(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size);
static bool handle_api_task_action(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size);
static bool handle_api_get_task_progress(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size);
static bool handle_api_find_task(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size);
static bool handle_api_get_free_space(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size);
static bool handle_api_settings(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size);

static bool handle_static(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size);

static void set_cors_header(sb_Stream* s);
static void kick_error(sb_Stream* s, int code, const char* title, const char* error);
static void kick_errorf(sb_Stream* s, int code, const char* title, const char* format, ...);
static void kick_result_header_json(sb_Stream* s);
static void kick_error_json(sb_Stream* s, int code);

static void cleanup_temp_files(void);

static const struct handler_desc s_handlers[] = {
	{ "/static/",              &handle_static,                METHOD_GET,               true },
	{ "/api/install",          &handle_api_install,           METHOD_GET | METHOD_POST, false },
	{ "/api/uninstall_game",   &handle_api_uninstall,         METHOD_GET | METHOD_POST, false },
	{ "/api/uninstall_ac",     &handle_api_uninstall,         METHOD_GET | METHOD_POST, false },
	{ "/api/uninstall_patch",  &handle_api_uninstall,         METHOD_GET | METHOD_POST, false },
	{ "/api/uninstall_theme",  &handle_api_uninstall,         METHOD_GET | METHOD_POST, false },
	{ "/api/is_exists",        &handle_api_is_exists,         METHOD_GET | METHOD_POST, false },
	{ "/api/start_task",       &handle_api_task_action,       METHOD_GET | METHOD_POST, false },
	{ "/api/stop_task",        &handle_api_task_action,       METHOD_GET | METHOD_POST, false },
	{ "/api/pause_task",       &handle_api_task_action,       METHOD_GET | METHOD_POST, false },
	{ "/api/resume_task",      &handle_api_task_action,       METHOD_GET | METHOD_POST, false },
	{ "/api/unregister_task",  &handle_api_task_action,       METHOD_GET | METHOD_POST, false },
	{ "/api/get_task_progress",&handle_api_get_task_progress, METHOD_GET | METHOD_POST, false },
	{ "/api/find_task",        &handle_api_find_task,         METHOD_GET | METHOD_POST, false },
	{ "/api/get_free_space",   &handle_api_get_free_space,    METHOD_GET | METHOD_POST, false },
	{ "/api/settings",         &handle_api_settings,          METHOD_GET | METHOD_POST, false },
};

/* The five task endpoints differ only by the BGFT call they make. */
typedef bool bgft_task_fn(int task_id, int* error);

static const struct {
	const char* path;
	bgft_task_fn* fn;
} s_task_actions[] = {
	{ "/api/start_task",      &bgft_download_start_task },
	{ "/api/stop_task",       &bgft_download_stop_task },
	{ "/api/pause_task",      &bgft_download_pause_task },
	{ "/api/resume_task",     &bgft_download_resume_task },
	{ "/api/unregister_task", &bgft_download_unregister_task },
};

/* Likewise the four uninstall endpoints, which differ by call and id field. */
typedef bool uninstall_fn(const char* id, int* error);

static const struct {
	const char* path;
	uninstall_fn* fn;
	const char* field;
	size_t id_size;
} s_uninstall_actions[] = {
	{ "/api/uninstall_game",  &app_inst_util_uninstall_game,  "title_id",   PKG_TITLE_ID_SIZE + 1 },
	{ "/api/uninstall_ac",    &app_inst_util_uninstall_ac,    "content_id", PKG_CONTENT_ID_SIZE + 1 },
	{ "/api/uninstall_patch", &app_inst_util_uninstall_patch, "title_id",   PKG_TITLE_ID_SIZE + 1 },
	{ "/api/uninstall_theme", &app_inst_util_uninstall_theme, "content_id", PKG_CONTENT_ID_SIZE + 1 },
};

bool server_start(const char* ip_address, int port, const char* work_dir) {
	sb_Options opts;
	char port_str[16];

	if (s_server_started) {
		goto done;
	}

	if (!ip_address || strlen(ip_address) == 0 || strlen(ip_address) >= sizeof(s_ip_address)) {
		EPRINTF("Invalid IP address specified.\n");
		goto err;
	}
	strlcpy(s_ip_address, ip_address, sizeof(s_ip_address));
	s_port = port;

	if (!work_dir || strlen(work_dir) == 0) {
		EPRINTF("Empty working directory specified.\n");
		goto err_free_ip_address;
	}
	s_work_dir = strdup(work_dir);
	if (!s_work_dir) {
		EPRINTF("Unable to allocate working directory.\n");
		goto err_free_ip_address;
	}

	if (!s_temp_files_cleaned) {
		cleanup_temp_files();
		s_temp_files_cleaned = true;
	}

	memset(&opts, 0, sizeof(opts));
	{
		snprintf(port_str, sizeof(port_str), "%d", port);

		opts.port = port_str;
		opts.handler = &event_handler;
		opts.timeout = "30000";
		opts.max_lifetime = "120000";
		opts.max_request_size = "1048576";
	}

	s_server = sb_new_server(&opts);
	if (!s_server) {
		EPRINTF("Unable to initialize server.\n");
		goto err_work_dir_free;
	}

	s_server_started = true;

done:
	return true;

err_work_dir_free:
	free(s_work_dir);
	s_work_dir = NULL;

err_free_ip_address:
	s_ip_address[0] = '\0';

err:
	return false;
}

bool server_listen(void) {
	int ret;
	unsigned int network_poll = 0;
	bool connected = true;
	bool reopen_listener = false;
	char ip_address[16];

	if (!s_server_started) {
		return false;
	}

	while (s_server_started) {
		if (++network_poll >= 100) {
			bool ready = net_get_ipv4(ip_address, sizeof(ip_address)) == 0;
			network_poll = 0;
			pthread_mutex_lock(&s_address_mutex);
			bool changed = strcmp(s_ip_address, ip_address) != 0;
			strlcpy(s_ip_address, ip_address, sizeof(s_ip_address));
			pthread_mutex_unlock(&s_address_mutex);
			if (!ready && connected) {
				Notify("RPI\nNetwork disconnected. Waiting for a connection.");
			} else if (ready && (!connected || changed)) {
				Notify("RPI\nIP:     %s\nPort: %i", ip_address, s_port);
			}
			tv_network(ready ? ip_address : "", s_port);
			if (!ready) {
				sb_suspend_listener(s_server);
				reopen_listener = true;
			} else if (!connected || changed || reopen_listener) {
				char port[16];
				snprintf(port, sizeof(port), "%d", s_port);
				reopen_listener = sb_reopen_listener(s_server, NULL, port) != SB_RES_OK;
				if (reopen_listener) EPRINTF("Unable to reopen RPI listener; retrying.\n");
			}
			console_share_update(ready, changed);
			connected = ready;
		}
		/* A failure here is a connection that was accepted and then dropped,
		   because there was no memory or no room for another thread. Keep
		   serving -- the condition may be transient -- but do not let a server
		   that is turning clients away look healthy. */
		ret = connected && !reopen_listener ? sb_poll_server(s_server) : SB_RES_OK;
		if (ret != SB_RES_OK) {
			EPRINTF("sb_poll_server failed: %s\n", sb_error_str(ret));
			if (ret == SB_EBADSTATE || ret == SB_EFAILURE) {
				sb_suspend_listener(s_server);
				reopen_listener = true;
			}
		}

		if (connected) console_share_poll();

		/* The listening socket is non-blocking, so sb_poll_server returns the
		   moment nothing is waiting to be accepted. Without a pause here the
		   loop pegs a core for the lifetime of the app and starves the
		   background download it exists to supervise. The delay is only ever
		   paid on an idle server, and is imperceptible on a LAN API. */
		sceKernelUsleep(SERVER_POLL_INTERVAL_US);
	}

	return true;
}

void server_stop(void) {
	if (!s_server_started) {
		return;
	}

	console_share_stop();
	sb_close_server(s_server);
	s_server = NULL;

	free(s_work_dir);
	s_work_dir = NULL;

	s_ip_address[0] = '\0';
	s_port = 0;

	s_server_started = false;
}

/*
 * Request parsing.
 *
 * Every helper answers the client itself when it fails, so a handler only has
 * to stop what it is doing.
 */

static bool request_parse(struct request* req, sb_Stream* s, char* in_data) {
	assert(req != NULL);
	assert(s != NULL);

	req->s = s;
	memset(req->pool, 0, sizeof(req->pool));

	if (!in_data || *in_data == '\0') {
		kick_error(s, 400, "Bad request", "Missing request body");
		return false;
	}

	req->root = json_create(in_data, req->pool, ARRAY_SIZE(req->pool));
	if (!req->root) {
		kick_error(s, 400, "Bad request", "Invalid JSON format");
		return false;
	}

	return true;
}

static const json_t* request_field(struct request* req, const char* name, jsonType_t type) {
	const json_t* field;

	field = json_getProperty(req->root, name);
	if (!field) {
		kick_errorf(req->s, 400, "Bad request", "No '%s' parameter specified.", name);
		return NULL;
	}
	if (json_getType(field) != type) {
		kick_errorf(req->s, 400, "Bad request", "Invalid type for parameter '%s'.", name);
		return NULL;
	}

	return field;
}

static bool request_str(struct request* req, const char* name, const char** out) {
	const json_t* field = request_field(req, name, JSON_TEXT);

	if (!field) {
		return false;
	}

	*out = json_getValue(field);

	return true;
}

/* Copies a bounded identifier (title id, content id, ...) into a fixed buffer. */
static bool request_id(struct request* req, const char* name, char* out, size_t out_size) {
	const char* val;

	if (!request_str(req, name, &val)) {
		return false;
	}
	if (*val == '\0') {
		kick_errorf(req->s, 400, "Bad request", "Empty value for parameter '%s'.", name);
		return false;
	}

	strlcpy(out, val, out_size);

	return true;
}

static bool request_int(struct request* req, const char* name, int* out) {
	const json_t* field = request_field(req, name, JSON_INTEGER);

	if (!field) {
		return false;
	}

	*out = (int)json_getInteger(field);

	return true;
}

static bool request_task_id(struct request* req, int* out) {
	if (!request_int(req, "task_id", out)) {
		return false;
	}
	if (*out < 0) {
		kick_errorf(req->s, 400, "Bad request", "Invalid value for '%s' parameter specified.", "task_id");
		return false;
	}

	return true;
}

/* Optional boolean: absent leaves *out untouched, present but wrongly typed is
   an error. */
static bool request_bool_opt(struct request* req, const char* name, bool* out) {
	const json_t* field;

	field = json_getProperty(req->root, name);
	if (!field) {
		return true;
	}
	if (json_getType(field) != JSON_BOOLEAN) {
		kick_errorf(req->s, 400, "Bad request", "Invalid type for parameter '%s'.", name);
		return false;
	}

	*out = json_getBoolean(field);

	return true;
}

/*
 * Install.
 */

/* Shared tail of both install flavours: inspect the package, publish the
   reference JSON and hand a download task to BGFT. The caller owns piece_urls. */
static bool install_pieces(sb_Stream* s, char** piece_urls, size_t piece_count, int ssl_verify) {
	char tmp_name[32];
	char ref_pkg_json_path[1024];
	char icon0_png_path[1024];
	struct sfo* sfo = NULL;
	struct sfo_entry* sfo_entry;
	char title_entry_key[16];
	char title_name[256];
	char escaped_title_name[256 * 2 + 1];
	char content_id[PKG_CONTENT_ID_SIZE + 1];
	char content_url[256];
	char icon_path[1024];
	char error_buf[256] = {0};
	enum pkg_content_type content_type;
	const char* package_type;
	const char* package_sub_type = NULL;
	uint64_t package_size;
	bool is_patch;
	bool has_icon = false;
	int lang_id;
	int task_id = -1;
	int ret = 0;

	assert(piece_urls != NULL);
	assert(piece_count > 0);
	tv_preparing();

	memset(ref_pkg_json_path, 0, sizeof(ref_pkg_json_path));
	memset(icon0_png_path, 0, sizeof(icon0_png_path));

	if (!get_language_id(&lang_id)) {
		THROW_ERROR("Unable to get language id.");
	}

	snprintf(tmp_name, sizeof(tmp_name), "tmp_%" PRIxMAX, (uintmax_t)(s->init_time) ^ (uint32_t)(uintptr_t)s);

	snprintf(ref_pkg_json_path, sizeof(ref_pkg_json_path), "%s/%s.json", s_work_dir, tmp_name);
	snprintf(icon0_png_path, sizeof(icon0_png_path), "%s/%s.png", s_work_dir, tmp_name);

	sfo = sfo_alloc();
	if (!sfo) {
		THROW_ERROR("Unable to allocate system file object for package '%s'.", piece_urls[0]);
	}

	memset(error_buf, 0, sizeof(error_buf));
	if (!pkg_setup_prerequisites(piece_urls, piece_count, ref_pkg_json_path, sfo, icon0_png_path, &content_type, &package_size, &is_patch, &has_icon, error_buf, sizeof(error_buf), ssl_verify)) {
		rtrim(error_buf);
		if (*error_buf != '\0')
			THROW_ERROR("Unable to set up prerequisites for package '%s': %s", piece_urls[0], error_buf);
		else
			THROW_ERROR("Unable to set up prerequisites for package '%s'.", piece_urls[0]);
	}

	switch (content_type) {
		case PKG_CONTENT_TYPE_GD: package_type = "PS4GD"; break;
		case PKG_CONTENT_TYPE_AC: package_type = "PS4AC"; break;
		case PKG_CONTENT_TYPE_AL: package_type = "PS4AL"; break;
		case PKG_CONTENT_TYPE_DP: package_type = "PS4DP"; break;
		default:
			package_type = NULL;
			THROW_ERROR("Unsupported content type for package '%s'.", piece_urls[0]);
			break;
	}

	snprintf(title_entry_key, sizeof(title_entry_key), "TITLE_%02d", lang_id);
	sfo_entry = sfo_find_entry(sfo, title_entry_key);
	if (!sfo_entry) {
		strlcpy(title_entry_key, "TITLE", sizeof(title_entry_key));
		sfo_entry = sfo_find_entry(sfo, title_entry_key);
		if (!sfo_entry) {
			THROW_ERROR("Unable to get title for package '%s'.", piece_urls[0]);
		}
	}
	if (sfo_entry->format != SFO_FORMAT_STRING || sfo_entry->size < 1) {
		THROW_ERROR("Invalid format of '%s' entry in system file object for package '%s'.", title_entry_key, piece_urls[0]);
	}
	strlcpy(title_name, (const char*)sfo_entry->value, sizeof(title_name));

	if (!http_escape_json_string(escaped_title_name, sizeof(escaped_title_name), title_name)) {
		THROW_ERROR("Unable to escape title name.");
	}

	sfo_entry = sfo_find_entry(sfo, "CONTENT_ID");
	if (!sfo_entry) {
		THROW_ERROR("Unable to get content id for package '%s'.", piece_urls[0]);
	}
	if (sfo_entry->format != SFO_FORMAT_STRING || sfo_entry->size != sizeof(content_id)) {
		THROW_ERROR("Invalid format of '%s' entry in system file object for package '%s'.", "CONTENT_ID", piece_urls[0]);
	}
	strlcpy(content_id, (const char*)sfo_entry->value, sizeof(content_id));

	pthread_mutex_lock(&s_address_mutex);
	bool connected = s_ip_address[0] != '\0';
	snprintf(content_url, sizeof(content_url), "http://%s:%d/static/%s.json", s_ip_address, s_port, tmp_name);
	pthread_mutex_unlock(&s_address_mutex);
	if (!connected) {
		THROW_ERROR("Network disconnected. Reconnect and retry the install.");
	}
	snprintf(icon_path, sizeof(icon_path), "/user%s/%s.png", s_work_dir, tmp_name);

	if (bgft_download_register_package_task(content_id, content_url, title_name, has_icon ? icon_path : NULL, package_type, package_sub_type, package_size, is_patch, &task_id, &ret)) {
		if (task_id > 0) tv_task(task_id, title_name, content_id, package_size);
		else tv_failure("Package is already installed.", 0);
		kick_result_header_json(s);
		sb_writef(s, "{ \"status\": \"success\", \"task_id\": %d, \"title\": \"%s\" }\n", task_id, escaped_title_name);
	} else {
		tv_failure("Unable to register download task.", (uint32_t)ret);
		kick_error_json(s, ret);
	}

	/* The reference JSON and icon stay behind for BGFT to fetch over /static/. */

	sfo_free(sfo);

	return true;

err:
	tv_failure(*error_buf ? error_buf : "Package preparation failed. See the manager for details.", 0);
	if (strlen(ref_pkg_json_path) > 0) {
		unlink(ref_pkg_json_path);
	}
	if (strlen(icon0_png_path) > 0) {
		unlink(icon0_png_path);
	}

	if (sfo) {
		sfo_free(sfo);
	}

	return false;
}

static void free_piece_urls(char** piece_urls, size_t piece_count) {
	size_t i;

	if (!piece_urls) {
		return;
	}

	for (i = 0; i < piece_count; ++i) {
		free(piece_urls[i]);
	}
	free(piece_urls);
}

/* "direct": the client hands us the piece URLs. */
static bool handle_api_install_direct(sb_Stream* s, struct request* req, int ssl_verify) {
	const json_t* field;
	union json_value_t val, child_val;
	char** piece_urls = NULL;
	char* unescaped_url = NULL;
	size_t unescaped_url_size;
	size_t piece_count;
	size_t i;
	bool status;

	field = request_field(req, "packages", JSON_ARRAY);
	if (!field) {
		return false;
	}

	for (val.jval = json_getChild(field), piece_count = 0; val.jval != NULL; val.jval = json_getSibling(val.jval)) {
		if (json_getType(val.jval) != JSON_TEXT) {
			THROW_ERROR("Invalid type for element of parameter '%s'.", "packages");
		}
		child_val.sval = json_getValue(val.jval);
		if (strlen(child_val.sval) == 0) {
			THROW_ERROR("Empty element value of parameter '%s'.", "packages");
		}

		if (!http_unescape_uri(&unescaped_url, &unescaped_url_size, child_val.sval)) {
			THROW_ERROR("Unable to unescape element value of parameter '%s'.", "packages");
		}

		if (!starts_with(unescaped_url, "http://") && !starts_with(unescaped_url, "https://")) {
			free(unescaped_url);
			unescaped_url = NULL;
			THROW_ERROR("Unexpected element value of parameter '%s'.", "packages");
		}

		free(unescaped_url);
		unescaped_url = NULL;

		++piece_count;
	}
	if (piece_count == 0) {
		THROW_ERROR("No packages.");
	}

	piece_urls = (char**)malloc(piece_count * sizeof(*piece_urls));
	if (!piece_urls) {
		THROW_ERROR("No memory.");
	}
	memset(piece_urls, 0, piece_count * sizeof(*piece_urls));

	for (val.jval = json_getChild(field), i = 0; val.jval != NULL; val.jval = json_getSibling(val.jval)) {
		child_val.sval = json_getValue(val.jval);

		if (!http_unescape_uri(&unescaped_url, &unescaped_url_size, child_val.sval)) {
			THROW_ERROR("Unable to unescape element value of parameter '%s'.", "packages");
		}

		/* Re-encode so paths containing spaces or non-ASCII survive the trip
		   to the package host. */
		piece_urls[i] = url_encode(unescaped_url);
		free(unescaped_url);
		unescaped_url = NULL;
		if (!piece_urls[i]) {
			THROW_ERROR("No memory.");
		}
		++i;
	}

	status = install_pieces(s, piece_urls, piece_count, ssl_verify);

	free_piece_urls(piece_urls, piece_count);

	return status;

err:
	free(unescaped_url);
	free_piece_urls(piece_urls, piece_count);

	return false;
}

/* "ref_pkg_url": the piece URLs come from a reference JSON we fetch. */
static bool handle_api_install_ref_pkg_url(sb_Stream* s, struct request* req, int ssl_verify) {
	const char* url_val;
	char* unescaped_url = NULL;
	size_t unescaped_url_size;
	char** piece_urls = NULL;
	size_t piece_count = 0;
	bool status;

	if (!request_str(req, "url", &url_val)) {
		return false;
	}
	if (strlen(url_val) == 0) {
		THROW_ERROR("Empty element value of parameter '%s'.", "url");
	}

	if (!http_unescape_uri(&unescaped_url, &unescaped_url_size, url_val)) {
		THROW_ERROR("Unable to unescape element value of parameter '%s'.", "url");
	}

	if (!starts_with(unescaped_url, "http://") && !starts_with(unescaped_url, "https://")) {
		THROW_ERROR("Unexpected element value of parameter '%s'.", "url");
	}

	piece_urls = pkg_extract_piece_urls_from_ref_pkg_json(unescaped_url, &piece_count, ssl_verify);
	if (!piece_urls) {
		THROW_ERROR("Unable to extract pieces URLs for '%s'.", unescaped_url);
	}

	status = install_pieces(s, piece_urls, piece_count, ssl_verify);

	free_piece_urls(piece_urls, piece_count);
	free(unescaped_url);

	return status;

err:
	free_piece_urls(piece_urls, piece_count);
	free(unescaped_url);

	return false;
}

static bool handle_api_install(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size) {
	struct request req;
	const char* type;
	bool verify;
	int ssl_verify = HTTP_SSL_VERIFY_DEFAULT;

	assert(s != NULL);
	assert(method != NULL);
	assert(path != NULL);

	UNUSED(in_size);

	if (!request_parse(&req, s, in_data)) {
		return false;
	}

	/* Optional per-install override of the configured TLS policy, for hosts
	   with a self-signed certificate. */
	verify = (http_get_ssl_verify() == HTTP_SSL_VERIFY_ON);
	if (!request_bool_opt(&req, "ssl_verify", &verify)) {
		return false;
	}
	ssl_verify = verify ? HTTP_SSL_VERIFY_ON : HTTP_SSL_VERIFY_OFF;

	if (!request_str(&req, "type", &type)) {
		return false;
	}

	if (strcasecmp(type, "direct") == 0) {
		return handle_api_install_direct(s, &req, ssl_verify);
	}
	if (strcasecmp(type, "ref_pkg_url") == 0) {
		return handle_api_install_ref_pkg_url(s, &req, ssl_verify);
	}

	kick_errorf(s, 400, "Bad request", "Invalid type '%s'.", type);

	return false;
}

/*
 * Uninstall / query.
 */

static bool handle_api_uninstall(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size) {
	struct request req;
	char id[PKG_CONTENT_ID_SIZE + 1];
	size_t i;
	int ret;

	assert(s != NULL);
	assert(method != NULL);
	assert(path != NULL);

	UNUSED(in_size);

	for (i = 0; i < ARRAY_SIZE(s_uninstall_actions); ++i) {
		if (strcmp(path, s_uninstall_actions[i].path) == 0) {
			break;
		}
	}
	if (i == ARRAY_SIZE(s_uninstall_actions)) {
		kick_error(s, 404, "Not found", "Unknown uninstall action");
		return false;
	}

	if (!request_parse(&req, s, in_data)) {
		return false;
	}
	if (!request_id(&req, s_uninstall_actions[i].field, id, s_uninstall_actions[i].id_size)) {
		return false;
	}

	if ((*s_uninstall_actions[i].fn)(id, &ret)) {
		kick_result_header_json(s);
		sb_writef(s, "{ \"status\": \"success\" }\n");
	} else {
		kick_error_json(s, ret);
	}

	return true;
}

static bool handle_api_is_exists(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size) {
	struct request req;
	char title_id[PKG_TITLE_ID_SIZE + 1];
	unsigned long size;
	bool exists;
	int ret;

	assert(s != NULL);
	assert(method != NULL);
	assert(path != NULL);

	UNUSED(in_size);

	if (!request_parse(&req, s, in_data)) {
		return false;
	}
	if (!request_id(&req, "title_id", title_id, sizeof(title_id))) {
		return false;
	}

	if (app_inst_util_is_exists(title_id, &exists, &ret)) {
		kick_result_header_json(s);
		if (exists) {
			if (!app_inst_util_get_size(title_id, &size, &ret)) {
				size = (unsigned long)-1;
			}
			sb_writef(s, "{ \"status\": \"success\", \"exists\": \"%s\", \"size\": 0x%" PRIXMAX " }\n", exists ? "true" : "false", (uintmax_t)size);
		} else {
			sb_writef(s, "{ \"status\": \"success\", \"exists\": \"%s\" }\n", exists ? "true" : "false");
		}
	} else {
		kick_error_json(s, ret);
	}

	return true;
}

/*
 * Storage.
 */

/* Leading fields of the FreeBSD struct statfs. Only the numeric members up to
   f_ffree are read; the trailing mount-name strings are an opaque pad sized
   well above what the function writes. The SDK does not declare struct statfs,
   so the layout is spelled out here. */
struct rpi_statfs {
	uint32_t f_version;
	uint32_t f_type;
	uint64_t f_flags;
	uint64_t f_bsize;
	uint64_t f_iosize;
	uint64_t f_blocks;
	uint64_t f_bfree;
	int64_t  f_bavail;
	uint64_t f_files;
	int64_t  f_ffree;
	uint8_t  f_rest[512];
};

typedef int (*statfs_fn)(const char* path, struct rpi_statfs* buf);

/* resolve_statfs binds statfs from libkernel_sys. The raw statfs syscall is
   nulled on retail kernels (ENOSYS), but the function is exported by
   libkernel_sys.sprx, so it is loaded and looked up dynamically the same way
   Apollo and other sandboxed apps do. The pointer is cached after the first
   lookup. */
static statfs_fn resolve_statfs(void) {
	static statfs_fn cached = NULL;
	int handle;

	if (cached) {
		return cached;
	}
	handle = (int)sceKernelLoadStartModule("/system/common/lib/libkernel_sys.sprx", 0, NULL, 0, NULL, NULL);
	if (handle >= 0) {
		sceKernelDlsym(handle, "statfs", (void**)&cached);
	}
	return cached;
}

/* query_free_space reports the size of the filesystem backing path. free uses
   the blocks available to a non-privileged user (f_bavail), matching what the
   console can install into. */
static bool query_free_space(const char* path, uintmax_t* total, uintmax_t* freeb, uintmax_t* used, int* err) {
	struct rpi_statfs sb;
	statfs_fn fn;
	uint64_t used_blocks;
	int64_t avail;

	fn = resolve_statfs();
	if (!fn) {
		*err = -1;
		return false;
	}
	memset(&sb, 0, sizeof(sb));
	errno = 0;
	if (fn(path, &sb) != 0) {
		*err = errno;
		return false;
	}
	avail = sb.f_bavail < 0 ? 0 : sb.f_bavail;
	used_blocks = sb.f_blocks >= sb.f_bfree ? sb.f_blocks - sb.f_bfree : 0;
	*total = (uintmax_t)sb.f_blocks * sb.f_bsize;
	*freeb = (uintmax_t)avail * sb.f_bsize;
	*used = (uintmax_t)used_blocks * sb.f_bsize;
	return true;
}

static bool handle_api_get_free_space(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size) {
	struct request req;
	char target[256];
	uintmax_t total = 0, freeb = 0, used = 0;
	int err = 0;

	assert(s != NULL);
	assert(method != NULL);
	assert(path != NULL);

	UNUSED(in_size);

	/* The path is optional. A body-less request reports /user, the partition
	   the console installs games onto. */
	strlcpy(target, "/user", sizeof(target));
	if (in_data && *in_data != '\0') {
		const json_t* field;

		if (!request_parse(&req, s, in_data)) {
			return false;
		}
		field = json_getProperty(req.root, "path");
		if (field && json_getType(field) == JSON_TEXT) {
			const char* value = json_getValue(field);
			if (value && *value) {
				strlcpy(target, value, sizeof(target));
			}
		}
	}

	if (!query_free_space(target, &total, &freeb, &used, &err)) {
		kick_errorf(s, 500, "Internal server error", "Could not read filesystem statistics for %s (errno %d)", target, err);
		return false;
	}

	kick_result_header_json(s);
	sb_writef(s, "{ \"status\": \"success\", \"path\": \"%s\", \"total\": 0x%" PRIXMAX ", \"free\": 0x%" PRIXMAX ", \"used\": 0x%" PRIXMAX " }\n", target, total, freeb, used);

	return true;
}

/*
 * Download tasks.
 */

static bool handle_api_task_action(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size) {
	struct request req;
	int task_id;
	size_t i;
	int ret;

	assert(s != NULL);
	assert(method != NULL);
	assert(path != NULL);

	UNUSED(in_size);

	for (i = 0; i < ARRAY_SIZE(s_task_actions); ++i) {
		if (strcmp(path, s_task_actions[i].path) == 0) {
			break;
		}
	}
	if (i == ARRAY_SIZE(s_task_actions)) {
		kick_error(s, 404, "Not found", "Unknown task action");
		return false;
	}

	if (!request_parse(&req, s, in_data)) {
		return false;
	}
	if (!request_task_id(&req, &task_id)) {
		return false;
	}

	if ((*s_task_actions[i].fn)(task_id, &ret)) {
		tv_action(task_id, path);
		kick_result_header_json(s);
		sb_writef(s, "{ \"status\": \"success\" }\n");
	} else {
		kick_error_json(s, ret);
	}

	return true;
}

static bool handle_api_get_task_progress(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size) {
	struct request req;
	struct bgft_download_task_progress_info progress_info;
	int task_id;
	int ret;

	assert(s != NULL);
	assert(method != NULL);
	assert(path != NULL);

	UNUSED(in_size);

	if (!request_parse(&req, s, in_data)) {
		return false;
	}
	if (!request_task_id(&req, &task_id)) {
		return false;
	}

	if (bgft_download_get_task_progress(task_id, &progress_info, &ret)) {
		tv_task_error(task_id, (uint32_t)progress_info.error_result);
		kick_result_header_json(s);

		/* TODO: make bits field more user-friendly */
		sb_writef(s,
			"{ \"status\": \"success\", \"bits\": 0x%" PRIX32 ", \"error\": %d, \"length\": 0x%" PRIXMAX ", \"transferred\": 0x%" PRIXMAX ", \"length_total\": 0x%" PRIXMAX ", \"transferred_total\": 0x%" PRIXMAX ", \"num_index\": %" PRIu32 ", \"num_total\": %" PRIu32 ", \"rest_sec\": %" PRIu32 ", \"rest_sec_total\": %" PRIu32 ", \"preparing_percent\": %" PRId32 ", \"local_copy_percent\": %" PRId32 " }\n",
			progress_info.bits, progress_info.error_result, (uintmax_t)progress_info.length, (uintmax_t)progress_info.transferred, (uintmax_t)progress_info.length_total, (uintmax_t)progress_info.transferred_total, progress_info.num_index, progress_info.num_total, progress_info.rest_sec, progress_info.rest_sec_total, progress_info.preparing_percent, progress_info.local_copy_percent
		);
	} else {
		kick_error_json(s, ret);
	}

	return true;
}

static bool handle_api_find_task(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size) {
	struct request req;
	char content_id[PKG_CONTENT_ID_SIZE + 1];
	int sub_type;
	int task_id = -1;
	int ret;

	assert(s != NULL);
	assert(method != NULL);
	assert(path != NULL);

	UNUSED(in_size);

	if (!request_parse(&req, s, in_data)) {
		return false;
	}
	if (!request_id(&req, "content_id", content_id, sizeof(content_id))) {
		return false;
	}
	if (!request_int(&req, "sub_type", &sub_type)) {
		return false;
	}

	if (bgft_download_find_task_by_content_id(content_id, sub_type, &task_id, &ret)) {
		kick_result_header_json(s);
		sb_writef(s, "{ \"status\": \"success\", \"task_id\": %d }\n", task_id);
	} else {
		kick_error_json(s, ret);
	}

	return true;
}

/*
 * Settings.
 */

static void write_settings_json(sb_Stream* s) {
	char escaped_path[512];

	if (!http_escape_json_string(escaped_path, sizeof(escaped_path), http_get_ca_bundle_path())) {
		strlcpy(escaped_path, "", sizeof(escaped_path));
	}

	kick_result_header_json(s);
	sb_writef(s, "{ \"status\": \"success\", \"ssl_verify\": %s, \"ca_bundle\": \"%s\", \"ca_bundle_loaded\": %s }\n",
		http_get_ssl_verify() == HTTP_SSL_VERIFY_ON ? "true" : "false",
		escaped_path,
		http_has_ca_bundle() ? "true" : "false");
}

static bool handle_api_settings(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size) {
	struct request req;
	const char* ca_bundle = NULL;
	bool verify;

	assert(s != NULL);
	assert(method != NULL);
	assert(path != NULL);

	UNUSED(in_size);

	/* A GET with no payload just reports the current settings. */
	if (strcasecmp(method, "GET") == 0 && (!in_data || *in_data == '\0')) {
		write_settings_json(s);
		return true;
	}

	if (!request_parse(&req, s, in_data)) {
		return false;
	}

	verify = (http_get_ssl_verify() == HTTP_SSL_VERIFY_ON);
	if (!request_bool_opt(&req, "ssl_verify", &verify)) {
		return false;
	}
	http_set_ssl_verify(verify ? HTTP_SSL_VERIFY_ON : HTTP_SSL_VERIFY_OFF);

	if (json_getProperty(req.root, "ca_bundle")) {
		if (!request_str(&req, "ca_bundle", &ca_bundle)) {
			return false;
		}
		if (!http_load_ca_bundle(ca_bundle)) {
			THROW_ERROR("Unable to load CA bundle '%s': %s", ca_bundle, http_get_last_error());
		}
	}

	if (!http_save_config(HTTP_CONFIG_PATH)) {
		THROW_ERROR("Unable to save settings to '%s'.", HTTP_CONFIG_PATH);
	}

	write_settings_json(s);

	return true;

err:
	return false;
}

/*
 * Static files.
 */

static bool handle_static(sb_Stream* s, const char* method, const char* path, char* in_data, size_t in_size) {
	struct stat stbuf;
	const char* content_type;
	char real_path[1024];
	int ret;

	assert(s != NULL);
	assert(method != NULL);
	assert(path != NULL);

	UNUSED(in_data);
	UNUSED(in_size);

	if (!starts_with(path, "/static/") || strstr(path, ":/") || strstr(path, "..")) {
		kick_error(s, 400, "Bad request", "Invalid path");
		ret = SB_RES_OK;
		goto done;
	}
	path += strlen("/static/");

	snprintf(real_path, sizeof(real_path), "%s/%s", s_work_dir, path);

	ret = stat(real_path, &stbuf);
	if (ret < 0) {
		kick_error(s, 404, "Not found", "Page not found");
		ret = SB_RES_OK;
		goto done;
	}

	if (!S_ISREG(stbuf.st_mode)) {
		kick_error(s, 403, "Forbidden", "Access is denied");
		ret = SB_RES_OK;
		goto done;
	}

	if (ends_with_nocase(real_path, ".json")) {
		content_type = "application/json";
	} else if (ends_with_nocase(real_path, ".png")) {
		content_type = "image/png";
	} else {
		content_type = "application/octet-stream";
	}

	sb_send_status(s, 200, "OK");
	sb_send_header(s, "Connection", "close");
	sb_send_header(s, "Content-Type", content_type);

	ret = sb_send_file(s, real_path);
	if (ret) {
		kick_error(s, 500, "Internal server error", sb_error_str(ret));
		goto done;
	}

done:
	return (ret == SB_RES_OK);
}

/*
 * Responses.
 */

static void set_cors_header(sb_Stream* s) {
	sb_send_header(s, "Content-Type", "application/json");
	sb_send_header(s, "Access-Control-Allow-Origin", "*");
	sb_send_header(s, "Access-Control-Allow-Methods", "*");
	sb_send_header(s, "Access-Control-Allow-Headers", "*");
}

static void kick_error(sb_Stream* s, int code, const char* title, const char* error) {
	char escaped_error[1024];

	if (!error) {
		error = "Unknown";
	}

	sb_send_status(s, code, title);
	set_cors_header(s);
	sb_send_header(s, "Connection", "close");

	if (!http_escape_json_string(escaped_error, sizeof(escaped_error), error)) {
		strlcpy(escaped_error, "Unable to escape error string.", sizeof(escaped_error));
	}

	sb_writef(s, "{ \"status\": \"fail\", \"error\": \"%s\" }\n", escaped_error);
}

static void kick_errorf(sb_Stream* s, int code, const char* title, const char* format, ...) {
	char buf[512];
	va_list args;

	va_start(args, format);
	vsnprintf(buf, sizeof(buf), format, args);
	va_end(args);

	kick_error(s, code, title, buf);
}

static void kick_result_header_json(sb_Stream* s) {
	sb_send_status(s, 200, "OK");
	set_cors_header(s);
	sb_send_header(s, "Connection", "close");
}

static void kick_error_json(sb_Stream* s, int code) {
	kick_result_header_json(s);
	sb_writef(s, "{ \"status\": \"fail\", \"error_code\": 0x%08X }\n", code);
}

/*
 * Dispatch.
 */

static int event_handler(sb_Event* e) {
	char query_buf[QUERY_DATA_SIZE];
	const struct handler_desc* desc = NULL;
	unsigned int wanted;
	char* data = NULL;
	size_t data_size = 0;
	size_t i;

	sb_Stream* st = e->stream;
	const char* path = e->path;
	const char* method = e->method;

	if (e->type != SB_EV_REQUEST) {
		return SB_RES_OK;
	}

	if (strcasecmp(method, "OPTIONS") == 0) {
		kick_result_header_json(st);
		return SB_RES_OK;
	} else if (strcasecmp(method, "GET") == 0) {
		wanted = METHOD_GET;
	} else if (strcasecmp(method, "POST") == 0) {
		wanted = METHOD_POST;
	} else {
		kick_error(st, 400, "Bad request", "Unsupported method");
		return SB_RES_OK;
	}

	for (i = 0; i < ARRAY_SIZE(s_handlers); ++i) {
		if (!(s_handlers[i].methods & wanted)) {
			continue;
		}
		if (s_handlers[i].need_partial_match) {
			if (strstr(path, s_handlers[i].path) == path) {
				desc = &s_handlers[i];
				break;
			}
		} else if (strcmp(path, s_handlers[i].path) == 0) {
			desc = &s_handlers[i];
			break;
		}
	}
	if (!desc) {
		kick_error(st, 404, "Not found", "Unknown endpoint");
		return SB_RES_OK;
	}

	if (wanted == METHOD_POST) {
		/* data_idx is zero when the request carried no body at all. */
		if (st->data_idx > 0 && st->expected_recv_len > st->data_idx) {
			data = st->recv_buf.s + st->data_idx;
			data_size = st->expected_recv_len - st->data_idx;
		}
	} else {
		switch (sb_get_var(st, "data", query_buf, sizeof(query_buf))) {
			case SB_ESUCCESS:
				data = query_buf;
				data_size = strlen(query_buf);
				break;
			case SB_ETRUNCATED:
				kick_error(st, 400, "Bad request", "Query data too long");
				return SB_RES_OK;
			default:
				break;
		}
	}

	bool uses_http = desc->handler == handle_api_install || desc->handler == handle_api_settings;
	if (uses_http && pthread_mutex_trylock(&s_http_mutex) != 0) {
		kick_error(st, 503, "Service unavailable", "An install or settings request is in progress. Retry shortly.");
		return SB_RES_OK;
	}
	(*desc->handler)(st, method, path, data, data_size);
	if (uses_http) {
		pthread_mutex_unlock(&s_http_mutex);
	}

	return SB_RES_OK;
}

static void cleanup_temp_files(void) {
	char full_path[1024];
	char buf[8192];
	struct dirent* entry;
	OrbisKernelStat stat_buf;
	struct timespec now;
	time_t atime;
	size_t reclen;
	int dent_size;
	int fd = -1;
	int ret;

	if (!timespec_now(&now)) {
		goto err;
	}

	fd = ret = sceKernelOpen(s_work_dir, O_RDONLY, 0);
	if (ret < 0) {
		EPRINTF("sceKernelOpen failed: 0x%08X\n", ret);
		goto err;
	}

	for (;;) {
		memset(buf, 0, sizeof(buf));

		dent_size = ret = sceKernelGetdents(fd, buf, sizeof(buf));
		if (ret < 0) {
			EPRINTF("sceKernelGetdents failed: 0x%08X\n", ret);
			goto err;
		}
		if (ret == 0) {
			break;
		}
		entry = (struct dirent*)buf;

		/* Walk the bytes the kernel reported. The zeroed buffer used to act as
		   the terminator, but a directory whose last entry ends flush with the
		   end of the buffer leaves no zeroed d_fileno to stop on, and the walk
		   then reads past it. */
		while ((char*)entry + offsetof(struct dirent, d_name) <= buf + dent_size) {
			reclen = entry->d_reclen;

			/* A record that does not fit, or cannot advance the cursor, means
			   the buffer is not what we think it is; stop rather than spin. */
			if (reclen < offsetof(struct dirent, d_name) || (char*)entry + reclen > buf + dent_size) {
				break;
			}

			// #define DT_UNKNOWN 0
			// #define DT_REG 8
			if (entry->d_fileno != 0 && strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0 && entry->d_type == 8) {
				snprintf(full_path, sizeof(full_path), "%s/%s", s_work_dir, entry->d_name);

				if (starts_with(entry->d_name, "tmp_") && (ends_with(entry->d_name, ".json") || ends_with(entry->d_name, ".sfo") || ends_with(entry->d_name, ".png"))) {
					ret = sceKernelStat(full_path, &stat_buf);
					if (ret) {
						EPRINTF("sceKernelStat failed: 0x%08X\n", ret);
						goto err;
					}

					/* OrbisKernelStat is a struct stat, so st_atime is a
					   time_t rather than a timespec: compare whole seconds. */
					atime = (time_t)stat_buf.st_atime;
					if (now.tv_sec >= atime && now.tv_sec - atime >= (time_t)CLEANUP_DAY_COUNT * 24 * 60 * 60) {
						unlink(full_path);
					}
				}
			}

			entry = (struct dirent*)((char*)entry + reclen);
		}
	}

err:
	if (fd >= 0) {
		ret = sceKernelClose(fd);
		if (ret) {
			EPRINTF("sceKernelClose failed: 0x%08X\n", ret);
		}
	}
}
