/* Assistant model socket.
 * The desk app speaks only this process. Upstream is any OpenAI-compatible
 * /v1 base: Ollama (http://127.0.0.1:11434/v1), llama.cpp server
 * (http://127.0.0.1:8080/v1), or a remote API (https://api.x.ai/v1).
 */
#include <curl/curl.h>

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define BODY_MAX (1024 * 1024)

static char g_listen_host[64] = "127.0.0.1";
static int g_listen_port = 8765;
static char g_upstream[512];
static char g_model[128];
static char g_system[512];
static char g_api_key[256];

static void
trim(char *s)
{
	char *e;
	while (*s == ' ' || *s == '\t')
		memmove(s, s + 1, strlen(s));
	e = s + strlen(s);
	while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
		*--e = '\0';
}

static void
load_key_file(const char *path)
{
	FILE *f = fopen(path, "r");
	char line[256];
	if (f == NULL)
		return;
	if (fgets(line, sizeof line, f) != NULL) {
		trim(line);
		snprintf(g_api_key, sizeof g_api_key, "%s", line);
	}
	fclose(f);
}

static void
apply_line(char *line)
{
	char *val;
	trim(line);
	if (line[0] == '\0' || line[0] == '#')
		return;
	val = line;
	while (*val && *val != ' ' && *val != '\t')
		val++;
	if (*val) {
		*val++ = '\0';
		trim(val);
	}
	if (strcmp(line, "listen") == 0) {
		char *colon = strrchr(val, ':');
		if (colon != NULL && colon != val) {
			*colon = '\0';
			snprintf(g_listen_host, sizeof g_listen_host, "%s", val);
			g_listen_port = atoi(colon + 1);
		}
	} else if (strcmp(line, "upstream") == 0) {
		snprintf(g_upstream, sizeof g_upstream, "%s", val);
	} else if (strcmp(line, "model") == 0) {
		snprintf(g_model, sizeof g_model, "%s", val);
	} else if (strcmp(line, "system") == 0) {
		snprintf(g_system, sizeof g_system, "%s", val);
	} else if (strcmp(line, "api_key") == 0) {
		snprintf(g_api_key, sizeof g_api_key, "%s", val);
	} else if (strcmp(line, "api_key_file") == 0) {
		load_key_file(val);
	}
}

static void
load_config(const char *path)
{
	FILE *f;
	char line[1024];
	if (path == NULL || path[0] == '\0')
		return;
	f = fopen(path, "r");
	if (f == NULL)
		return;
	while (fgets(line, sizeof line, f) != NULL)
		apply_line(line);
	fclose(f);
}

static void
strip_slash(char *s)
{
	size_t n = strlen(s);
	while (n > 0 && s[n - 1] == '/')
		s[--n] = '\0';
}

static int
contains(const char *hay, const char *needle)
{
	return hay != NULL && needle != NULL && strstr(hay, needle) != NULL;
}

static char *
json_escape(const char *s)
{
	size_t n = 0;
	const char *p;
	char *out, *w;
	for (p = s; *p; p++) {
		if (*p == '"' || *p == '\\' || *p == '\n' || *p == '\r')
			n += 2;
		else
			n += 1;
	}
	out = malloc(n + 1);
	if (out == NULL)
		return NULL;
	w = out;
	for (p = s; *p; p++) {
		if (*p == '"' || *p == '\\') {
			*w++ = '\\';
			*w++ = *p;
		} else if (*p == '\n') {
			*w++ = '\\';
			*w++ = 'n';
		} else if (*p == '\r') {
			*w++ = '\\';
			*w++ = 'r';
		} else {
			*w++ = *p;
		}
	}
	*w = '\0';
	return out;
}

/* Insert the configured model and system prompt. The client body stays
 * an OpenAI chat request. A client that already names a model or a
 * system role is left alone on that field. */
static char *
prepare_body(const char *in)
{
	const char *messages;
	char *model = NULL;
	char *system = NULL;
	char *out;
	size_t cap;
	int has_model = contains(in, "\"model\"");
	int has_system = contains(in, "\"role\":\"system\"")
		|| contains(in, "\"role\": \"system\"");

	messages = strstr(in, "\"messages\"");
	if (g_model[0] != '\0')
		model = json_escape(g_model);
	if (g_system[0] != '\0' && !has_system)
		system = json_escape(g_system);
	cap = strlen(in) + 1024
		+ (model ? strlen(model) : 0)
		+ (system ? strlen(system) : 0);
	out = malloc(cap);
	if (out == NULL) {
		free(model);
		free(system);
		return NULL;
	}
	if (messages == NULL) {
		snprintf(out, cap, "%s", in);
	} else if (has_model && system == NULL) {
		snprintf(out, cap, "%s", in);
	} else {
		size_t head = (size_t)(messages - in);
		const char *rest = messages;
		char *w = out;
		memcpy(w, in, head);
		w += head;
		if (!has_model && model != NULL) {
			w += sprintf(w, "\"model\":\"%s\",", model);
		}
		if (system != NULL) {
			const char *bracket = strchr(rest, '[');
			if (bracket != NULL) {
				size_t pre = (size_t)(bracket + 1 - rest);
				memcpy(w, rest, pre);
				w += pre;
				w += sprintf(w,
					"{\"role\":\"system\",\"content\":\"%s\"},",
					system);
				snprintf(w, cap - (size_t)(w - out), "%s", bracket + 1);
			} else {
				snprintf(w, cap - (size_t)(w - out), "%s", rest);
			}
		} else {
			snprintf(w, cap - (size_t)(w - out), "%s", rest);
		}
	}
	free(model);
	free(system);
	return out;
}

struct sink {
	char *data;
	size_t len;
	size_t cap;
	int overflow;
};

__attribute__((unused))
static size_t
sink_write(char *ptr, size_t size, size_t nmemb, void *user)
{
	struct sink *s = user;
	size_t n = size * nmemb;
	if (s->len + n + 1 > s->cap) {
		s->overflow = 1;
		return 0;
	}
	memcpy(s->data + s->len, ptr, n);
	s->len += n;
	s->data[s->len] = '\0';
	return n;
}

/* Kept so a later reader can see the old proxy. handle() does not call it.
 * The door does not open the model port. */
__attribute__((unused))
static int
upstream_call(const char *path, const char *body, long *code, struct sink *out, char *err, size_t err_n)
{
	CURL *curl;
	struct curl_slist *hdr = NULL;
	char url[700];
	char auth[320];
	CURLcode rc;

	if (g_upstream[0] == '\0') {
		snprintf(err, err_n, "no upstream configured");
		*code = 0;
		return -1;
	}
	snprintf(url, sizeof url, "%s%s", g_upstream, path);
	curl = curl_easy_init();
	if (curl == NULL) {
		snprintf(err, err_n, "curl init failed");
		return -1;
	}
	hdr = curl_slist_append(hdr, "Content-Type: application/json");
	hdr = curl_slist_append(hdr, "Accept: application/json");
	if (g_api_key[0] != '\0') {
		snprintf(auth, sizeof auth, "Authorization: Bearer %s", g_api_key);
		hdr = curl_slist_append(hdr, auth);
	}
	curl_easy_setopt(curl, CURLOPT_URL, url);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdr);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, sink_write);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, out);
	if (body != NULL) {
		curl_easy_setopt(curl, CURLOPT_POST, 1L);
		curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
		curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)strlen(body));
	}
	rc = curl_easy_perform(curl);
	if (rc != CURLE_OK) {
		snprintf(err, err_n, "%s", curl_easy_strerror(rc));
		curl_slist_free_all(hdr);
		curl_easy_cleanup(curl);
		return -1;
	}
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, code);
	curl_slist_free_all(hdr);
	curl_easy_cleanup(curl);
	return 0;
}

static void
send_all(int fd, const char *data, size_t n)
{
	size_t off = 0;
	while (off < n) {
		ssize_t w = write(fd, data + off, n - off);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return;
		}
		if (w == 0)
			return;
		off += (size_t)w;
	}
}

static void
reply_json(int fd, int code, const char *json)
{
	char hdr[256];
	int n = snprintf(hdr, sizeof hdr,
		"HTTP/1.1 %d %s\r\n"
		"Content-Type: application/json\r\n"
		"Content-Length: %zu\r\n"
		"Connection: close\r\n"
		"\r\n",
		code, code == 200 ? "OK" : "Error", strlen(json));
	send_all(fd, hdr, (size_t)n);
	send_all(fd, json, strlen(json));
}

static void
reply_raw(int fd, long code, const char *body)
{
	char hdr[256];
	const char *text = body != NULL ? body : "";
	int n = snprintf(hdr, sizeof hdr,
		"HTTP/1.1 %ld %s\r\n"
		"Content-Type: application/json\r\n"
		"Content-Length: %zu\r\n"
		"Connection: close\r\n"
		"\r\n",
		code, code >= 200 && code < 300 ? "OK" : "Error", strlen(text));
	send_all(fd, hdr, (size_t)n);
	send_all(fd, text, strlen(text));
}

static int
read_request(int fd, char **method, char **path, char **body)
{
	char *buf = malloc(BODY_MAX);
	size_t n = 0;
	char *hdr_end = NULL;
	long len = 0;
	char *line;
	if (buf == NULL)
		return -1;
	while (n + 1 < BODY_MAX && hdr_end == NULL) {
		ssize_t r = read(fd, buf + n, BODY_MAX - 1 - n);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			free(buf);
			return -1;
		}
		if (r == 0)
			break;
		n += (size_t)r;
		buf[n] = '\0';
		hdr_end = strstr(buf, "\r\n\r\n");
	}
	if (hdr_end == NULL) {
		free(buf);
		return -1;
	}
	*hdr_end = '\0';
	/* Find Content-Length before the request line is split. Those
	 * splits plant a NUL after the method, and strstr would stop there. */
	line = strstr(buf, "Content-Length:");
	if (line == NULL)
		line = strstr(buf, "content-length:");
	if (line != NULL)
		len = strtol(line + strlen("Content-Length:"), NULL, 10);
	line = buf;
	*method = line;
	while (*line && *line != ' ')
		line++;
	if (*line == ' ')
		*line++ = '\0';
	*path = line;
	while (*line && *line != ' ')
		line++;
	*line = '\0';
	if (len < 0 || len > BODY_MAX - 1) {
		free(buf);
		return -1;
	}
	{
		char *have = hdr_end + 4;
		size_t got = n - (size_t)(have - buf);
		*body = malloc((size_t)len + 1);
		if (*body == NULL) {
			free(buf);
			return -1;
		}
		if (got > (size_t)len)
			got = (size_t)len;
		memcpy(*body, have, got);
		while (got < (size_t)len) {
			ssize_t r = read(fd, *body + got, (size_t)len - got);
			if (r < 0) {
				if (errno == EINTR)
					continue;
				free(*body);
				free(buf);
				return -1;
			}
			if (r == 0)
				break;
			got += (size_t)r;
		}
		(*body)[got] = '\0';
	}
	/* method and path point into buf. Duplicate them before free. */
	{
		char *m = strdup(*method);
		char *p = strdup(*path);
		free(buf);
		if (m == NULL || p == NULL) {
			free(m);
			free(p);
			free(*body);
			return -1;
		}
		*method = m;
		*path = p;
	}
	return 0;
}

/* Forward one prepared chat body to this user's assistant-host socket.
 * The door does not open 8080 or 11434. */
static int
host_exchange(const char *body, struct sink *out, char *err, size_t err_n)
{
	const char *home = getenv("HOME");
	char path[512];
	int fd;
	struct sockaddr_un addr;
	unsigned char hdr[4];
	size_t n;
	size_t off;
	unsigned char rh[4];
	size_t rn;

	if (home == NULL || home[0] != '/') {
		snprintf(err, err_n, "assistant-host is not running");
		return -1;
	}
	snprintf(path, sizeof path, "%s/.config/kanso/assistant/session/host.sock", home);
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) {
		snprintf(err, err_n, "assistant-host is not running");
		return -1;
	}
	memset(&addr, 0, sizeof addr);
	addr.sun_family = AF_UNIX;
	if (strlen(path) >= sizeof addr.sun_path) {
		close(fd);
		snprintf(err, err_n, "assistant-host is not running");
		return -1;
	}
	memcpy(addr.sun_path, path, strlen(path) + 1);
	if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
		close(fd);
		snprintf(err, err_n, "assistant-host is not running");
		return -1;
	}
	n = strlen(body);
	if (n == 0 || n > BODY_MAX) {
		close(fd);
		snprintf(err, err_n, "bad request");
		return -1;
	}
	hdr[0] = (unsigned char)((n >> 24) & 255);
	hdr[1] = (unsigned char)((n >> 16) & 255);
	hdr[2] = (unsigned char)((n >> 8) & 255);
	hdr[3] = (unsigned char)(n & 255);
	off = 0;
	while (off < 4) {
		ssize_t w = write(fd, hdr + off, 4 - off);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0) {
			close(fd);
			snprintf(err, err_n, "assistant-host is not running");
			return -1;
		}
		off += (size_t)w;
	}
	off = 0;
	while (off < n) {
		ssize_t w = write(fd, body + off, n - off);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0) {
			close(fd);
			snprintf(err, err_n, "assistant-host is not running");
			return -1;
		}
		off += (size_t)w;
	}
	off = 0;
	while (off < 4) {
		ssize_t r = read(fd, rh + off, 4 - off);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0) {
			close(fd);
			snprintf(err, err_n, "assistant-host is not running");
			return -1;
		}
		off += (size_t)r;
	}
	rn = ((size_t)rh[0] << 24) | ((size_t)rh[1] << 16)
		| ((size_t)rh[2] << 8) | (size_t)rh[3];
	if (rn == 0 || rn + 1 > out->cap) {
		close(fd);
		snprintf(err, err_n, "assistant-host is not running");
		return -1;
	}
	off = 0;
	while (off < rn) {
		ssize_t r = read(fd, out->data + off, rn - off);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0) {
			close(fd);
			snprintf(err, err_n, "assistant-host is not running");
			return -1;
		}
		off += (size_t)r;
	}
	out->data[rn] = '\0';
	out->len = rn;
	close(fd);
	return 0;
}

static void
handle(int fd)
{
	char *method = NULL;
	char *path = NULL;
	char *body = NULL;
	char err[256];
	struct sink out;

	if (read_request(fd, &method, &path, &body) != 0) {
		reply_json(fd, 400, "{\"error\":{\"message\":\"bad request\",\"type\":\"assistant_api\"}}");
		return;
	}
	memset(&out, 0, sizeof out);
	out.cap = BODY_MAX;
	out.data = malloc(out.cap);
	if (out.data == NULL) {
		reply_json(fd, 500, "{\"error\":{\"message\":\"out of memory\",\"type\":\"assistant_api\"}}");
		goto done;
	}
	out.data[0] = '\0';
	err[0] = '\0';

	if (strcmp(method, "GET") == 0 && strcmp(path, "/v1/health") == 0) {
		char json[900];
		snprintf(json, sizeof json,
			"{\"ok\":true,\"ready\":%s,\"listen\":\"%s:%d\","
			"\"upstream\":\"%s\",\"model\":\"%s\",\"key\":%s}",
			g_upstream[0] ? "true" : "false",
			g_listen_host, g_listen_port,
			g_upstream, g_model,
			g_api_key[0] ? "true" : "false");
		reply_json(fd, 200, json);
	} else if (strcmp(method, "GET") == 0 && strcmp(path, "/v1/models") == 0) {
		if (g_upstream[0] == '\0') {
			reply_json(fd, 503, "{\"error\":{\"message\":\"no upstream configured\",\"type\":\"assistant_upstream\"}}");
		} else {
			char json[400];
			const char *id = g_model[0] ? g_model : "assistant";
			snprintf(json, sizeof json,
				"{\"object\":\"list\",\"data\":[{\"id\":\"%s\",\"object\":\"model\",\"owned_by\":\"assistant\"}]}",
				id);
			reply_json(fd, 200, json);
		}
	} else if (strcmp(method, "POST") == 0
		&& strcmp(path, "/v1/chat/completions") == 0) {
		char *sent = prepare_body(body != NULL ? body : "{}");
		if (sent == NULL) {
			reply_json(fd, 500, "{\"error\":{\"message\":\"out of memory\",\"type\":\"assistant_api\"}}");
		} else if (g_upstream[0] == '\0') {
			reply_json(fd, 503, "{\"error\":{\"message\":\"no upstream configured\",\"type\":\"assistant_upstream\"}}");
		} else if (host_exchange(sent, &out, err, sizeof err) != 0) {
			char json[400];
			snprintf(json, sizeof json,
				"{\"error\":{\"message\":\"%s\",\"type\":\"assistant_api\"}}",
				err);
			reply_json(fd, 503, json);
		} else if (strstr(out.data, "assistant_upstream") != NULL) {
			reply_json(fd, 503, out.data);
		} else {
			reply_raw(fd, 200, out.data);
		}
		free(sent);
	} else {
		reply_json(fd, 404, "{\"error\":{\"message\":\"not found\",\"type\":\"assistant_api\"}}");
	}
done:
	free(out.data);
	free(method);
	free(path);
	free(body);
}

int
main(int argc, char **argv)
{
	const char *config = NULL;
	int i;
	int srv, on = 1;
	struct sockaddr_in addr;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-c") == 0 && i + 1 < argc)
			config = argv[++i];
	}
	if (config == NULL)
		config = getenv("ASSISTANT_CONFIG");
	if (config != NULL)
		load_config(config);
	else {
		load_config("/usr/share/kanso/assistant/server.conf");
		{
			const char *home = getenv("HOME");
			char home_conf[512];
			if (home != NULL && home[0] == '/') {
				snprintf(home_conf, sizeof home_conf,
					"%s/.config/kanso/assistant/server.conf", home);
				load_config(home_conf);
			}
		}
		load_config("/boot/home/config/settings/Assistant/server.conf");
	}
	strip_slash(g_upstream);
	if (g_listen_port <= 0 || g_listen_port > 65535) {
		fprintf(stderr, "assistant-api: bad listen port\n");
		return 1;
	}

	srv = socket(AF_INET, SOCK_STREAM, 0);
	if (srv < 0) {
		perror("socket");
		return 1;
	}
	setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
	memset(&addr, 0, sizeof addr);
	addr.sin_family = AF_INET;
	addr.sin_port = htons((uint16_t)g_listen_port);
	if (inet_pton(AF_INET, g_listen_host, &addr.sin_addr) != 1) {
		fprintf(stderr, "assistant-api: bad listen host\n");
		return 1;
	}
	if (bind(srv, (struct sockaddr *)&addr, sizeof addr) != 0) {
		perror("bind");
		return 1;
	}
	if (listen(srv, 4) != 0) {
		perror("listen");
		return 1;
	}
	fprintf(stderr, "assistant-api listening on %s:%d upstream %s model %s\n",
		g_listen_host, g_listen_port,
		g_upstream[0] ? g_upstream : "(none)",
		g_model[0] ? g_model : "(none)");
	for (;;) {
		int fd = accept(srv, NULL, NULL);
		if (fd < 0) {
			if (errno == EINTR)
				continue;
			perror("accept");
			return 1;
		}
		handle(fd);
		close(fd);
	}
}
