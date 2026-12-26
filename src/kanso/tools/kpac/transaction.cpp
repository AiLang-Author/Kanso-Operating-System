#include "transaction.h"

#include "kpac.h"

#include <curl/curl.h>
#include <openssl/evp.h>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <termios.h>
#include <unistd.h>

#include <string>
#include <utility>
#include <vector>

namespace {

struct Cur {
	const char *s;
	size_t n;
	size_t i;
};

struct PkgId {
	std::string name;
	std::string version;
};

void
skip_ws(Cur *c)
{
	while (c->i < c->n) {
		char ch = c->s[c->i];
		if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r')
			break;
		c->i++;
	}
}

int
eat_ch(Cur *c, char expect)
{
	skip_ws(c);
	if (c->i >= c->n || c->s[c->i] != expect)
		return 0;
	c->i++;
	return 1;
}

int
at_ch(Cur *c, char expect)
{
	skip_ws(c);
	return c->i < c->n && c->s[c->i] == expect;
}

int
read_string(Cur *c, std::string *out)
{
	skip_ws(c);
	if (c->i >= c->n || c->s[c->i] != '"')
		return 0;
	c->i++;
	if (out != nullptr)
		out->clear();
	int plain = 1;
	while (c->i < c->n) {
		unsigned char ch = (unsigned char)c->s[c->i++];
		if (ch == '"') {
			if (out != nullptr && !plain)
				out->clear();
			return 1;
		}
		if (ch == '\\') {
			plain = 0;
			if (c->i >= c->n)
				return 0;
			char esc = c->s[c->i++];
			if (esc == 'u') {
				if (c->i + 4 > c->n)
					return 0;
				c->i += 4;
			} else if (esc != '"' && esc != '\\' && esc != '/'
				&& esc != 'b' && esc != 'f' && esc != 'n'
				&& esc != 'r' && esc != 't')
				return 0;
			continue;
		}
		if (ch < 0x20)
			return 0;
		if (out != nullptr && plain)
			out->push_back((char)ch);
	}
	return 0;
}

int
skip_number(Cur *c)
{
	skip_ws(c);
	if (c->i < c->n && c->s[c->i] == '-')
		c->i++;
	if (c->i >= c->n || c->s[c->i] < '0' || c->s[c->i] > '9')
		return 0;
	while (c->i < c->n && c->s[c->i] >= '0' && c->s[c->i] <= '9')
		c->i++;
	if (c->i < c->n && c->s[c->i] == '.') {
		c->i++;
		while (c->i < c->n && c->s[c->i] >= '0' && c->s[c->i] <= '9')
			c->i++;
	}
	if (c->i < c->n && (c->s[c->i] == 'e' || c->s[c->i] == 'E')) {
		c->i++;
		if (c->i < c->n && (c->s[c->i] == '+' || c->s[c->i] == '-'))
			c->i++;
		while (c->i < c->n && c->s[c->i] >= '0' && c->s[c->i] <= '9')
			c->i++;
	}
	return 1;
}

int
skip_lit(Cur *c, const char *lit)
{
	skip_ws(c);
	size_t n = strlen(lit);
	if (c->i + n > c->n || memcmp(c->s + c->i, lit, n) != 0)
		return 0;
	c->i += n;
	return 1;
}

int skip_value(Cur *c, int depth);

int
skip_object(Cur *c, int depth)
{
	if (!eat_ch(c, '{'))
		return 0;
	if (at_ch(c, '}'))
		return eat_ch(c, '}');
	for (;;) {
		if (!read_string(c, nullptr) || !eat_ch(c, ':')
			|| !skip_value(c, depth + 1))
			return 0;
		if (at_ch(c, '}'))
			return eat_ch(c, '}');
		if (!eat_ch(c, ','))
			return 0;
	}
}

int
skip_array(Cur *c, int depth)
{
	if (!eat_ch(c, '['))
		return 0;
	if (at_ch(c, ']'))
		return eat_ch(c, ']');
	for (;;) {
		if (!skip_value(c, depth + 1))
			return 0;
		if (at_ch(c, ']'))
			return eat_ch(c, ']');
		if (!eat_ch(c, ','))
			return 0;
	}
}

int
skip_value(Cur *c, int depth)
{
	if (depth > 8)
		return 0;
	skip_ws(c);
	if (c->i >= c->n)
		return 0;
	char ch = c->s[c->i];
	if (ch == '"')
		return read_string(c, nullptr);
	if (ch == '{')
		return skip_object(c, depth);
	if (ch == '[')
		return skip_array(c, depth);
	if (ch == 't')
		return skip_lit(c, "true");
	if (ch == 'f')
		return skip_lit(c, "false");
	if (ch == 'n')
		return skip_lit(c, "null");
	return skip_number(c);
}

int
read_package(Cur *c, PkgId *id)
{
	id->name.clear();
	id->version.clear();
	if (!eat_ch(c, '{'))
		return 0;
	if (at_ch(c, '}'))
		return eat_ch(c, '}');
	for (;;) {
		std::string key;
		if (!read_string(c, &key) || !eat_ch(c, ':'))
			return 0;
		if (key == "name" || key == "version") {
			std::string val;
			if (!read_string(c, &val))
				return 0;
			if (key == "name")
				id->name = val;
			else
				id->version = val;
		} else if (!skip_value(c, 1))
			return 0;
		if (at_ch(c, '}'))
			return eat_ch(c, '}');
		if (!eat_ch(c, ','))
			return 0;
	}
}

int
open_packages(const char *json, size_t n, Cur *c)
{
	c->s = json;
	c->n = n;
	c->i = 0;
	if (json == nullptr || !eat_ch(c, '{'))
		return 0;
	if (at_ch(c, '}'))
		return 0;
	for (;;) {
		std::string key;
		if (!read_string(c, &key) || !eat_ch(c, ':'))
			return 0;
		if (key == "packages")
			return eat_ch(c, '[');
		if (!skip_value(c, 1))
			return 0;
		if (at_ch(c, '}'))
			return 0;
		if (!eat_ch(c, ','))
			return 0;
	}
}

int
usage(void)
{
	fprintf(stderr, "kpac: usage\n");
	return KPAC_ERR_USAGE;
}

int
say(const char *msg)
{
	fprintf(stderr, "kpac: %s\n", msg);
	return KPAC_ERR_IO;
}

int
token_ok(const char *s, size_t max)
{
	if (s == nullptr || s[0] == '\0')
		return 0;
	size_t n = strlen(s);
	if (n > max)
		return 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
			|| (c >= '0' && c <= '9') || c == '_' || c == '.'
			|| c == ':' || c == '/' || c == '+' || c == '-')
			continue;
		return 0;
	}
	return 1;
}

int
user_ok(const char *s)
{
	if (s == nullptr)
		return 0;
	size_t n = strlen(s);
	if (n < 1 || n > 32)
		return 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
			|| (c >= '0' && c <= '9') || c == '_')
			continue;
		return 0;
	}
	return 1;
}

int
pkg_name_ok(const char *s)
{
	if (!token_ok(s, 128))
		return 0;
	unsigned char c = (unsigned char)s[0];
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
		|| (c >= '0' && c <= '9');
}

int
verb_op(const char *s)
{
	if (strcmp(s, "install") == 0)
		return KPAC_SOLV_JOB_INSTALL;
	if (strcmp(s, "remove") == 0)
		return KPAC_SOLV_JOB_REMOVE;
	if (strcmp(s, "update") == 0)
		return KPAC_SOLV_JOB_UPDATE;
	return 0;
}

const char *
job_word(int op)
{
	if (op == KPAC_SOLV_JOB_INSTALL)
		return "install";
	if (op == KPAC_SOLV_JOB_REMOVE)
		return "remove";
	if (op == KPAC_SOLV_JOB_UPDATE)
		return "update";
	return nullptr;
}

int
is_file_arg(const char *arg)
{
	if (arg == nullptr)
		return 0;
	if (strchr(arg, '/') != nullptr)
		return 1;
	size_t n = strlen(arg);
	if (n >= 5 && strcmp(arg + n - 5, ".kpac") == 0)
		return 1;
	struct stat st;
	if (stat(arg, &st) == 0 && S_ISREG(st.st_mode))
		return 1;
	return 0;
}

const char *
kind_word(uint8_t kind)
{
	switch (kind) {
	case 1:
		return "provides";
	case 2:
		return "requires";
	case 3:
		return "conflicts";
	case 4:
		return "replaces";
	case 5:
		return "supplements";
	default:
		return nullptr;
	}
}

const char *
op_word(uint8_t op)
{
	switch (op) {
	case 1:
		return "=";
	case 2:
		return ">=";
	case 3:
		return ">";
	case 4:
		return "<=";
	case 5:
		return "<";
	case 6:
		return "!=";
	default:
		return nullptr;
	}
}

int
hex_sha(const unsigned char md[32], char out[65])
{
	static const char *hex = "0123456789abcdef";
	for (int i = 0; i < 32; i++) {
		out[i * 2] = hex[md[i] >> 4];
		out[i * 2 + 1] = hex[md[i] & 0xf];
	}
	out[64] = '\0';
	return 0;
}

int
sha256_fd(int fd, char out[65])
{
	EVP_MD_CTX *ctx = EVP_MD_CTX_new();
	if (ctx == nullptr)
		return -1;
	if (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1) {
		EVP_MD_CTX_free(ctx);
		return -1;
	}
	unsigned char buf[8192];
	off_t at = 0;
	for (;;) {
		ssize_t n = pread(fd, buf, sizeof(buf), at);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			EVP_MD_CTX_free(ctx);
			return -1;
		}
		if (n == 0)
			break;
		at += n;
		if (EVP_DigestUpdate(ctx, buf, (size_t)n) != 1) {
			EVP_MD_CTX_free(ctx);
			return -1;
		}
	}
	unsigned char md[32];
	unsigned int md_n = 0;
	int ok = EVP_DigestFinal_ex(ctx, md, &md_n);
	EVP_MD_CTX_free(ctx);
	if (ok != 1 || md_n != 32)
		return -1;
	if (lseek(fd, 0, SEEK_SET) < 0)
		return -1;
	return hex_sha(md, out);
}

int
sha256_file(const char *path, char out[65], uint64_t *size)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		close(fd);
		return -1;
	}
	if (size != nullptr)
		*size = (uint64_t)st.st_size;
	if (lseek(fd, 0, SEEK_SET) < 0) {
		close(fd);
		return -1;
	}
	int rc = sha256_fd(fd, out);
	close(fd);
	return rc;
}

int
sha_eq(const char *got, const char *want)
{
	if (got == nullptr || want == nullptr || strlen(want) != 64)
		return 0;
	for (int i = 0; i < 64; i++) {
		char a = got[i];
		char b = want[i];
		if (a >= 'A' && a <= 'F')
			a = (char)(a - 'A' + 'a');
		if (b >= 'A' && b <= 'F')
			b = (char)(b - 'A' + 'a');
		if (a != b)
			return 0;
	}
	return 1;
}

void
json_escape_ok_append(std::string *out, const char *s)
{
	out->push_back('"');
	out->append(s);
	out->push_back('"');
}

int
append_deps(std::string *out, const kpac *pkg, uint8_t kind, int *first)
{
	const char *word = kind_word(kind);
	if (word == nullptr)
		return -1;
	std::string body;
	int any = 0;
	uint32_t n = kpac_resolvable_count(pkg);
	for (uint32_t i = 0; i < n; i++) {
		kpac_resolvable dep;
		memset(&dep, 0, sizeof(dep));
		if (kpac_resolvable_at(pkg, i, &dep) != KPAC_OK)
			return -1;
		if (dep.kind != kind)
			continue;
		const char *op = op_word(dep.op);
		if (op == nullptr || !token_ok(dep.name, 128)
			|| !token_ok(dep.version, 128))
			return -1;
		if (any)
			body.append(",");
		any = 1;
		body.append("{\"name\":");
		json_escape_ok_append(&body, dep.name);
		body.append(",\"op\":");
		json_escape_ok_append(&body, op);
		body.append(",\"version\":");
		json_escape_ok_append(&body, dep.version);
		body.push_back('}');
	}
	if (!any)
		return 0;
	if (!*first)
		out->push_back(',');
	*first = 0;
	out->push_back('"');
	out->append(word);
	out->append("\":[");
	out->append(body);
	out->push_back(']');
	return 0;
}

int
local_object(const char *path, std::string *object, std::string *name,
	std::string *version)
{
	char sha[65];
	uint64_t size = 0;
	if (sha256_file(path, sha, &size) != 0)
		return -1;
	kpac *pkg = nullptr;
	if (kpac_open(path, &pkg) != KPAC_OK)
		return -1;
	const kpac_identity *id = kpac_get_identity(pkg);
	if (id == nullptr || !pkg_name_ok(id->name) || !token_ok(id->version, 128)) {
		kpac_close(pkg);
		return -1;
	}
	const char *base = strrchr(path, '/');
	base = base == nullptr ? path : base + 1;
	if (!token_ok(base, 128))
		base = "local.kpac";
	*name = id->name;
	*version = id->version;
	object->clear();
	object->append("{\"name\":");
	json_escape_ok_append(object, id->name);
	object->append(",\"version\":");
	json_escape_ok_append(object, id->version);
	object->append(",\"filename\":");
	json_escape_ok_append(object, base);
	object->append(",\"sha256\":");
	json_escape_ok_append(object, sha);
	char size_buf[32];
	snprintf(size_buf, sizeof(size_buf), "%llu", (unsigned long long)size);
	object->append(",\"size_bytes\":");
	object->append(size_buf);
	int first = 0;
	for (uint8_t kind = 1; kind <= 5; kind++) {
		if (append_deps(object, pkg, kind, &first) != 0) {
			kpac_close(pkg);
			return -1;
		}
	}
	object->push_back('}');
	kpac_close(pkg);
	return 0;
}

int
depot_url(const char *url)
{
	if (url == nullptr)
		return 0;
	const char *scheme = "https://";
	size_t i = 0;
	for (; scheme[i] != '\0'; i++) {
		char ch = url[i];
		if (ch >= 'A' && ch <= 'Z')
			ch = (char)(ch - 'A' + 'a');
		if (ch != scheme[i])
			return 0;
	}
	const char *host = url + i;
	const char *p = host;
	while (*p != '\0' && *p != '/' && *p != '?' && *p != '#' && *p != ':') {
		if (*p == '@' || *p == '\\' || *p == ' ')
			return 0;
		p++;
	}
	const char *expect = "kansoos.com";
	if ((size_t)(p - host) != strlen(expect))
		return 0;
	for (size_t k = 0; expect[k] != '\0'; k++) {
		char ch = host[k];
		if (ch >= 'A' && ch <= 'Z')
			ch = (char)(ch - 'A' + 'a');
		if (ch != expect[k])
			return 0;
	}
	if (*p == ':') {
		if (p[1] != '4' || p[2] != '4' || p[3] != '3')
			return 0;
		p += 4;
	}
	return *p == '\0' || *p == '/' || *p == '?' || *p == '#';
}

struct Sink {
	int fd;
	std::string *body;
	uint64_t got;
	uint64_t max_bytes;
	int overflow;
	long code;
	std::string location;
};

size_t
header_cb(char *ptr, size_t size, size_t nmemb, void *user)
{
	size_t n = size * nmemb;
	Sink *sink = (Sink *)user;
	std::string line(ptr, n);
	while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
		line.pop_back();
	if (line.compare(0, 5, "HTTP/") == 0) {
		const char *sp = strchr(line.c_str(), ' ');
		if (sp != nullptr)
			sink->code = strtol(sp + 1, nullptr, 10);
		return n;
	}
	const char *key = "location:";
	if (line.size() >= 9) {
		int loc = 1;
		for (size_t i = 0; i < 9; i++) {
			char ch = line[i];
			if (ch >= 'A' && ch <= 'Z')
				ch = (char)(ch - 'A' + 'a');
			if (ch != key[i]) {
				loc = 0;
				break;
			}
		}
		if (loc) {
			size_t i = 9;
			while (i < line.size() && line[i] == ' ')
				i++;
			sink->location = line.substr(i);
		}
	}
	return n;
}

size_t
body_cb(char *ptr, size_t size, size_t nmemb, void *user)
{
	size_t n = size * nmemb;
	Sink *sink = (Sink *)user;
	if (sink->got + n > sink->max_bytes) {
		sink->overflow = 1;
		return 0;
	}
	if (sink->body != nullptr)
		sink->body->append(ptr, n);
	if (sink->fd >= 0) {
		size_t off = 0;
		while (off < n) {
			ssize_t wrote = write(sink->fd, ptr + off, n - off);
			if (wrote < 0) {
				if (errno == EINTR)
					continue;
				return 0;
			}
			if (wrote == 0)
				return 0;
			off += (size_t)wrote;
		}
	}
	sink->got += n;
	return n;
}

int
https_get(const char *url, uint64_t max_bytes, int fd, std::string *body)
{
	if (!depot_url(url))
		return -1;
	static int ready = 0;
	if (!ready) {
		if (curl_global_init(CURL_GLOBAL_DEFAULT) != 0)
			return -1;
		ready = 1;
	}
	std::string current = url;
	for (int hop = 0; hop < 5; hop++) {
		if (!depot_url(current.c_str()))
			return -1;
		CURL *curl = curl_easy_init();
		if (curl == nullptr)
			return -1;
		Sink sink;
		sink.fd = fd;
		sink.body = body;
		sink.got = 0;
		sink.max_bytes = max_bytes;
		sink.overflow = 0;
		sink.code = 0;
		curl_easy_setopt(curl, CURLOPT_URL, current.c_str());
		curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
		curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
		curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
		curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
		curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
		// The depot serves package files to agents named Kanso-Depot*.
		curl_easy_setopt(curl, CURLOPT_USERAGENT, "Kanso-Depot-kpac");
		curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
		// A server that stops sending mid-file ends the download instead
		// of leaving the install waiting forever.
		curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
		curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 60L);
		curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_cb);
		curl_easy_setopt(curl, CURLOPT_HEADERDATA, &sink);
		curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, body_cb);
		curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
		CURLcode st = curl_easy_perform(curl);
		curl_easy_cleanup(curl);
		if (st != CURLE_OK || sink.overflow)
			return -1;
		if (sink.code == 301 || sink.code == 302 || sink.code == 303
			|| sink.code == 307 || sink.code == 308) {
			if (sink.location.empty())
				return -1;
			if (sink.location[0] == '/')
				current = std::string("https://kansoos.com") + sink.location;
			else
				current = sink.location;
			if (body != nullptr)
				body->clear();
			if (fd >= 0 && (lseek(fd, 0, SEEK_SET) < 0
					|| ftruncate(fd, 0) != 0))
				return -1;
			continue;
		}
		if (sink.code != 200)
			return -1;
		return 0;
	}
	return -1;
}

int
read_token_file(const char *path, char *dst, size_t cap, int *missing)
{
	*missing = 0;
	FILE *f = fopen(path, "r");
	if (f == nullptr) {
		if (errno == ENOENT) {
			*missing = 1;
			return 0;
		}
		return -1;
	}
	char buf[128];
	if (fgets(buf, sizeof(buf), f) == nullptr) {
		fclose(f);
		return -1;
	}
	fclose(f);
	size_t n = strlen(buf);
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) {
		buf[--n] = '\0';
	}
	if (n == 0 || n + 1 > cap || !token_ok(buf, 32))
		return -1;
	memcpy(dst, buf, n + 1);
	return 1;
}

int
version_id(char *dst, size_t cap)
{
	FILE *f = fopen("/etc/os-release", "r");
	if (f == nullptr)
		return 0;
	char line[256];
	int found = 0;
	while (fgets(line, sizeof(line), f) != nullptr) {
		const char *key = "VERSION_ID=";
		if (strncmp(line, key, strlen(key)) != 0)
			continue;
		char *p = line + strlen(key);
		if (*p == '"')
			p++;
		size_t n = strlen(p);
		while (n > 0 && (p[n - 1] == '\n' || p[n - 1] == '\r'
				|| p[n - 1] == '"'))
			p[--n] = '\0';
		if (token_ok(p, 32) && n + 1 <= cap) {
			memcpy(dst, p, n + 1);
			found = 1;
		}
		break;
	}
	fclose(f);
	return found;
}

int
channel_of(char *dst, size_t cap)
{
	int missing = 0;
	int rc = read_token_file("/etc/kanso/depot-channel", dst, cap, &missing);
	if (rc < 0)
		return -1;
	if (rc == 1)
		return 0;
	if (version_id(dst, cap))
		return 0;
	if (cap < 7)
		return -1;
	memcpy(dst, "2026.4", 7);
	return 0;
}

int
catalog_url(const char *channel, std::string *url)
{
	*url = "https://kansoos.com/api/depot/v1/packages?os_version=";
	for (size_t i = 0; channel[i] != '\0'; i++) {
		unsigned char ch = (unsigned char)channel[i];
		if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')
			|| (ch >= '0' && ch <= '9') || ch == '.' || ch == '_'
			|| ch == '-')
			url->push_back((char)ch);
		else
			return -1;
	}
	url->append("&arch=x86_64");
	return 0;
}

int
cache_path(const char *channel, char *dst, size_t cap)
{
	const char *home = getenv("HOME");
	if (home == nullptr || home[0] != '/')
		return -1;
	int n = snprintf(dst, cap, "%s/.cache/kanso/catalog-%s.json", home,
		channel);
	if (n < 0 || (size_t)n >= cap)
		return -1;
	return 0;
}

int
read_file(const char *path, std::string *body, uint64_t max_bytes)
{
	FILE *f = fopen(path, "r");
	if (f == nullptr)
		return -1;
	char buf[8192];
	while (!feof(f)) {
		size_t n = fread(buf, 1, sizeof(buf), f);
		if (n == 0)
			break;
		if (body->size() + n > max_bytes) {
			fclose(f);
			return -1;
		}
		body->append(buf, n);
	}
	int bad = ferror(f);
	fclose(f);
	return bad ? -1 : 0;
}

void
save_cache(const char *channel, const std::string &body)
{
	char path[512];
	if (cache_path(channel, path, sizeof(path)) != 0)
		return;
	std::string dir = path;
	size_t slash = dir.rfind('/');
	if (slash == std::string::npos)
		return;
	dir.resize(slash);
	std::string parent = dir;
	size_t parent_slash = parent.rfind('/');
	if (parent_slash != std::string::npos) {
		parent.resize(parent_slash);
		mkdir(parent.c_str(), 0700);
	}
	mkdir(dir.c_str(), 0700);
	char tmp[540];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return;
	size_t off = 0;
	while (off < body.size()) {
		ssize_t n = write(fd, body.data() + off, body.size() - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			unlink(tmp);
			return;
		}
		off += (size_t)n;
	}
	if (close(fd) != 0) {
		unlink(tmp);
		return;
	}
	if (rename(tmp, path) != 0)
		unlink(tmp);
}

int
load_catalog(const char *channel, std::string *body)
{
	std::string url;
	if (catalog_url(channel, &url) != 0)
		return -1;
	body->clear();
	if (https_get(url.c_str(), 8u * 1024u * 1024u, -1, body) == 0
		&& !body->empty()) {
		save_cache(channel, *body);
		return 0;
	}
	body->clear();
	char path[512];
	if (cache_path(channel, path, sizeof(path)) != 0)
		return -1;
	if (read_file(path, body, 8u * 1024u * 1024u) != 0 || body->empty())
		return -1;
	return 0;
}

int
connect_helper(void)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	struct timeval tv;
	tv.tv_sec = 60;
	tv.tv_usec = 0;
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	static const char kName[] = "kanso/kpac";
	addr.sun_path[0] = '\0';
	memcpy(addr.sun_path + 1, kName, sizeof(kName) - 1);
	socklen_t len = (socklen_t)(offsetof(struct sockaddr_un, sun_path)
		+ 1 + sizeof(kName) - 1);
	if (connect(fd, (struct sockaddr *)&addr, len) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}

int
write_all(int fd, const char *buf, size_t n)
{
	size_t off = 0;
	while (off < n) {
		ssize_t w = write(fd, buf + off, n - off);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (w == 0)
			return -1;
		off += (size_t)w;
	}
	return 0;
}

int
read_all(int fd, std::string *text, size_t cap)
{
	char buf[4096];
	while (text->size() < cap) {
		ssize_t n = recv(fd, buf, sizeof(buf), 0);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (n == 0)
			return 0;
		text->append(buf, (size_t)n);
		size_t mark = text->find("\x1eSTATUS ");
		if (mark != std::string::npos
			&& text->find('\n', mark) != std::string::npos)
			return 0;
	}
	return -1;
}

// The reply to a transaction. Activation of large packages runs for
// minutes, so a receive timeout is a wait that goes on: the helper
// keeps the connection open while it works, and the kernel closes it
// if the helper dies.
int
read_apply_reply(int fd, std::string *text, size_t cap)
{
	char buf[4096];
	bool noted = false;
	while (text->size() < cap) {
		ssize_t n = recv(fd, buf, sizeof(buf), 0);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK) {
				if (!noted)
					fprintf(stderr, "kpac: the install helper is still "
						"working\n");
				noted = true;
				continue;
			}
			return -1;
		}
		if (n == 0)
			return 0;
		text->append(buf, (size_t)n);
		size_t mark = text->find("\x1eSTATUS ");
		if (mark != std::string::npos
			&& text->find('\n', mark) != std::string::npos)
			return 0;
	}
	return -1;
}

int
status_number(const std::string &text, int *status)
{
	size_t mark = text.rfind("\x1eSTATUS ");
	if (mark == std::string::npos)
		return 0;
	const char *p = text.c_str() + mark + 8;
	char *end = nullptr;
	long n = strtol(p, &end, 10);
	if (end == p || *end != '\n')
		return -1;
	*status = (int)n;
	return 1;
}

struct Installed {
	std::string name;
	std::string version;
};

int
list_installed(std::vector<Installed> *rows)
{
	int fd = connect_helper();
	if (fd < 0)
		return say("the install helper is not running");
	int rc = write_all(fd, "LIST\n", 5);
	std::string text;
	if (rc == 0)
		rc = read_all(fd, &text, 1024u * 1024u);
	close(fd);
	if (rc != 0)
		return say("the install helper did not answer");
	int status = -1;
	if (status_number(text, &status) != 1 || status != 0)
		return say("the install helper did not answer");
	size_t mark = text.rfind("\x1eSTATUS ");
	size_t i = 0;
	while (i < mark) {
		size_t end = text.find('\n', i);
		if (end == std::string::npos || end > mark)
			break;
		std::string line = text.substr(i, end - i);
		i = end + 1;
		if (line.empty())
			continue;
		size_t t1 = line.find('\t');
		size_t t2 = t1 == std::string::npos ? t1 : line.find('\t', t1 + 1);
		if (t1 == std::string::npos || t2 == std::string::npos)
			continue;
		Installed row;
		row.name = line.substr(0, t1);
		row.version = line.substr(t1 + 1, t2 - t1 - 1);
		if (!row.name.empty() && !row.version.empty())
			rows->push_back(row);
		if (rows->size() > 512)
			return say("the installed list is too long");
	}
	return 0;
}

int
read_secret(int fd, char *dst, size_t cap, int hide)
{
	struct termios saved;
	int tty = hide && isatty(fd);
	if (tty) {
		if (tcgetattr(fd, &saved) != 0)
			return -1;
		struct termios quiet = saved;
		quiet.c_lflag = (quiet.c_lflag
			& ~(tcflag_t)(ECHO | ECHOE | ECHOK | ECHONL));
		if (tcsetattr(fd, TCSAFLUSH, &quiet) != 0)
			return -1;
	}
	size_t n = 0;
	for (;;) {
		char c;
		ssize_t got = read(fd, &c, 1);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			explicit_bzero(dst, cap);
			if (tty)
				tcsetattr(fd, TCSAFLUSH, &saved);
			return -1;
		}
		if (got == 0 || c == '\n')
			break;
		if (c == '\r')
			continue;
		if (n + 1 >= cap) {
			explicit_bzero(dst, cap);
			if (tty)
				tcsetattr(fd, TCSAFLUSH, &saved);
			return -1;
		}
		dst[n++] = c;
	}
	dst[n] = '\0';
	if (tty) {
		tcsetattr(fd, TCSAFLUSH, &saved);
		const char nl = '\n';
		ssize_t ignored = write(STDERR_FILENO, &nl, 1);
		(void)ignored;
	}
	return (int)n;
}

int
ask_login(char *user, size_t user_cap, char *pass, size_t pass_cap)
{
	const char *def = nullptr;
	struct passwd *pw = getpwuid(getuid());
	if (pw != nullptr && user_ok(pw->pw_name))
		def = pw->pw_name;
	int tty = isatty(STDIN_FILENO);
	if (tty) {
		if (def != nullptr)
			fprintf(stderr, "kpac: name [%s]: ", def);
		else
			fputs("kpac: name: ", stderr);
		fflush(stderr);
	}
	int n = read_secret(STDIN_FILENO, user, user_cap, 0);
	if (n < 0)
		return -1;
	if (n == 0) {
		if (!tty || def == nullptr)
			return -1;
		snprintf(user, user_cap, "%s", def);
	}
	if (!user_ok(user))
		return -1;
	if (tty) {
		fputs("kpac: password: ", stderr);
		fflush(stderr);
	}
	n = read_secret(STDIN_FILENO, pass, pass_cap, 1);
	if (n < 1 || n > 128 || strchr(pass, '\n') != nullptr) {
		explicit_bzero(pass, pass_cap);
		return -1;
	}
	return 0;
}

int
filename_ok(const char *name)
{
	if (!token_ok(name, 128))
		return 0;
	return strchr(name, '/') == nullptr;
}

int
download_one(const char *channel, const kpac_install_download *row, int *fd)
{
	if (!filename_ok(row->filename))
		return say("the catalog named a file that is not a package");
	std::string url = "https://kansoos.com/depot/files/";
	url.append(channel);
	url.append("/x86_64/");
	url.append(row->filename);
	// /tmp is tmpfs, which holds a download in RAM. /var/tmp is on disk.
	char path[] = "/var/tmp/kpac-dl-XXXXXX";
	int out = mkstemp(path);
	if (out < 0)
		return say("could not store a download");
	unlink(path);
	fprintf(stderr, "kpac: downloading %s\n", row->filename);
	uint64_t cap = row->size_bytes;
	if (cap < 64)
		cap = 64;
	if (https_get(url.c_str(), cap, out, nullptr) != 0) {
		close(out);
		fprintf(stderr, "kpac: %s: download failed\n", row->filename);
		return KPAC_ERR_IO;
	}
	if (lseek(out, 0, SEEK_SET) < 0) {
		close(out);
		return say("could not store a download");
	}
	char got[65];
	if (sha256_fd(out, got) != 0) {
		close(out);
		return say("could not check a download");
	}
	if (!sha_eq(got, row->sha256)) {
		close(out);
		fprintf(stderr, "kpac: %s: checksum mismatch\n", row->filename);
		return KPAC_ERR_CHECKSUM;
	}
	*fd = out;
	return 0;
}

int
send_apply(int fd, const char *req, size_t nreq, int *fds, int nfds)
{
	struct iovec iov;
	iov.iov_base = (void *)req;
	iov.iov_len = nreq;
	struct msghdr msg;
	memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	char control[CMSG_SPACE(sizeof(int) * 64)];
	if (nfds > 0) {
		memset(control, 0, sizeof(control));
		msg.msg_control = control;
		msg.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)nfds);
		struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
		cmsg->cmsg_level = SOL_SOCKET;
		cmsg->cmsg_type = SCM_RIGHTS;
		cmsg->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)nfds);
		memcpy(CMSG_DATA(cmsg), fds, sizeof(int) * (size_t)nfds);
	}
	ssize_t wrote = sendmsg(fd, &msg, MSG_NOSIGNAL);
	return wrote == (ssize_t)nreq ? 0 : -1;
}

int
reply_failed(const std::string &text)
{
	int status = 0;
	int saw = status_number(text, &status);
	if (saw < 0)
		return 1;
	if (saw == 1) {
		if (status == 9)
			fprintf(stderr,
				"kpac: wrong password or not an administrator\n");
		else if (status == 11)
			fprintf(stderr, "kpac: not signed by the Kanso key\n");
		else if (status == 0)
			return 0;
		else
			fprintf(stderr, "kpac: the helper refused the request\n");
		return 1;
	}
	int need = 0;
	int error = 0;
	int ok = 0;
	size_t i = 0;
	while (i < text.size()) {
		size_t end = text.find('\n', i);
		if (end == std::string::npos)
			end = text.size();
		std::string line = text.substr(i, end - i);
		if (line.compare(0, 5, "NEED ") == 0)
			need = 1;
		if (line.compare(0, 6, "ERROR ") == 0)
			error = 1;
		if (line == "OK")
			ok = 1;
		if (end == text.size())
			break;
		i = end + 1;
	}
	if (need) {
		fprintf(stderr,
			"kpac: the catalog is out of date, try again later\n");
		return 1;
	}
	if (error || !ok) {
		fputs(text.c_str(), stderr);
		if (text.empty() || text.back() != '\n')
			fputc('\n', stderr);
		return 1;
	}
	fputs(text.c_str(), stdout);
	return 0;
}

void
close_fds(int *fds, int n)
{
	for (int i = 0; i < n; i++) {
		if (fds[i] >= 0) {
			close(fds[i]);
			fds[i] = -1;
		}
	}
}

int
same_pkg(const kpac_install_download *row, const char *name,
	const char *version)
{
	return name != nullptr && version != nullptr
		&& strcmp(row->name, name) == 0
		&& strcmp(row->version, version) == 0;
}

int
run_job(int dry, int op, int ntargets, char **targets)
{
	const char *word = job_word(op);
	if (word == nullptr)
		return usage();
	if (ntargets < 0 || ntargets > 64
		|| (ntargets > 0 && targets == nullptr))
		return usage();
	std::string local_name;
	std::string local_version;
	std::string local_path;
	int file_arg = 0;
	if (op == KPAC_SOLV_JOB_UPDATE) {
		if (ntargets > 1)
			return usage();
		if (ntargets == 1) {
			if (is_file_arg(targets[0]))
				return usage();
			if (strcmp(targets[0], "*") != 0 && !pkg_name_ok(targets[0]))
				return usage();
		}
	} else {
		if (ntargets < 1)
			return usage();
		for (int i = 0; i < ntargets; i++) {
			int file = is_file_arg(targets[i]);
			if (file) {
				if (op != KPAC_SOLV_JOB_INSTALL || ntargets != 1)
					return usage();
				file_arg = 1;
				continue;
			}
			if (!pkg_name_ok(targets[i]))
				return usage();
			for (int j = 0; j < i; j++) {
				if (strcmp(targets[j], targets[i]) == 0)
					return usage();
			}
		}
	}

	char channel[40];
	if (channel_of(channel, sizeof(channel)) != 0)
		return say("the depot channel is not a name");
	std::string catalog;
	if (load_catalog(channel, &catalog) != 0)
		return say("could not download the catalog");

	if (file_arg) {
		std::string object;
		if (local_object(targets[0], &object, &local_name, &local_version) != 0)
			return say("the package file could not be read");
		char *replaced = nullptr;
		size_t replaced_n = 0;
		if (kpac_cli_replace_package(catalog.data(), catalog.size(),
				local_name.c_str(), object.c_str(), &replaced,
				&replaced_n) != 0)
			return say("could not read the catalog");
		catalog.assign(replaced, replaced_n);
		free(replaced);
		local_path = targets[0];
	}

	std::vector<std::string> name_store;
	if (file_arg) {
		name_store.push_back(local_name);
	} else if (op == KPAC_SOLV_JOB_UPDATE
		&& (ntargets == 0 || strcmp(targets[0], "*") == 0)) {
		name_store.push_back("*");
	} else {
		for (int i = 0; i < ntargets; i++)
			name_store.push_back(targets[i]);
	}
	std::vector<kpac_solv_job> jobs(name_store.size());
	std::string job_names;
	for (size_t i = 0; i < name_store.size(); i++) {
		jobs[i].op = op;
		jobs[i].name = name_store[i].c_str();
		if (i > 0)
			job_names.push_back(' ');
		job_names += name_store[i];
	}

	std::vector<Installed> listed;
	int listed_rc = list_installed(&listed);
	if (listed_rc != 0)
		return listed_rc;
	/* Every installed package goes to the planner. A version the
	   catalog no longer carries is the one an update replaces. */
	std::vector<kpac_install_installed> installed(listed.size());
	for (size_t i = 0; i < listed.size(); i++) {
		installed[i].name = listed[i].name.c_str();
		installed[i].version = listed[i].version.c_str();
		installed[i].install_reason = nullptr;
	}

	/* A name that is not installed is said so, and nothing is removed. */
	if (op == KPAC_SOLV_JOB_REMOVE) {
		int missing = 0;
		for (size_t i = 0; i < name_store.size(); i++) {
			int found = 0;
			for (size_t j = 0; j < listed.size(); j++) {
				if (listed[j].name == name_store[i]) {
					found = 1;
					break;
				}
			}
			if (found)
				continue;
			fprintf(stdout, "%s is not installed\n",
				name_store[i].c_str());
			missing = 1;
		}
		if (missing) {
			fflush(stdout);
			return 1;
		}
	}

	kpac_install_view view;
	memset(&view, 0, sizeof(view));
	int planned = kpac_install_plan_catalog_jobs(nullptr, catalog.data(),
		catalog.size(),
		installed.empty() ? nullptr : installed.data(), installed.size(),
		jobs.data(), jobs.size(), &view);
	if (planned != 0) {
		kpac_install_view_free(&view);
		return say("could not make a plan");
	}
	if (view.sentence == nullptr) {
		kpac_install_view_free(&view);
		return say("could not make a plan");
	}
	fprintf(stdout, "%s\n", view.sentence);
	fflush(stdout);
	int problem = view.plan.problems != nullptr && view.plan.problems[0] != '\0';
	int not_installed = !problem && view.plan.nsteps == 0
		&& op == KPAC_SOLV_JOB_REMOVE
		&& strstr(view.sentence, " is not installed") != nullptr;
	if (dry || problem || view.plan.nsteps == 0) {
		kpac_install_view_free(&view);
		return (problem || not_installed) ? 1 : 0;
	}
	if (view.ndownloads > 64) {
		kpac_install_view_free(&view);
		return say("the plan has more than 64 packages");
	}

	int fds[64];
	for (int i = 0; i < 64; i++)
		fds[i] = -1;
	int nfds = (int)view.ndownloads;
	for (int i = 0; i < nfds; i++) {
		const kpac_install_download *row = &view.downloads[i];
		if (same_pkg(row, local_name.c_str(), local_version.c_str())) {
			int fd = open(local_path.c_str(), O_RDONLY | O_CLOEXEC);
			if (fd < 0) {
				close_fds(fds, nfds);
				kpac_install_view_free(&view);
				return say("the package file could not be read");
			}
			fds[i] = fd;
			continue;
		}
		int rc = download_one(channel, row, &fds[i]);
		if (rc != 0) {
			close_fds(fds, nfds);
			kpac_install_view_free(&view);
			return rc;
		}
	}

	char user[33];
	char pass[129];
	explicit_bzero(user, sizeof(user));
	explicit_bzero(pass, sizeof(pass));
	if (ask_login(user, sizeof(user), pass, sizeof(pass)) != 0) {
		explicit_bzero(pass, sizeof(pass));
		close_fds(fds, nfds);
		kpac_install_view_free(&view);
		return say("the name or password is not valid");
	}

	std::string req_text = std::string("APPLY ") + user + "\nPASS " + pass
		+ "\nJOB " + word + " " + job_names + "\nFILES "
		+ std::to_string(nfds) + "\n";
	explicit_bzero(pass, sizeof(pass));
	explicit_bzero(user, sizeof(user));
	if (req_text.size() > 8192) {
		explicit_bzero(&req_text[0], req_text.size());
		close_fds(fds, nfds);
		kpac_install_view_free(&view);
		return say("the request is too long");
	}
	signal(SIGPIPE, SIG_IGN);
	int fd = connect_helper();
	if (fd < 0) {
		explicit_bzero(&req_text[0], req_text.size());
		close_fds(fds, nfds);
		kpac_install_view_free(&view);
		return say("the install helper is not running");
	}
	int sent = send_apply(fd, req_text.data(), req_text.size(), fds, nfds);
	explicit_bzero(&req_text[0], req_text.size());
	close_fds(fds, nfds);
	kpac_install_view_free(&view);
	std::string reply;
	int got = sent == 0 ? read_apply_reply(fd, &reply, 1024u * 1024u) : -1;
	close(fd);
	if (sent != 0 || got != 0)
		return say("the install helper did not answer");
	return reply_failed(reply) ? 1 : 0;
}

}  // namespace

int
kpac_cli_catalog_has(const char *json, size_t n, const char *name,
	const char *version)
{
	if (name == nullptr || version == nullptr)
		return -1;
	Cur c;
	if (!open_packages(json, n, &c))
		return -1;
	if (at_ch(&c, ']'))
		return 0;
	for (;;) {
		PkgId id;
		if (!read_package(&c, &id))
			return -1;
		if (id.name == name && id.version == version)
			return 1;
		if (at_ch(&c, ']'))
			return 0;
		if (!eat_ch(&c, ','))
			return -1;
	}
}

int
kpac_cli_replace_package(const char *json, size_t n, const char *name,
	const char *object, char **out, size_t *out_n)
{
	if (out == nullptr || out_n == nullptr || name == nullptr
		|| object == nullptr || object[0] != '{')
		return -1;
	*out = nullptr;
	*out_n = 0;
	Cur c;
	if (!open_packages(json, n, &c))
		return -1;
	size_t body = c.i;
	std::string kept;
	int any = 0;
	if (!at_ch(&c, ']')) {
		for (;;) {
			size_t start = c.i;
			skip_ws(&c);
			start = c.i;
			PkgId id;
			if (!read_package(&c, &id))
				return -1;
			if (id.name != name) {
				if (any)
					kept.push_back(',');
				kept.append(json + start, c.i - start);
				any = 1;
			}
			if (at_ch(&c, ']'))
				break;
			if (!eat_ch(&c, ','))
				return -1;
		}
	}
	std::string built;
	built.append(json, body);
	built.append(object);
	if (!kept.empty()) {
		built.push_back(',');
		built.append(kept);
	}
	built.append(json + c.i, n - c.i);
	char *buf = (char *)malloc(built.size() + 1);
	if (buf == nullptr)
		return -1;
	memcpy(buf, built.data(), built.size());
	buf[built.size()] = '\0';
	*out = buf;
	*out_n = built.size();
	return 0;
}

int
kpac_cli_plan_sentence(const char *base_path, const char *json, size_t njson,
	const kpac_install_installed *installed, size_t ninstalled, int op,
	const char *name, char *sentence, size_t cap)
{
	if (sentence == nullptr || cap < 2)
		return -1;
	sentence[0] = '\0';
	kpac_solv_job job;
	job.op = op;
	job.name = name;
	kpac_install_view view;
	memset(&view, 0, sizeof(view));
	if (kpac_install_plan_catalog(base_path, json, njson, installed,
			ninstalled, &job, &view) != 0) {
		kpac_install_view_free(&view);
		return -1;
	}
	if (view.sentence == nullptr) {
		kpac_install_view_free(&view);
		return -1;
	}
	size_t n = strlen(view.sentence);
	int problem = view.plan.problems != nullptr && view.plan.problems[0] != '\0';
	int not_installed = !problem && view.plan.nsteps == 0
		&& op == KPAC_SOLV_JOB_REMOVE
		&& strstr(view.sentence, " is not installed") != nullptr;
	if (n + 1 > cap) {
		kpac_install_view_free(&view);
		return -1;
	}
	memcpy(sentence, view.sentence, n + 1);
	kpac_install_view_free(&view);
	return (problem || not_installed) ? 1 : 0;
}

int
cmd_plan(int argc, char **argv)
{
	if (argc < 3)
		return usage();
	int op = verb_op(argv[2]);
	if (op == 0)
		return usage();
	if (op == KPAC_SOLV_JOB_UPDATE) {
		if (argc > 4)
			return usage();
		return run_job(1, op, argc == 4 ? 1 : 0,
			argc == 4 ? argv + 3 : nullptr);
	}
	if (argc < 4)
		return usage();
	return run_job(1, op, argc - 3, argv + 3);
}

int
cmd_install(int argc, char **argv)
{
	if (argc < 3)
		return usage();
	return run_job(0, KPAC_SOLV_JOB_INSTALL, argc - 2, argv + 2);
}

int
cmd_remove(int argc, char **argv)
{
	if (argc < 3)
		return usage();
	return run_job(0, KPAC_SOLV_JOB_REMOVE, argc - 2, argv + 2);
}

int
cmd_update(int argc, char **argv)
{
	if (argc != 2 && argc != 3)
		return usage();
	return run_job(0, KPAC_SOLV_JOB_UPDATE, argc == 3 ? 1 : 0,
		argc == 3 ? argv + 2 : nullptr);
}
