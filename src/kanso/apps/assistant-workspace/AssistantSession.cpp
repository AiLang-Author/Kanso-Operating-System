#include "AssistantSession.h"

#include <Application.h>
#include <Message.h>
#include <Window.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static bool
mkdir_one(const char* path, mode_t mode, bool force)
{
	if (mkdir(path, mode) != 0 && errno != EEXIST)
		return false;
	if (force && chmod(path, mode) != 0)
		return false;
	return true;
}

bool
assistant_dir(char* dir, size_t n)
{
	const char* home = getenv("HOME");
	char conf[512];
	char kanso[512];
	if (home == NULL || home[0] != '/' || strstr(home, "/..") != NULL)
		return false;
	if (strlen(home) > 300)
		return false;
	if (snprintf(conf, sizeof conf, "%s/.config", home) >= (int)sizeof conf)
		return false;
	if (snprintf(kanso, sizeof kanso, "%s/.config/kanso", home) >= (int)sizeof kanso)
		return false;
	if (snprintf(dir, n, "%s/.config/kanso/assistant", home) >= (int)n)
		return false;
	if (!mkdir_one(conf, 0755, false) || !mkdir_one(kanso, 0755, false))
		return false;
	return mkdir_one(dir, 0700, true);
}

bool
session_id_ok(const char* id)
{
	size_t n;
	size_t i;
	if (id == NULL)
		return false;
	n = strlen(id);
	if (n < 1 || n > 80)
		return false;
	for (i = 0; i < n; i++) {
		char c = id[i];
		if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z')
			|| (c >= 'a' && c <= 'z') || c == '-' || c == '_')
			continue;
		return false;
	}
	return true;
}

bool
session_new_id(char* id, size_t n)
{
	unsigned value = 0;
	int fd;
	int wrote;
	fd = open("/dev/urandom", O_RDONLY);
	if (fd >= 0) {
		if (read(fd, &value, sizeof value) != (ssize_t)sizeof value)
			value = (unsigned)getpid();
		close(fd);
	} else {
		value = (unsigned)getpid();
	}
	wrote = snprintf(id, n, "sess-%ld-%u", (long)time(NULL), value & 0xffffu);
	return wrote > 0 && (size_t)wrote < n && session_id_ok(id);
}

static bool
write_bytes(const char* path, const void* data, size_t n)
{
	char tmp[800];
	int fd;
	size_t off = 0;
	const char* bytes = (const char*)data;
	if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp)
		return false;
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
	if (fd < 0)
		return false;
	if (fchmod(fd, 0600) != 0) {
		close(fd);
		unlink(tmp);
		return false;
	}
	while (off < n) {
		ssize_t w = write(fd, bytes + off, n - off);
		if (w < 0) {
			close(fd);
			unlink(tmp);
			return false;
		}
		off += (size_t)w;
	}
	if (close(fd) != 0) {
		unlink(tmp);
		return false;
	}
	if (rename(tmp, path) != 0) {
		unlink(tmp);
		return false;
	}
	chmod(path, 0600);
	return true;
}

static void
one_line(const char* in, char* out, size_t n)
{
	size_t j = 0;
	if (in == NULL)
		in = "";
	while (*in != '\0' && j + 1 < n) {
		char c = *in++;
		if (c == '\n' || c == '\r' || c == '\t')
			c = ' ';
		out[j++] = c;
	}
	out[j] = '\0';
}

static bool
session_folder(const char* id, char* folder, size_t folder_n,
	char* meta, size_t meta_n, char* transcript, size_t transcript_n)
{
	char root[512];
	char sessions[640];
	if (!session_id_ok(id) || !assistant_dir(root, sizeof root))
		return false;
	if (snprintf(sessions, sizeof sessions, "%s/sessions", root) >= (int)sizeof sessions)
		return false;
	if (snprintf(folder, folder_n, "%s/%s", sessions, id) >= (int)folder_n)
		return false;
	if (snprintf(meta, meta_n, "%s/meta", folder) >= (int)meta_n)
		return false;
	if (snprintf(transcript, transcript_n, "%s/transcript", folder) >= (int)transcript_n)
		return false;
	if (!mkdir_one(sessions, 0700, true))
		return false;
	return mkdir_one(folder, 0700, true);
}

bool
session_save(const char* id, const char* title, const char* model,
	int turns, const char* transcript)
{
	char folder[720];
	char meta_path[760];
	char text_path[760];
	char title_line[96];
	char model_line[160];
	char meta[360];
	size_t bytes;
	int wrote;
	if (transcript == NULL)
		transcript = "";
	if (turns < 0)
		turns = 0;
	one_line(title, title_line, sizeof title_line);
	one_line(model, model_line, sizeof model_line);
	if (title_line[0] == '\0')
		snprintf(title_line, sizeof title_line, "New session");
	if (!session_folder(id, folder, sizeof folder, meta_path, sizeof meta_path,
		text_path, sizeof text_path))
		return false;
	wrote = snprintf(meta, sizeof meta, "title=%s\nmodel=%s\nturns=%d\n",
		title_line, model_line, turns);
	if (wrote < 0 || (size_t)wrote >= sizeof meta)
		return false;
	if (!write_bytes(meta_path, meta, (size_t)wrote))
		return false;
	bytes = strlen(transcript);
	if (bytes > 1024 * 1024)
		bytes = 1024 * 1024;
	return write_bytes(text_path, transcript, bytes);
}

static char*
read_capped(const char* path, size_t cap)
{
	int fd;
	struct stat st;
	size_t n;
	char* buf;
	size_t off = 0;
	fd = open(path, O_RDONLY | O_NOFOLLOW);
	if (fd < 0)
		return NULL;
	if (fstat(fd, &st) != 0 || st.st_size < 0) {
		close(fd);
		return NULL;
	}
	n = (size_t)st.st_size;
	if (n > cap)
		n = cap;
	buf = (char*)malloc(n + 1);
	if (buf == NULL) {
		close(fd);
		return NULL;
	}
	while (off < n) {
		ssize_t r = read(fd, buf + off, n - off);
		if (r < 0) {
			free(buf);
			close(fd);
			return NULL;
		}
		if (r == 0)
			break;
		off += (size_t)r;
	}
	close(fd);
	buf[off] = '\0';
	return buf;
}

static void
parse_meta(const char* text, char* title, size_t title_n,
	char* model, size_t model_n, int* turns)
{
	const char* p = text;
	title[0] = '\0';
	model[0] = '\0';
	*turns = 0;
	while (*p != '\0') {
		const char* nl = strchr(p, '\n');
		size_t len = nl != NULL ? (size_t)(nl - p) : strlen(p);
		char line[320];
		if (len >= sizeof line)
			len = sizeof line - 1;
		memcpy(line, p, len);
		line[len] = '\0';
		if (strncmp(line, "title=", 6) == 0)
			snprintf(title, title_n, "%s", line + 6);
		else if (strncmp(line, "model=", 6) == 0)
			snprintf(model, model_n, "%s", line + 6);
		else if (strncmp(line, "turns=", 6) == 0)
			*turns = atoi(line + 6);
		if (nl == NULL)
			break;
		p = nl + 1;
	}
	if (*turns < 0)
		*turns = 0;
}

bool
session_load(const char* id, char* title, size_t title_n,
	char* model, size_t model_n, int* turns, char** transcript)
{
	char root[512];
	char meta_path[760];
	char text_path[760];
	char* meta;
	char* text;
	struct stat st;
	if (transcript != NULL)
		*transcript = NULL;
	if (!session_id_ok(id) || !assistant_dir(root, sizeof root))
		return false;
	if (snprintf(meta_path, sizeof meta_path, "%s/sessions/%s/meta", root, id)
		>= (int)sizeof meta_path)
		return false;
	if (snprintf(text_path, sizeof text_path, "%s/sessions/%s/transcript", root, id)
		>= (int)sizeof text_path)
		return false;
	if (stat(meta_path, &st) != 0 && stat(text_path, &st) != 0)
		return false;
	title[0] = '\0';
	model[0] = '\0';
	*turns = 0;
	meta = read_capped(meta_path, 2048);
	if (meta != NULL) {
		parse_meta(meta, title, title_n, model, model_n, turns);
		free(meta);
	}
	text = read_capped(text_path, 1024 * 1024);
	if (text == NULL)
		text = strdup("");
	if (transcript != NULL)
		*transcript = text;
	else
		free(text);
	return text != NULL;
}

static bool
current_path(char* path, size_t n)
{
	char dir[512];
	if (!assistant_dir(dir, sizeof dir))
		return false;
	return snprintf(path, n, "%s/current.txt", dir) < (int)n;
}

bool
session_read_current(char* id, size_t n)
{
	char path[640];
	char* text;
	size_t len;
	id[0] = '\0';
	if (!current_path(path, sizeof path))
		return false;
	text = read_capped(path, 128);
	if (text == NULL)
		return false;
	len = strlen(text);
	while (len > 0 && (text[len - 1] == '\n' || text[len - 1] == '\r' || text[len - 1] == ' '))
		text[--len] = '\0';
	if (!session_id_ok(text) || strlen(text) + 1 > n) {
		free(text);
		return false;
	}
	memcpy(id, text, strlen(text) + 1);
	free(text);
	return true;
}

bool
session_write_current(const char* id)
{
	char path[640];
	char body[128];
	int wrote;
	if (!session_id_ok(id) || !current_path(path, sizeof path))
		return false;
	wrote = snprintf(body, sizeof body, "%s\n", id);
	if (wrote < 0 || (size_t)wrote >= sizeof body)
		return false;
	return write_bytes(path, body, (size_t)wrote);
}

bool
assistant_read_line(const char* leaf, char* buf, size_t n)
{
	char dir[512];
	char path[640];
	char* text;
	size_t len;
	buf[0] = '\0';
	if (leaf == NULL || strchr(leaf, '/') != NULL)
		return false;
	if (!assistant_dir(dir, sizeof dir))
		return false;
	if (snprintf(path, sizeof path, "%s/%s", dir, leaf) >= (int)sizeof path)
		return false;
	text = read_capped(path, 512);
	if (text == NULL)
		return false;
	len = strlen(text);
	while (len > 0 && (text[len - 1] == '\n' || text[len - 1] == '\r' || text[len - 1] == ' '))
		text[--len] = '\0';
	if (len + 1 > n) {
		free(text);
		return false;
	}
	memcpy(buf, text, len + 1);
	free(text);
	return buf[0] != '\0';
}

static int
session_newer(const void* left, const void* right)
{
	const SessionInfo* a = (const SessionInfo*)left;
	const SessionInfo* b = (const SessionInfo*)right;
	if (a->mtime > b->mtime)
		return -1;
	if (a->mtime < b->mtime)
		return 1;
	return strcmp(b->id, a->id);
}

int
session_list(SessionInfo* rows, int cap)
{
	char root[512];
	char folder[640];
	DIR* dir;
	struct dirent* ent;
	int n = 0;
	if (rows == NULL || cap < 1)
		return 0;
	if (cap > 40)
		cap = 40;
	if (!assistant_dir(root, sizeof root))
		return 0;
	if (snprintf(folder, sizeof folder, "%s/sessions", root) >= (int)sizeof folder)
		return 0;
	dir = opendir(folder);
	if (dir == NULL)
		return 0;
	while ((ent = readdir(dir)) != NULL) {
		SessionInfo row;
		char meta_path[760];
		struct stat st;
		char* meta;
		if (!session_id_ok(ent->d_name))
			continue;
		memset(&row, 0, sizeof row);
		snprintf(row.id, sizeof row.id, "%s", ent->d_name);
		if (snprintf(meta_path, sizeof meta_path, "%s/%s", folder, ent->d_name)
			>= (int)sizeof meta_path)
			continue;
		if (stat(meta_path, &st) != 0 || !S_ISDIR(st.st_mode))
			continue;
		row.mtime = (long)st.st_mtime;
		if (snprintf(meta_path, sizeof meta_path, "%s/%s/meta", folder, ent->d_name)
			>= (int)sizeof meta_path)
			continue;
		meta = read_capped(meta_path, 2048);
		if (meta != NULL) {
			parse_meta(meta, row.title, sizeof row.title, row.model, sizeof row.model, &row.turns);
			free(meta);
		}
		if (n < cap) {
			rows[n++] = row;
			continue;
		}
		{
			int oldest = 0;
			int i;
			for (i = 1; i < n; i++) {
				if (rows[i].mtime < rows[oldest].mtime)
					oldest = i;
			}
			if (row.mtime > rows[oldest].mtime)
				rows[oldest] = row;
		}
	}
	closedir(dir);
	qsort(rows, (size_t)n, sizeof rows[0], session_newer);
	return n;
}

void
assistant_post(const char* title, BMessage* message)
{
	int32 count;
	int32 i;
	if (be_app == NULL || title == NULL || message == NULL)
		return;
	if (!be_app->Lock())
		return;
	count = be_app->CountWindows();
	for (i = 0; i < count; i++) {
		BWindow* window = be_app->WindowAt(i);
		if (window != NULL && strcmp(window->Title(), title) == 0)
			window->PostMessage(message);
	}
	be_app->Unlock();
}
