#include "kpac_vfs.h"

#include "vfs_internal.h"
#include "cli_launch.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sys/stat.h>

#include <algorithm>
#include <new>
#include <string>
#include <utility>
#include <vector>

/* rename(2) replaces a blob that is already at the final name.
   link() fails with EEXIST instead, so a uuid collision cannot destroy it. */

static const char *kDefaultBlobDir = "/data/blobs";

struct Attempt {
	PGconn *conn;
	bool open_tx;
	bool drop_blobs;
	std::vector<std::string> blobs;

	explicit Attempt(PGconn *c) : conn(c), open_tx(false), drop_blobs(true) {}
	~Attempt()
	{
		if (open_tx && conn != nullptr) {
			PGresult *r = PQexec(conn, "ROLLBACK");
			if (r != nullptr)
				PQclear(r);
			open_tx = false;
		}
		if (drop_blobs) {
			for (size_t i = 0; i < blobs.size(); i++)
				unlink(blobs[i].c_str());
		}
	}
	void keep()
	{
		open_tx = false;
		drop_blobs = false;
	}
};

static bool
uuid_text_ok(const char *s)
{
	static const int kGroup[5] = { 8, 4, 4, 4, 12 };
	if (s == nullptr)
		return false;
	int i = 0;
	for (int g = 0; g < 5; g++) {
		if (g != 0) {
			if (s[i] != '-')
				return false;
			i++;
		}
		for (int k = 0; k < kGroup[g]; k++) {
			char c = s[i++];
			if (c < '0' || (c > '9' && c < 'a') || c > 'f')
				return false;
		}
	}
	if (s[i] != '\0')
		return false;
	if (s[14] != '4')
		return false;
	char v = s[19];
	return v == '8' || v == '9' || v == 'a' || v == 'b';
}

static bool
read_random(uint8_t b[16])
{
	int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	size_t n = 0;
	while (n < 16) {
		ssize_t r = read(fd, b + n, 16 - n);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0) {
			close(fd);
			return false;
		}
		n += (size_t)r;
	}
	close(fd);
	return true;
}

static void
format_uuid(const uint8_t b[16], char out[37])
{
	static const char *kHex = "0123456789abcdef";
	int p = 0;
	for (int i = 0; i < 16; i++) {
		if (i == 4 || i == 6 || i == 8 || i == 10)
			out[p++] = '-';
		out[p++] = kHex[b[i] >> 4];
		out[p++] = kHex[b[i] & 0xf];
	}
	out[p] = '\0';
}

static std::string
blob_dir_of(const char *p)
{
	if (p == nullptr || p[0] == '\0')
		return kDefaultBlobDir;
	std::string s = p;
	while (s.size() > 1 && s[s.size() - 1] == '/')
		s.erase(s.size() - 1);
	return s;
}

static void
warn_signature(const kpac *pkg, const std::string &path)
{
	if (kpac_signature_present(pkg)) {
		fprintf(stderr,
			"kpac: %s: signature present; activation does not check it\n",
			path.c_str());
	} else {
		fprintf(stderr, "kpac: %s: no signature; installing anyway\n",
			path.c_str());
	}
}

static kpac_status
require_writer(PGconn *conn)
{
	if (conn == nullptr)
		return KPAC_ERR_USAGE;
	if (PQstatus(conn) != CONNECTION_OK)
		return KPAC_ERR_IO;
	if (PQtransactionStatus(conn) != PQTRANS_IDLE)
		return KPAC_ERR_IO;
	PGresult *r = PQexec(conn, "SELECT current_user");
	if (r == nullptr || PQresultStatus(r) != PGRES_TUPLES_OK
		|| PQntuples(r) < 1 || PQgetisnull(r, 0, 0)) {
		if (r != nullptr)
			PQclear(r);
		return KPAC_ERR_IO;
	}
	bool app = strcmp(PQgetvalue(r, 0, 0), "app_user") == 0;
	PQclear(r);
	if (app)
		return KPAC_ERR_IO;
	return KPAC_OK;
}

static kpac_status
sql_exec(PGconn *conn, const char *sql, int n, const char *const *vals)
{
	PGresult *r = PQexecParams(conn, sql, n, nullptr, vals, nullptr, nullptr, 0);
	if (r == nullptr)
		return KPAC_ERR_IO;
	ExecStatusType s = PQresultStatus(r);
	PQclear(r);
	if (s != PGRES_COMMAND_OK && s != PGRES_TUPLES_OK)
		return KPAC_ERR_IO;
	return KPAC_OK;
}

static kpac_status
sql_rows(PGconn *conn, const char *sql, int n, const char *const *vals,
	PGresult **out)
{
	PGresult *r = PQexecParams(conn, sql, n, nullptr, vals, nullptr, nullptr, 0);
	if (r == nullptr)
		return KPAC_ERR_IO;
	if (PQresultStatus(r) != PGRES_TUPLES_OK) {
		PQclear(r);
		return KPAC_ERR_IO;
	}
	*out = r;
	return KPAC_OK;
}

static bool
at_active(PGresult *r)
{
	if (PQntuples(r) < 1 || PQgetisnull(r, 0, 0))
		return false;
	return strtoll(PQgetvalue(r, 0, 0), nullptr, 10) != 0;
}

static const char *
member_kind(uint8_t kind)
{
	if (kind == 1)
		return "dir";
	if (kind == 2 || kind == 4)
		return "file";
	if (kind == 3)
		return "symlink";
	return nullptr;
}

static bool
shared_prefix(const std::string &rel)
{
	static const char *kShared[] = {
		"usr",
		"usr/bin",
		"usr/lib",
		"usr/lib/kanso",
		"usr/lib/kanso/lib",
		"usr/lib/kanso/add-ons",
		/* Plug-in packages (NAMP, NAMku, DRUMku, RKTuner) each put a
		   bundle in these. */
		"usr/lib/kanso/add-ons/media",
		"usr/lib/kanso/add-ons/media/VST3",
		"usr/lib/kanso/apps",
		"usr/lib/kanso/bin",
		"usr/lib/kanso/boot",
		"usr/lib/kanso/non-packaged",
		"usr/lib/kanso/non-packaged/add-ons",
		"usr/lib/kanso/non-packaged/add-ons/Translators",
		"usr/lib/kanso/non-packaged/add-ons/media",
		"usr/lib/kanso/non-packaged/bin",
		"usr/lib/kanso/non-packaged/lib",
		"usr/lib/kanso/package-links",
		"usr/lib/kanso/servers",
		"usr/share",
		"usr/share/kanso",
		"usr/share/kanso/add-ons",
		"usr/share/kanso/add-ons/Translators",
		"usr/share/kanso/add-ons/media",
		"usr/share/kanso/apps",
		"usr/share/kanso/demos",
		"usr/share/kanso/deskbar",
		"usr/share/kanso/deskbar/menu",
		"usr/share/kanso/deskbar/menu/Internet & Networking",
		"usr/share/kanso/deskbar/menu/Graphics & Media",
		"usr/share/kanso/deskbar/menu/Productivity",
		"usr/share/kanso/deskbar/menu/Development",
		"usr/share/kanso/deskbar/menu/Games",
		"usr/share/kanso/deskbar/menu/Utilities",
		"usr/share/kanso/deskbar/menu/System",
		"usr/share/kanso/deskbar/menu/Desktop applets",
		"usr/share/kanso/deskbar/menu/Preferences",
		"usr/share/kanso/deskbar/menu/Demos",
		"usr/share/kanso/develop",
		"usr/share/kanso/develop/headers",
		"usr/share/kanso/documentation",
		"usr/share/kanso/fonts",
		"usr/share/kanso/non-packaged",
		"usr/share/kanso/non-packaged/develop",
		"usr/share/kanso/non-packaged/develop/headers",
		"usr/share/kanso/non-packaged/documentation",
		"usr/share/kanso/non-packaged/fonts",
		"usr/share/kanso/non-packaged/sounds",
		"usr/share/kanso/packages",
		"usr/share/kanso/preferences",
		"usr/share/kanso/sounds",
		/* Command-line packages (mtr, ncdu) ship manual pages. */
		"usr/share/man",
		"usr/share/man/man1",
		"usr/share/man/man8"
	};
	for (size_t i = 0; i < sizeof(kShared) / sizeof(kShared[0]); i++) {
		if (rel == kShared[i])
			return true;
	}
	return false;
}

static bool
split_abs(const std::string &abs, std::vector<std::string> &comps)
{
	if (abs.empty() || abs[0] != '/')
		return false;
	size_t i = 0;
	while (i < abs.size()) {
		if (abs[i] == '/') {
			i++;
			continue;
		}
		size_t j = abs.find('/', i);
		if (j == std::string::npos)
			j = abs.size();
		std::string c = abs.substr(i, j - i);
		if (c.empty() || c == "." || c == "..")
			return false;
		comps.push_back(c);
		i = j;
	}
	return !comps.empty();
}

static kpac_status
put_blob(const std::string &dir, const uint8_t *data, size_t n,
	std::string &uuid_out, std::string &path_out)
{
	for (int attempt = 0; attempt < 8; attempt++) {
		uint8_t b[16];
		if (!read_random(b))
			return KPAC_ERR_IO;
		b[6] = (uint8_t)((b[6] & 0x0f) | 0x40);
		b[8] = (uint8_t)((b[8] & 0x3f) | 0x80);
		char uuid[37];
		format_uuid(b, uuid);
		if (!uuid_text_ok(uuid))
			return KPAC_ERR_IO;
		std::string final_path = dir + "/" + uuid + ".blob";
		std::string partial = final_path + ".partial";
		int fd = open(partial.c_str(),
			O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
		if (fd < 0) {
			if (errno == EEXIST || errno == ELOOP)
				continue;
			return KPAC_ERR_IO;
		}
		if (fchmod(fd, 0600) != 0) {
			close(fd);
			unlink(partial.c_str());
			return KPAC_ERR_IO;
		}
		size_t off = 0;
		while (off < n) {
			ssize_t w = write(fd, data + off, n - off);
			if (w < 0 && errno == EINTR)
				continue;
			if (w <= 0) {
				close(fd);
				unlink(partial.c_str());
				return KPAC_ERR_IO;
			}
			off += (size_t)w;
		}
		int sync_rc = fsync(fd);
		int close_rc = close(fd);
		if (sync_rc != 0 || close_rc != 0) {
			unlink(partial.c_str());
			return KPAC_ERR_IO;
		}
		if (link(partial.c_str(), final_path.c_str()) == 0) {
			unlink(partial.c_str());
			uuid_out = uuid;
			path_out = final_path;
			return KPAC_OK;
		}
		int link_err = errno;
		unlink(partial.c_str());
		if (link_err == EEXIST)
			continue;
		return KPAC_ERR_IO;
	}
	return KPAC_ERR_IO;
}

static kpac_status
decode_member(const kpac *pkg, const KpacMember &m, std::vector<uint8_t> &raw)
{
	if (m.kind == 4) {
		if (m.raw.empty())
			return KPAC_ERR_IO;
		if (m.raw.size() != m.raw_size)
			return KPAC_ERR_CHECKSUM;
		raw = m.raw;
		uint8_t dig[32];
		if (!kpac_sha256(raw.data(), raw.size(), dig))
			return KPAC_ERR_IO;
		if (memcmp(dig, m.sha256, 32) != 0)
			return KPAC_ERR_CHECKSUM;
		return KPAC_OK;
	}
	if (m.kind != 2)
		return KPAC_OK;
	if (m.payload_size == 0) {
		if (m.raw_size != 0)
			return KPAC_ERR_FORMAT;
		raw.clear();
	} else if (m.payload_offset > pkg->bytes.size()
		|| m.payload_size > pkg->bytes.size() - m.payload_offset) {
		return KPAC_ERR_FORMAT;
	} else if (m.entry_compression == 0) {
		if (m.payload_size != m.raw_size)
			return KPAC_ERR_FORMAT;
		const uint8_t *src = pkg->bytes.data() + m.payload_offset;
		raw.assign(src, src + m.payload_size);
	} else {
		const uint8_t *src = pkg->bytes.data() + m.payload_offset;
		kpac_status st = kpac_zstd_decode(src, (size_t)m.payload_size,
			m.raw_size, raw);
		if (st != KPAC_OK)
			return st;
	}
	if (raw.size() != m.raw_size)
		return KPAC_ERR_FORMAT;
	uint8_t dig[32];
	if (!kpac_sha256(raw.empty() ? reinterpret_cast<const uint8_t *>("")
			: raw.data(), raw.size(), dig))
		return KPAC_ERR_IO;
	if (memcmp(dig, m.sha256, 32) != 0)
		return KPAC_ERR_CHECKSUM;
	return KPAC_OK;
}

static kpac_status
lookup_child(PGconn *conn, long long parent, const std::string &name,
	bool &found, long long &id, std::string &type)
{
	char pbuf[32];
	snprintf(pbuf, sizeof(pbuf), "%lld", parent);
	const char *vals[2] = { pbuf, name.c_str() };
	PGresult *r = nullptr;
	kpac_status st = sql_rows(conn,
		"SELECT id, type FROM files WHERE parent_id=$1::bigint AND name=$2 ORDER BY id LIMIT 1",
		2, vals, &r);
	if (st != KPAC_OK)
		return st;
	if (PQntuples(r) < 1) {
		found = false;
		PQclear(r);
		return KPAC_OK;
	}
	found = true;
	id = strtoll(PQgetvalue(r, 0, 0), nullptr, 10);
	type = PQgetisnull(r, 0, 1) ? "" : PQgetvalue(r, 0, 1);
	PQclear(r);
	if (id <= 0)
		return KPAC_ERR_IO;
	return KPAC_OK;
}

static kpac_status
insert_returning(PGconn *conn, const char *sql, int n, const char *const *vals,
	long long &id)
{
	PGresult *r = nullptr;
	kpac_status st = sql_rows(conn, sql, n, vals, &r);
	if (st != KPAC_OK)
		return st;
	if (PQntuples(r) < 1 || PQgetisnull(r, 0, 0)) {
		PQclear(r);
		return KPAC_ERR_IO;
	}
	id = strtoll(PQgetvalue(r, 0, 0), nullptr, 10);
	PQclear(r);
	if (id <= 0)
		return KPAC_ERR_IO;
	return KPAC_OK;
}

static kpac_status
root_id(PGconn *conn, long long &id)
{
	PGresult *r = nullptr;
	kpac_status st = sql_rows(conn,
		"SELECT id FROM files WHERE parent_id IS NULL AND name='/' ORDER BY id LIMIT 1",
		0, nullptr, &r);
	if (st != KPAC_OK)
		return st;
	if (PQntuples(r) < 1 || PQgetisnull(r, 0, 0)) {
		PQclear(r);
		return KPAC_ERR_IO;
	}
	id = strtoll(PQgetvalue(r, 0, 0), nullptr, 10);
	PQclear(r);
	if (id <= 0)
		return KPAC_ERR_IO;
	return KPAC_OK;
}

static kpac_status
insert_dir(PGconn *conn, long long parent, const std::string &name,
	const char *mode_or_null, long long &id)
{
	char pbuf[32];
	snprintf(pbuf, sizeof(pbuf), "%lld", parent);
	if (mode_or_null == nullptr) {
		const char *vals[2] = { pbuf, name.c_str() };
		return insert_returning(conn,
			"INSERT INTO files (parent_id, name, type, owner_role) VALUES ($1::bigint, $2, 'dir', COALESCE((SELECT owner_role FROM files WHERE id=$1::bigint), 'system')) RETURNING id",
			2, vals, id);
	}
	const char *vals[3] = { pbuf, name.c_str(), mode_or_null };
	return insert_returning(conn,
		"INSERT INTO files (parent_id, name, type, permissions, owner_role) VALUES ($1::bigint, $2, 'dir', $3::integer, COALESCE((SELECT owner_role FROM files WHERE id=$1::bigint), 'system')) RETURNING id",
		3, vals, id);
}

static std::string
bytea_text(const uint8_t *p, size_t n)
{
	std::string hex;
	if (n > 0 && p != nullptr)
		kpac_hex_encode(p, n, hex);
	return std::string("\\x") + hex;
}

static kpac_status
table_present(PGconn *conn, const char *name, bool &yes)
{
	const char *vals[1] = { name };
	PGresult *r = nullptr;
	kpac_status st = sql_rows(conn, "SELECT to_regclass($1)", 1, vals, &r);
	if (st != KPAC_OK)
		return st;
	yes = PQntuples(r) > 0 && !PQgetisnull(r, 0, 0)
		&& PQgetvalue(r, 0, 0)[0] != '\0';
	PQclear(r);
	return KPAC_OK;
}

static kpac_status
delete_resolvables(PGconn *conn, const char *name)
{
	bool yes = false;
	kpac_status st = table_present(conn, "package_resolvables", yes);
	if (st != KPAC_OK)
		return st;
	if (!yes)
		return KPAC_OK;
	const char *vals[1] = { name };
	return sql_exec(conn,
		"DELETE FROM package_resolvables WHERE package_name=$1", 1, vals);
}

static kpac_status
load_tab(std::vector<std::string> &keys)
{
	const char *path = getenv("KANSO_APPLIST");
	if (path == nullptr || path[0] == '\0')
		path = "/usr/share/kanso/deskbar/applications.tab";
	FILE *f = fopen(path, "rb");
	if (f == nullptr)
		return KPAC_ERR_IO;
	std::string data;
	char buf[4096];
	bool too_big = false;
	while (true) {
		size_t n = fread(buf, 1, sizeof(buf), f);
		if (n > 0)
			data.append(buf, n);
		if (data.size() > 262144) {
			too_big = true;
			break;
		}
		if (n < sizeof(buf))
			break;
	}
	int err = ferror(f);
	fclose(f);
	if (err != 0 || too_big)
		return KPAC_ERR_IO;
	size_t i = 0;
	while (i < data.size()) {
		size_t line = i;
		size_t tab1 = std::string::npos;
		size_t tab2 = std::string::npos;
		while (i < data.size() && data[i] != '\n') {
			if (data[i] == '\t') {
				if (tab1 == std::string::npos)
					tab1 = i;
				else if (tab2 == std::string::npos)
					tab2 = i;
			}
			i++;
		}
		size_t end = i;
		if (i < data.size() && data[i] == '\n')
			i++;
		if (tab1 == std::string::npos || tab2 == std::string::npos)
			continue;
		if (end > line && data[end - 1] == '\r')
			end--;
		std::string section = data.substr(line, tab1 - line);
		std::string menu = data.substr(tab1 + 1, tab2 - (tab1 + 1));
		if (section.empty() || menu.empty())
			continue;
		keys.push_back(section + "\n" + menu);
	}
	return KPAC_OK;
}

static bool
tab_has(const std::vector<std::string> &keys, const std::string &section,
	const std::string &menu)
{
	std::string key = section + "\n" + menu;
	for (size_t i = 0; i < keys.size(); i++) {
		if (keys[i] == key)
			return true;
	}
	return false;
}

static kpac_status drop_owned_files(PGconn *conn, const char *package_name,
	std::vector<std::string> *uuids);
static kpac_status unlink_unreferenced(PGconn *conn, const std::string &dir,
	const std::vector<std::string> &uuids);

/* /pkg/bin/<command> points at this runner. The runner is not setuid.
   The ELF it execs is mode 0755, so a direct exec skips the net filter.
   The check that matters is the PATH command. */
static const char kCliRunner[] = "/usr/lib/kanso/kanso-cli-run";

struct CliCommand {
	std::string name;
	size_t index;
};

struct CliStage {
	std::string bin;
	std::string root;
	std::string pkg_dir;
	std::string index_dir;
	std::vector<CliCommand> cmds;
	std::vector<std::string> retired;
};

static std::string
cli_env_dir(const char *key, const char *fallback)
{
	const char *env = getenv(key);
	std::string s = (env == nullptr || env[0] == '\0') ? fallback : env;
	while (s.size() > 1 && s[s.size() - 1] == '/')
		s.erase(s.size() - 1);
	if (s.empty() || s[0] != '/')
		return std::string();
	if (s.find("/../") != std::string::npos
		|| s.find("/./") != std::string::npos)
		return std::string();
	if (s.size() >= 3 && s.compare(s.size() - 3, 3, "/..") == 0)
		return std::string();
	if (s == "/." || s == "/..")
		return std::string();
	return s;
}

static kpac_status
cli_dirs(const std::string &package, CliStage *stage)
{
	if (!kpac_cli_pkg_ok(package))
		return KPAC_ERR_META;
	stage->bin = cli_env_dir("KANSO_PKG_BIN", "/pkg/bin");
	stage->root = cli_env_dir("KANSO_CLI_DIR", "/var/lib/kanso/cli");
	if (stage->bin.empty() || stage->root.empty())
		return KPAC_ERR_USAGE;
	stage->pkg_dir = stage->root + "/" + package;
	stage->index_dir = stage->root + "/index";
	return KPAC_OK;
}

static kpac_status
mkdir_0755(const std::string &path)
{
	if (mkdir(path.c_str(), 0755) != 0 && errno != EEXIST)
		return KPAC_ERR_IO;
	struct stat st;
	if (lstat(path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
		return KPAC_ERR_IO;
	if (chmod(path.c_str(), 0755) != 0)
		return KPAC_ERR_IO;
	return KPAC_OK;
}

/* Creates missing parents at 0755, whatever the umask is. An existing
   directory is left alone, except the final one, which is forced to 0755. */
static kpac_status
mkdir_p(const std::string &path)
{
	if (path.empty() || path[0] != '/')
		return KPAC_ERR_IO;
	for (size_t i = 1; i <= path.size(); i++) {
		if (i != path.size() && path[i] != '/')
			continue;
		std::string cur = path.substr(0, i);
		if (cur.empty() || cur == "/")
			continue;
		struct stat st;
		if (lstat(cur.c_str(), &st) == 0) {
			if (!S_ISDIR(st.st_mode))
				return KPAC_ERR_IO;
			continue;
		}
		if (errno != ENOENT)
			return KPAC_ERR_IO;
		if (mkdir(cur.c_str(), 0755) == 0) {
			if (chmod(cur.c_str(), 0755) != 0)
				return KPAC_ERR_IO;
		} else if (errno != EEXIST)
			return KPAC_ERR_IO;
	}
	return mkdir_0755(path);
}

static kpac_status
write_new_file(const std::string &path, const void *data, size_t n, mode_t mode)
{
	if (unlink(path.c_str()) != 0 && errno != ENOENT)
		return KPAC_ERR_IO;
	int fd = open(path.c_str(),
		O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
	if (fd < 0)
		return KPAC_ERR_IO;
	const char *bytes = data == nullptr ? "" : static_cast<const char *>(data);
	size_t off = 0;
	while (off < n) {
		ssize_t w = write(fd, bytes + off, n - off);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			unlink(path.c_str());
			return KPAC_ERR_IO;
		}
		off += (size_t)w;
	}
	if (fchmod(fd, mode) != 0 || fsync(fd) != 0) {
		close(fd);
		unlink(path.c_str());
		return KPAC_ERR_IO;
	}
	if (close(fd) != 0) {
		unlink(path.c_str());
		return KPAC_ERR_IO;
	}
	return KPAC_OK;
}

static kpac_status
cli_collect(const kpac *pkg, std::vector<CliCommand> *out)
{
	out->clear();
	if (!kpac_cli_pkg_ok(pkg->name))
		return KPAC_ERR_META;
	for (size_t i = 0; i < pkg->members.size(); i++) {
		const KpacMember &m = pkg->members[i];
		std::string leaf;
		if (!kpac_cli_bindir(m.path, &leaf))
			continue;
		if (m.kind != 2 || (m.mode & 0111) == 0)
			continue;
		if (!kpac_cli_cmd_ok(leaf))
			return KPAC_ERR_META;
		for (size_t c = 0; c < out->size(); c++) {
			if ((*out)[c].name == leaf)
				return KPAC_ERR_META;
		}
		CliCommand cmd;
		cmd.name = leaf;
		cmd.index = i;
		out->push_back(cmd);
	}
	if (out->empty())
		return KPAC_ERR_META;
	return KPAC_OK;
}

static bool
index_names_pkg(const std::string &index_path, const std::string &pkg_dir)
{
	FILE *f = fopen(index_path.c_str(), "re");
	if (f == nullptr)
		return false;
	char net[32];
	char exec_path[1024];
	bool ok = fgets(net, sizeof(net), f) != nullptr
		&& fgets(exec_path, sizeof(exec_path), f) != nullptr;
	fclose(f);
	if (!ok)
		return false;
	size_t n = strlen(exec_path);
	if (n > 0 && exec_path[n - 1] == '\n')
		exec_path[n - 1] = '\0';
	std::string path = exec_path;
	std::string prefix = pkg_dir + "/";
	if (path.compare(0, prefix.size(), prefix) != 0)
		return false;
	if (path.find("/../") != std::string::npos
		|| path.find("/./") != std::string::npos)
		return false;
	return true;
}

static kpac_status
cli_conflict(const CliStage &stage)
{
	for (size_t i = 0; i < stage.cmds.size(); i++) {
		std::string link = stage.bin + "/" + stage.cmds[i].name;
		struct stat st;
		if (lstat(link.c_str(), &st) != 0) {
			if (errno == ENOENT)
				continue;
			return KPAC_ERR_IO;
		}
		std::string index = stage.index_dir + "/" + stage.cmds[i].name;
		if (!index_names_pkg(index, stage.pkg_dir))
			return KPAC_ERR_META;
	}
	return KPAC_OK;
}

static kpac_status
cli_stage(const kpac *pkg, Attempt &attempt, CliStage *stage)
{
	kpac_status st = cli_dirs(pkg->name, stage);
	if (st != KPAC_OK)
		return st;
	st = cli_collect(pkg, &stage->cmds);
	if (st != KPAC_OK)
		return st;
	st = mkdir_p(stage->bin);
	if (st != KPAC_OK)
		return st;
	st = mkdir_p(stage->root);
	if (st != KPAC_OK)
		return st;
	st = mkdir_p(stage->index_dir);
	if (st != KPAC_OK)
		return st;
	st = mkdir_p(stage->pkg_dir);
	if (st != KPAC_OK)
		return st;
	st = cli_conflict(*stage);
	if (st != KPAC_OK)
		return st;
	const char *net = pkg->net == 1 ? "net no" : "net yes";
	for (size_t i = 0; i < stage->cmds.size(); i++) {
		const CliCommand &cmd = stage->cmds[i];
		const KpacMember &m = pkg->members[cmd.index];
		std::vector<uint8_t> raw;
		st = decode_member(pkg, m, raw);
		if (st != KPAC_OK)
			return st;
		std::string elf_final = stage->pkg_dir + "/" + cmd.name;
		std::string elf_tmp = elf_final + ".kpac-new";
		std::string idx_tmp = stage->index_dir + "/" + cmd.name + ".kpac-new";
		std::string link_tmp = stage->bin + "/" + cmd.name + ".kpac-new";
		st = write_new_file(elf_tmp, raw.empty() ? nullptr : raw.data(),
			raw.size(), 0755);
		if (st != KPAC_OK)
			return st;
		attempt.blobs.push_back(elf_tmp);
		std::string idx = std::string(net) + "\n" + elf_final + "\n";
		st = write_new_file(idx_tmp, idx.data(), idx.size(), 0644);
		if (st != KPAC_OK)
			return st;
		attempt.blobs.push_back(idx_tmp);
		if (unlink(link_tmp.c_str()) != 0 && errno != ENOENT)
			return KPAC_ERR_IO;
		if (symlink(kCliRunner, link_tmp.c_str()) != 0)
			return KPAC_ERR_IO;
		attempt.blobs.push_back(link_tmp);
	}
	return KPAC_OK;
}

static void
unlink_cli_name(const CliStage &stage, const std::string &name)
{
	if (!kpac_cli_cmd_ok(name))
		return;
	std::string index = stage.index_dir + "/" + name;
	std::string elf = stage.pkg_dir + "/" + name;
	unlink((elf + ".kpac-new").c_str());
	unlink((index + ".kpac-new").c_str());
	unlink((stage.bin + "/" + name + ".kpac-new").c_str());
	if (!index_names_pkg(index, stage.pkg_dir)) {
		unlink(elf.c_str());
		return;
	}
	unlink((stage.bin + "/" + name).c_str());
	unlink(index.c_str());
	unlink(elf.c_str());
}

static kpac_status
rename_over(const std::string &tmp, const std::string &dest)
{
	if (rename(tmp.c_str(), dest.c_str()) != 0) {
		unlink(tmp.c_str());
		return KPAC_ERR_IO;
	}
	return KPAC_OK;
}

/* Temps were written beside the live names. Rename them only after
   COMMIT. A name the new package dropped is removed here too. */
static kpac_status
cli_publish(CliStage *stage)
{
	for (size_t i = 0; i < stage->retired.size(); i++) {
		bool keep = false;
		for (size_t c = 0; c < stage->cmds.size(); c++) {
			if (stage->cmds[c].name == stage->retired[i])
				keep = true;
		}
		if (!keep)
			unlink_cli_name(*stage, stage->retired[i]);
	}
	for (size_t i = 0; i < stage->cmds.size(); i++) {
		const std::string &name = stage->cmds[i].name;
		kpac_status st = rename_over(stage->pkg_dir + "/" + name + ".kpac-new",
			stage->pkg_dir + "/" + name);
		if (st != KPAC_OK)
			return st;
		st = rename_over(stage->index_dir + "/" + name + ".kpac-new",
			stage->index_dir + "/" + name);
		if (st != KPAC_OK)
			return st;
		st = rename_over(stage->bin + "/" + name + ".kpac-new",
			stage->bin + "/" + name);
		if (st != KPAC_OK)
			return st;
	}
	if (stage->cmds.empty())
		rmdir(stage->pkg_dir.c_str());
	return KPAC_OK;
}

static kpac_status
cli_retired_names(PGconn *conn, const char *package,
	std::vector<std::string> *out)
{
	const char *nv[1] = { package };
	PGresult *cat = nullptr;
	kpac_status st = sql_rows(conn,
		"SELECT COALESCE(category, 'app') FROM packages WHERE name=$1",
		1, nv, &cat);
	if (st != KPAC_OK)
		return st;
	std::string category;
	if (PQntuples(cat) > 0 && !PQgetisnull(cat, 0, 0))
		category = PQgetvalue(cat, 0, 0);
	PQclear(cat);
	if (category != "cli")
		return KPAC_OK;
	PGresult *rows = nullptr;
	st = sql_rows(conn,
		"SELECT path FROM package_manifest WHERE package_name=$1 AND attr_name='' AND kind='file'",
		1, nv, &rows);
	if (st != KPAC_OK)
		return st;
	for (int i = 0; i < PQntuples(rows); i++) {
		if (PQgetisnull(rows, i, 0))
			continue;
		std::string path = PQgetvalue(rows, i, 0);
		if (!path.empty() && path[0] == '/')
			path.erase(0, 1);
		std::string leaf;
		if (!kpac_cli_bindir(path, &leaf) || !kpac_cli_cmd_ok(leaf))
			continue;
		out->push_back(leaf);
	}
	PQclear(rows);
	return KPAC_OK;
}

struct ProgFile {
	std::string tmp;
	std::string final_path;
};
static const char kStorePackage[] = "depot";
static bool core_package(const std::string &name);
static bool core_path_denied(const std::string &package,
	const std::string &path);
static bool member_disk_ok(const std::string &package, const std::string &path,
	bool lib);
static kpac_status stage_one(const kpac *pkg, const KpacMember &m,
	const std::vector<uint8_t> *raw, Attempt &attempt,
	std::vector<ProgFile> *out);
static kpac_status publish_programs(const std::vector<ProgFile> &files);

/* An app file that member_disk_ok will not place used to be skipped,
   and activation still returned OK. Refuse it before any blob or row
   is written. cli keeps its own path. A library package is checked
   above. kanso-sdk still passes through sdk_file_ok inside
   member_disk_ok. Directories are not files. */
static kpac_status
refuse_outside_files(const kpac *pkg)
{
	if (pkg->cli || pkg->lib)
		return KPAC_OK;
	for (size_t i = 0; i < pkg->members.size(); i++) {
		const KpacMember &m = pkg->members[i];
		if (m.kind != 2 && m.kind != 3)
			continue;
		std::string abs = std::string("/") + m.path;
		if (member_disk_ok(pkg->name, abs, false))
			continue;
		fprintf(stderr, "kpac-activate: refused %s\n", abs.c_str());
		return KPAC_ERR_META;
	}
	return KPAC_OK;
}

static kpac_status
activate_impl(PGconn *conn, const kpac *pkg, const kpac_activate_opts *opts)
{
	if (conn == nullptr || pkg == nullptr)
		return KPAC_ERR_USAGE;
	const char *scope = opts != nullptr ? opts->scope : nullptr;
	if (scope != nullptr && strcmp(scope, "system") != 0)
		return KPAC_ERR_USAGE;
	kpac_status st = require_writer(conn);
	if (st != KPAC_OK)
		return st;

	kpac_status vst = kpac_verify(const_cast<kpac *>(pkg));
	bool header_fail = vst == KPAC_ERR_CHECKSUM && pkg->fail_kind == "header";
	std::string stored;
	if (opts != nullptr && opts->kpac_path != nullptr)
		stored = opts->kpac_path;
	else {
		stored = "/usr/share/kanso/packages/" + pkg->name + "-"
			+ pkg->version + "-" + pkg->architecture + ".kpac";
	}
	if (vst != KPAC_ERR_FORMAT && !header_fail)
		warn_signature(pkg, stored);
	if (vst != KPAC_OK)
		return vst;
	if (!kpac_cpu_supports(pkg->cpu_level)) {
		fprintf(stderr, "this CPU cannot run %s\n", pkg->name.c_str());
		return KPAC_ERR_META;
	}
	if (pkg->cli) {
		if (!pkg->applets.empty())
			return KPAC_ERR_META;
		if (pkg->launches.empty()) {
			std::vector<CliCommand> probe;
			st = cli_collect(pkg, &probe);
			if (st != KPAC_OK)
				return st;
		}
	}
	if (core_package(pkg->name)
		&& (pkg->name != kStorePackage || opts == nullptr
			|| opts->core_update != 1 || pkg->cli || pkg->lib))
		return KPAC_ERR_META;
	if (pkg->lib && (!pkg->applets.empty() || !kpac_cli_pkg_ok(pkg->name)))
		return KPAC_ERR_META;
	for (size_t i = 0; i < pkg->members.size(); i++) {
		const KpacMember &m = pkg->members[i];
		if (pkg->lib) {
			bool ok = m.kind == 1
				? kpac_lib_dir_ok(pkg->name, m.path)
				: kpac_lib_file_ok(pkg->name, m.path);
			if (!ok)
				return KPAC_ERR_META;
		} else if (kpac_in_lib_tree(m.path)
			&& !(m.kind == 1 && m.path == "usr/lib/kanso/lib")) {
			return KPAC_ERR_META;
		}
	}
	for (size_t i = 0; i < pkg->members.size(); i++) {
		if (core_path_denied(pkg->name,
				std::string("/") + pkg->members[i].path))
			return KPAC_ERR_META;
	}
	for (size_t i = 0; i < pkg->applets.size(); i++) {
		if (core_path_denied(pkg->name, pkg->applets[i].exec_path))
			return KPAC_ERR_META;
	}
	st = refuse_outside_files(pkg);
	if (st != KPAC_OK)
		return st;

	const char *name_vals[1] = { pkg->name.c_str() };

	std::string dir = blob_dir_of(opts != nullptr ? opts->blob_dir : nullptr);
	bool has_binary = false;
	int owned = 0;
	for (size_t i = 0; i < pkg->members.size(); i++) {
		const KpacMember &m = pkg->members[i];
		bool shared = m.kind == 1 && shared_prefix(m.path);
		if (!shared)
			owned++;
		if ((m.kind == 2 || m.kind == 4) && (m.mode & 0111) != 0)
			has_binary = true;
	}

	Attempt attempt(conn);
	std::vector<std::string> uuids(pkg->members.size());
	std::vector<std::string> blob_paths(pkg->members.size());
	std::vector<ProgFile> programs;
	for (size_t i = 0; i < pkg->members.size(); i++) {
		const KpacMember &m = pkg->members[i];
		if (m.kind != 2 && m.kind != 4)
			continue;
		std::vector<uint8_t> raw;
		st = decode_member(pkg, m, raw);
		if (st != KPAC_OK)
			return st;
		st = put_blob(dir, raw.empty() ? nullptr : raw.data(), raw.size(),
			uuids[i], blob_paths[i]);
		if (st != KPAC_OK)
			return st;
		attempt.blobs.push_back(blob_paths[i]);
		struct stat stbuf;
		if (stat(blob_paths[i].c_str(), &stbuf) != 0
			|| stbuf.st_size < 0
			|| (uint64_t)stbuf.st_size < m.raw_size)
			return KPAC_ERR_IO;
		st = stage_one(pkg, m, &raw, attempt, &programs);
		if (st != KPAC_OK)
			return st;
	}
	for (size_t i = 0; i < pkg->members.size(); i++) {
		const KpacMember &m = pkg->members[i];
		if (m.kind != 3)
			continue;
		st = stage_one(pkg, m, nullptr, attempt, &programs);
		if (st != KPAC_OK)
			return st;
	}
	/* The Deskbar menu symlink is not in the older signed archives.
	   The image seeder records it, so uninstall removes it. Write it
	   back from the applet row, and own it, so the next uninstall
	   removes it again. */
	std::vector<KpacMember> menu_links;
	for (size_t i = 0; i < pkg->applets.size(); i++) {
		const KpacApplet &ap = pkg->applets[i];
		if (ap.menu_name.empty() || ap.menu_name == "."
			|| ap.menu_name == ".."
			|| ap.menu_name.find('/') != std::string::npos)
			continue;
		std::string rel = std::string("usr/share/kanso/deskbar/menu/")
			+ ap.section + "/" + ap.menu_name;
		bool have = false;
		for (size_t m = 0; m < pkg->members.size(); m++) {
			if (pkg->members[m].path == rel)
				have = true;
		}
		if (have)
			continue;
		KpacMember extra;
		memset(extra.sha256, 0, sizeof(extra.sha256));
		extra.kind = 3;
		extra.entry_compression = 0;
		extra.mode = 0777;
		extra.raw_size = 0;
		extra.payload_offset = 0;
		extra.payload_size = 0;
		extra.path = rel;
		const char *top = "apps";
		if (ap.section == "Preferences")
			top = "preferences";
		else if (ap.section == "Demos")
			top = "demos";
		extra.link_target = std::string("../../../") + top + "/"
			+ ap.menu_name;
		st = stage_one(pkg, extra, nullptr, attempt, &programs);
		if (st != KPAC_OK)
			return st;
		menu_links.push_back(extra);
		owned++;
	}

	CliStage cli;
	KpacLaunchStage launch;
	if (pkg->cli && pkg->launches.empty()) {
		st = cli_stage(pkg, attempt, &cli);
		if (st != KPAC_OK)
			return st;
	}
	if (!pkg->launches.empty()) {
		st = kpac_launch_stage(pkg, uuids, &launch);
		if (st != KPAC_OK)
			return st;
		for (size_t i = 0; i < launch.temps.size(); i++)
			attempt.blobs.push_back(launch.temps[i]);
	}

	PGresult *began = PQexec(conn, "BEGIN");
	if (began == nullptr || PQresultStatus(began) != PGRES_COMMAND_OK) {
		if (began != nullptr)
			PQclear(began);
		return KPAC_ERR_IO;
	}
	PQclear(began);
	attempt.open_tx = true;

	PGresult *locked = nullptr;
	st = sql_rows(conn,
		"SELECT activated_at FROM packages WHERE name=$1 FOR UPDATE",
		1, name_vals, &locked);
	if (st != KPAC_OK)
		return st;
	bool row = PQntuples(locked) > 0;
	bool active = at_active(locked);
	PQclear(locked);
	// An installed package is replaced in this same transaction. The old
	// file rows go first, then the new manifest is inserted, then COMMIT.
	std::vector<std::string> replaced_blobs;
	if (active) {
		st = drop_owned_files(conn, pkg->name.c_str(), &replaced_blobs);
		if (st != KPAC_OK)
			return st;
	}
	if (row) {
		st = cli_retired_names(conn, pkg->name.c_str(), &cli.retired);
		if (st != KPAC_OK)
			return st;
		if (!cli.retired.empty() && cli.bin.empty()) {
			st = cli_dirs(pkg->name, &cli);
			if (st != KPAC_OK)
				return st;
		}
	}

	const char *trust = kpac_signature_present(pkg) ? "present" : "unsigned";
	const char *has_text = has_binary ? "true" : "false";
	const char *category = pkg->lib ? "lib" : (pkg->cli ? "cli" : "app");
	/* A library is the machine's, not one account's. It stays while any
	   account's package needs it. */
	const char *owner = pkg->lib ? "system" : "admin";
	if (!row) {
		const char *vals[9] = {
			pkg->name.c_str(), pkg->summary.c_str(), pkg->version.c_str(),
			pkg->architecture.c_str(), stored.c_str(), trust, has_text,
			owner, category
		};
		st = sql_exec(conn,
			"INSERT INTO packages (name, display_name, version, architecture, summary, kpac_path, trust, scope, has_binary, installed_by, category) VALUES ($1, $2, $3, $4, $2, $5, $6, 'system', $7::boolean, $8, $9)",
			9, vals);
	} else {
		const char *vals[8] = {
			pkg->name.c_str(), pkg->summary.c_str(), pkg->version.c_str(),
			pkg->architecture.c_str(), stored.c_str(), trust, has_text,
			category
		};
		st = sql_exec(conn,
			"UPDATE packages SET display_name=$2, version=$3, architecture=$4, summary=$2, kpac_path=$5, trust=$6, scope='system', has_binary=$7::boolean, category=$8, installed_by = CASE WHEN $8 = 'lib' THEN 'system' ELSE installed_by END WHERE name=$1",
			8, vals);
	}
	if (st != KPAC_OK)
		return st;

	st = sql_exec(conn, "DELETE FROM package_manifest WHERE package_name=$1",
		1, name_vals);
	if (st != KPAC_OK)
		return st;
	st = delete_resolvables(conn, pkg->name.c_str());
	if (st != KPAC_OK)
		return st;
	st = sql_exec(conn, "DELETE FROM applets WHERE package=$1", 1, name_vals);
	if (st != KPAC_OK)
		return st;

	int seq = 0;
	for (size_t i = 0; i < pkg->members.size(); i++) {
		const KpacMember &m = pkg->members[i];
		const char *kind = member_kind(m.kind);
		if (kind == nullptr)
			return KPAC_ERR_FORMAT;
		std::string path = std::string("/") + m.path;
		char seq_buf[16];
		char mode_buf[16];
		char raw_buf[32];
		snprintf(seq_buf, sizeof(seq_buf), "%d", seq);
		snprintf(mode_buf, sizeof(mode_buf), "%u", (unsigned)(m.mode & 0777));
		std::string sha;
		const char *link = "";
		const char *raw_text = "0";
		if (m.kind == 2 || m.kind == 4) {
			kpac_hex_encode(m.sha256, 32, sha);
			snprintf(raw_buf, sizeof(raw_buf), "%llu",
				(unsigned long long)m.raw_size);
			raw_text = raw_buf;
		} else if (m.kind == 3) {
			link = m.link_target.c_str();
		}
		std::string empty_bytea = bytea_text(nullptr, 0);
		const char *vals[11] = {
			pkg->name.c_str(), path.c_str(), kind, "", "0",
			empty_bytea.c_str(), seq_buf, mode_buf, link, raw_text,
			sha.c_str()
		};
		st = sql_exec(conn,
			"INSERT INTO package_manifest (package_name, path, kind, attr_name, attr_type_code, attr_value, seq, mode, link_target, raw_size, blob_sha256) VALUES ($1, $2, $3, $4, $5::integer, $6::bytea, $7::integer, $8::integer, $9, $10::bigint, $11)",
			11, vals);
		if (st != KPAC_OK)
			return st;
		seq++;
		for (size_t a = 0; a < m.attrs.size(); a++) {
			const KpacAttr &at = m.attrs[a];
			snprintf(seq_buf, sizeof(seq_buf), "%d", seq);
			char tc_buf[16];
			snprintf(tc_buf, sizeof(tc_buf), "%u", at.type_code);
			std::string aval = bytea_text(at.value.empty() ? nullptr
				: at.value.data(), at.value.size());
			const char *av[7] = {
				pkg->name.c_str(), path.c_str(), kind, at.name.c_str(),
				tc_buf, aval.c_str(), seq_buf
			};
			st = sql_exec(conn,
				"INSERT INTO package_manifest (package_name, path, kind, attr_name, attr_type_code, attr_value, seq) VALUES ($1, $2, $3, $4, $5::integer, $6::bytea, $7::integer)",
				7, av);
			if (st != KPAC_OK)
				return st;
			seq++;
		}
	}
	for (size_t i = 0; i < menu_links.size(); i++) {
		const KpacMember &m = menu_links[i];
		char seq_buf[16];
		char mode_buf[16];
		snprintf(seq_buf, sizeof(seq_buf), "%d", seq);
		snprintf(mode_buf, sizeof(mode_buf), "%u",
			(unsigned)(m.mode & 0777));
		std::string path = std::string("/") + m.path;
		std::string empty_bytea = bytea_text(nullptr, 0);
		const char *vals[11] = {
			pkg->name.c_str(), path.c_str(), "symlink", "", "0",
			empty_bytea.c_str(), seq_buf, mode_buf,
			m.link_target.c_str(), "0", ""
		};
		st = sql_exec(conn,
			"INSERT INTO package_manifest (package_name, path, kind, attr_name, attr_type_code, attr_value, seq, mode, link_target, raw_size, blob_sha256) VALUES ($1, $2, $3, $4, $5::integer, $6::bytea, $7::integer, $8::integer, $9, $10::bigint, $11)",
			11, vals);
		if (st != KPAC_OK)
			return st;
		seq++;
	}

	for (size_t i = 0; i < pkg->resolvables.size(); i++) {
		const KpacResolvable &r = pkg->resolvables[i];
		const char *kind = kpac_kind_word(r.kind);
		const char *op = kpac_op_word(r.op);
		if (kind == nullptr || op == nullptr)
			return KPAC_ERR_FORMAT;
		const char *vals[5] = {
			pkg->name.c_str(), kind, r.name.c_str(), op, r.version.c_str()
		};
		st = sql_exec(conn,
			"INSERT INTO package_resolvables (package_name, scope, kind, name, op, version) VALUES ($1, 'system', $2, $3, $4, $5)",
			5, vals);
		if (st != KPAC_OK)
			return st;
	}

	long long root = 0;
	st = root_id(conn, root);
	if (st != KPAC_OK)
		return st;

	for (size_t i = 0; i < pkg->members.size(); i++) {
		const KpacMember &m = pkg->members[i];
		std::string path = std::string("/") + m.path;
		std::vector<std::string> comps;
		if (!split_abs(path, comps))
			return KPAC_ERR_META;
		bool shared = m.kind == 1 && shared_prefix(m.path);
		if (shared) {
			long long cur = root;
			for (size_t c = 0; c < comps.size(); c++) {
				bool found = false;
				long long id = 0;
				std::string type;
				st = lookup_child(conn, cur, comps[c], found, id, type);
				if (st != KPAC_OK)
					return st;
				if (!found) {
					st = insert_dir(conn, cur, comps[c], nullptr, id);
					if (st != KPAC_OK)
						return st;
				} else if (type != "dir") {
					return KPAC_ERR_META;
				}
				cur = id;
			}
			continue;
		}

		long long parent = root;
		for (size_t c = 0; c + 1 < comps.size(); c++) {
			bool found = false;
			long long id = 0;
			std::string type;
			st = lookup_child(conn, parent, comps[c], found, id, type);
			if (st != KPAC_OK)
				return st;
			if (!found || type != "dir")
				return KPAC_ERR_META;
			parent = id;
		}
		const std::string &leaf = comps[comps.size() - 1];
		bool found = false;
		long long id = 0;
		std::string type;
		st = lookup_child(conn, parent, leaf, found, id, type);
		if (st != KPAC_OK)
			return st;

		char pbuf[32];
		char mode_buf[16];
		snprintf(pbuf, sizeof(pbuf), "%lld", parent);
		snprintf(mode_buf, sizeof(mode_buf), "%u", (unsigned)(m.mode & 0777));

		if (m.kind == 1) {
			if (!found) {
				st = insert_dir(conn, parent, leaf, mode_buf, id);
				if (st != KPAC_OK)
					return st;
			} else if (type != "dir") {
				return KPAC_ERR_META;
			} else {
				char ibuf[32];
				snprintf(ibuf, sizeof(ibuf), "%lld", id);
				const char *rv[1] = { ibuf };
				PGresult *ref = nullptr;
				st = sql_rows(conn,
					"SELECT file_id FROM package_files WHERE file_id=$1::bigint LIMIT 1",
					1, rv, &ref);
				if (st != KPAC_OK)
					return st;
				bool owned_already = PQntuples(ref) > 0;
				PQclear(ref);
				if (owned_already)
					return KPAC_ERR_META;
				const char *uv[2] = { ibuf, mode_buf };
				st = sql_exec(conn,
					"UPDATE files SET permissions=$2::integer WHERE id=$1::bigint",
					2, uv);
				if (st != KPAC_OK)
					return st;
			}
		} else if (found) {
			return KPAC_ERR_META;
		} else if (m.kind == 2 || m.kind == 4) {
			if (uuids[i].empty())
				return KPAC_ERR_IO;
			struct stat stbuf;
			if (stat(blob_paths[i].c_str(), &stbuf) != 0
				|| stbuf.st_size < 0
				|| (uint64_t)stbuf.st_size < m.raw_size)
				return KPAC_ERR_IO;
			char sz[32];
			snprintf(sz, sizeof(sz), "%llu",
				(unsigned long long)m.raw_size);
			const char *vals[5] = {
				pbuf, leaf.c_str(), uuids[i].c_str(), sz, mode_buf
			};
			st = insert_returning(conn,
				"INSERT INTO files (parent_id, name, type, blob_uuid, blob_size, permissions, owner_role) VALUES ($1::bigint, $2, 'file', $3, $4::bigint, $5::integer, COALESCE((SELECT owner_role FROM files WHERE id=$1::bigint), 'system')) RETURNING id",
				5, vals, id);
			if (st != KPAC_OK)
				return st;
			for (size_t a = 0; a < m.attrs.size(); a++) {
				const KpacAttr &at = m.attrs[a];
				char idbuf[32];
				char tc_buf[16];
				snprintf(idbuf, sizeof(idbuf), "%lld", id);
				snprintf(tc_buf, sizeof(tc_buf), "%u", at.type_code);
				std::string aval = bytea_text(at.value.empty() ? nullptr
					: at.value.data(), at.value.size());
				const char *av[4] = {
					idbuf, at.name.c_str(), tc_buf, aval.c_str()
				};
				st = sql_exec(conn,
					"INSERT INTO file_attributes (file_id, name, type_code, value) VALUES ($1::bigint, $2, $3::integer, $4::bytea)",
					4, av);
				if (st != KPAC_OK)
					return st;
			}
		} else if (m.kind == 3) {
			const char *vals[4] = {
				pbuf, leaf.c_str(), m.link_target.c_str(), mode_buf
			};
			st = insert_returning(conn,
				"INSERT INTO files (parent_id, name, type, link_target, permissions, owner_role) VALUES ($1::bigint, $2, 'symlink', $3, $4::integer, COALESCE((SELECT owner_role FROM files WHERE id=$1::bigint), 'system')) RETURNING id",
				4, vals, id);
			if (st != KPAC_OK)
				return st;
		} else {
			return KPAC_ERR_FORMAT;
		}

		char idbuf[32];
		snprintf(idbuf, sizeof(idbuf), "%lld", id);
		const char *lv[3] = { pkg->name.c_str(), idbuf, path.c_str() };
		st = sql_exec(conn,
			"INSERT INTO package_files (package_name, file_id, file_path) VALUES ($1, $2::bigint, $3)",
			3, lv);
		if (st != KPAC_OK)
			return st;
	}

	for (size_t i = 0; i < pkg->applets.size(); i++) {
		const KpacApplet &ap = pkg->applets[i];
		const char *vals[3] = {
			pkg->name.c_str(), ap.menu_name.c_str(), ap.exec_path.c_str()
		};
		st = sql_exec(conn,
			"INSERT INTO applets (package, name, path) VALUES ($1, $2, $3)",
			3, vals);
		if (st != KPAC_OK)
			return st;
	}

	std::vector<std::string> tab;
	st = load_tab(tab);
	if (st != KPAC_OK)
		return st;
	for (size_t i = 0; i < pkg->applets.size(); i++) {
		const KpacApplet &ap = pkg->applets[i];
		if (tab_has(tab, ap.section, ap.menu_name))
			continue;
		const char *kv[2] = { ap.section.c_str(), ap.menu_name.c_str() };
		PGresult *ex = nullptr;
		st = sql_rows(conn,
			"SELECT name FROM applications WHERE section=$1 AND name=$2",
			2, kv, &ex);
		if (st != KPAC_OK)
			return st;
		bool exists = PQntuples(ex) > 0;
		PQclear(ex);
		if (exists)
			continue;
		std::string signature;
		std::string icon = bytea_text(nullptr, 0);
		for (size_t mi = 0; mi < pkg->members.size(); mi++) {
			const KpacMember &m = pkg->members[mi];
			if (!kpac_is_exec_member(ap.exec_path, m.path, m.kind, m.mode))
				continue;
			for (size_t a = 0; a < m.attrs.size(); a++) {
				const KpacAttr &at = m.attrs[a];
				if (at.name == "BEOS:APP_SIG") {
					const char *sp = at.value.empty() ? ""
						: reinterpret_cast<const char *>(at.value.data());
					if (kpac_utf8_ok(sp, at.value.size()))
						signature.assign(sp, at.value.size());
				} else if (at.name == "BEOS:ICON") {
					icon = bytea_text(at.value.empty() ? nullptr
						: at.value.data(), at.value.size());
				}
			}
			break;
		}
		const char *vals[6] = {
			ap.section.c_str(), ap.menu_name.c_str(), ap.exec_path.c_str(),
			signature.c_str(), icon.c_str(), pkg->name.c_str()
		};
		st = sql_exec(conn,
			"INSERT INTO applications (section, name, path, signature, icon, origin) VALUES ($1, $2, $3, $4, $5::bytea, $6)",
			6, vals);
		if (st != KPAC_OK)
			return st;
	}

	char count_buf[16];
	char now_buf[32];
	snprintf(count_buf, sizeof(count_buf), "%d", owned);
	snprintf(now_buf, sizeof(now_buf), "%lld", (long long)time(nullptr));
	const char *uv[3] = { pkg->name.c_str(), count_buf, now_buf };
	st = sql_exec(conn,
		"UPDATE packages SET installed=true, file_count=$2::integer, activated_at=$3::bigint WHERE name=$1",
		3, uv);
	if (st != KPAC_OK)
		return st;

	PGresult *committed = PQexec(conn, "COMMIT");
	if (committed == nullptr
		|| PQresultStatus(committed) != PGRES_COMMAND_OK) {
		if (committed != nullptr)
			PQclear(committed);
		return KPAC_ERR_IO;
	}
	PQclear(committed);
	attempt.keep();
	if (pkg->cli || !cli.retired.empty()) {
		st = cli_publish(&cli);
		if (st != KPAC_OK)
			return st;
	}
	if (!launch.renames.empty() || !launch.retire.empty()) {
		st = kpac_launch_publish(&launch);
		if (st != KPAC_OK)
			return st;
	}
	st = publish_programs(programs);
	if (st != KPAC_OK)
		return st;
	return unlink_unreferenced(conn, dir, replaced_blobs);
}

static kpac_status
unlink_unreferenced(PGconn *conn, const std::string &dir,
	const std::vector<std::string> &uuids)
{
	kpac_status st = KPAC_OK;
	for (size_t i = 0; i < uuids.size(); i++) {
		if (!uuid_text_ok(uuids[i].c_str()))
			continue;
		bool again = false;
		for (size_t j = 0; j < i; j++) {
			if (uuids[j] == uuids[i])
				again = true;
		}
		if (again)
			continue;
		const char *vals[1] = { uuids[i].c_str() };
		PGresult *r = nullptr;
		kpac_status q = sql_rows(conn,
			"SELECT 1 FROM files WHERE blob_uuid=$1 LIMIT 1", 1, vals, &r);
		if (q != KPAC_OK)
			return q;
		bool used = PQntuples(r) > 0;
		PQclear(r);
		if (used)
			continue;
		std::string path = dir + "/" + uuids[i] + ".blob";
		if (unlink(path.c_str()) != 0 && errno != ENOENT)
			st = KPAC_ERR_IO;
	}
	return st;
}

// Deletes the package's file rows and remembers blob uuids. The package
// row itself stays. Caller holds the transaction.
static kpac_status
drop_owned_files(PGconn *conn, const char *package_name,
	std::vector<std::string> *uuids)
{
	const char *nv[1] = { package_name };
	PGresult *blobs = nullptr;
	kpac_status st = sql_rows(conn,
		"SELECT f.blob_uuid FROM package_files pf JOIN files f ON f.id=pf.file_id WHERE pf.package_name=$1 AND f.blob_uuid IS NOT NULL",
		1, nv, &blobs);
	if (st != KPAC_OK)
		return st;
	if (uuids != nullptr) {
		for (int i = 0; i < PQntuples(blobs); i++) {
			if (!PQgetisnull(blobs, i, 0))
				uuids->push_back(PQgetvalue(blobs, i, 0));
		}
	}
	PQclear(blobs);

	PGresult *rows = nullptr;
	st = sql_rows(conn,
		"SELECT pf.file_id, f.type FROM package_files pf JOIN files f ON f.id=pf.file_id WHERE pf.package_name=$1 ORDER BY length(pf.file_path) DESC, pf.file_path DESC",
		1, nv, &rows);
	if (st != KPAC_OK)
		return st;
	std::vector<long long> ids;
	std::vector<std::string> types;
	for (int i = 0; i < PQntuples(rows); i++) {
		if (PQgetisnull(rows, i, 0)) {
			PQclear(rows);
			return KPAC_ERR_IO;
		}
		ids.push_back(strtoll(PQgetvalue(rows, i, 0), nullptr, 10));
		types.push_back(PQgetisnull(rows, i, 1) ? "" : PQgetvalue(rows, i, 1));
	}
	PQclear(rows);

	for (size_t i = 0; i < ids.size(); i++) {
		if (types[i] == "dir") {
			char ibuf[32];
			snprintf(ibuf, sizeof(ibuf), "%lld", ids[i]);
			const char *cv[1] = { ibuf };
			PGresult *kids = nullptr;
			st = sql_rows(conn, "SELECT id FROM files WHERE parent_id=$1::bigint",
				1, cv, &kids);
			if (st != KPAC_OK)
				return st;
			for (int k = 0; k < PQntuples(kids); k++) {
				long long cid = strtoll(PQgetvalue(kids, k, 0), nullptr, 10);
				bool in_set = false;
				for (size_t j = 0; j < ids.size(); j++) {
					if (ids[j] == cid)
						in_set = true;
				}
				if (!in_set) {
					PQclear(kids);
					return KPAC_ERR_META;
				}
			}
			PQclear(kids);
		}
		char ibuf[32];
		snprintf(ibuf, sizeof(ibuf), "%lld", ids[i]);
		const char *dv[1] = { ibuf };
		st = sql_exec(conn, "DELETE FROM files WHERE id=$1::bigint", 1, dv);
		if (st != KPAC_OK)
			return st;
	}

	return sql_exec(conn, "DELETE FROM package_files WHERE package_name=$1",
		1, nv);
}

// A program the package owns. Shared directories are not programs.
static bool
program_path_ok(const std::string &path)
{
	if (path.size() < 10 || path[0] != '/')
		return false;
	if (path.find('\n') != std::string::npos
		|| path.find('\r') != std::string::npos)
		return false;
	/* /usr/lib/kanso/lib belongs to kind lib, not to every package that
	   may write under /usr/lib/kanso/. */
	if (kpac_in_lib_tree(path.substr(1)))
		return false;
	static const char *kPrefix[] = {
		"/usr/bin/",
		"/usr/lib/kanso/",
		"/usr/share/kanso/",
		"/usr/lib/iceweasel/",
		"/usr/lib/mailhound/",
	};
	bool prefixed = false;
	for (size_t i = 0; i < sizeof(kPrefix) / sizeof(kPrefix[0]); i++) {
		size_t n = strlen(kPrefix[i]);
		if (path.size() > n && path.compare(0, n, kPrefix[i]) == 0)
			prefixed = true;
	}
	if (!prefixed)
		return false;
	size_t i = 0;
	while (i < path.size()) {
		if (path[i] == '/')
			i++;
		size_t j = path.find('/', i);
		if (j == std::string::npos)
			j = path.size();
		if (j == i)
			return false;
		std::string comp = path.substr(i, j - i);
		if (comp == "." || comp == "..")
			return false;
		i = j;
	}
	return path.back() != '/';
}

static kpac_status
collect_text(PGconn *conn, const char *sql, const char *const *vals,
	std::vector<std::string> *out)
{
	PGresult *rows = nullptr;
	kpac_status st = sql_rows(conn, sql, 1, vals, &rows);
	if (st != KPAC_OK)
		return st;
	for (int i = 0; i < PQntuples(rows); i++) {
		if (!PQgetisnull(rows, i, 0) && PQgetvalue(rows, i, 0)[0] != '\0')
			out->push_back(PQgetvalue(rows, i, 0));
	}
	PQclear(rows);
	return KPAC_OK;
}

static const char *
tab_path(void)
{
	const char *path = getenv("KANSO_APPLIST");
	if (path == nullptr || path[0] == '\0')
		return "/usr/share/kanso/deskbar/applications.tab";
	return path;
}

// Drop menu lines whose program path is one this package installed.
// The replacement is written beside the list and renamed after COMMIT.
static kpac_status
prepare_tab(const std::vector<std::string> &paths, std::string *pending)
{
	pending->clear();
	if (paths.empty())
		return KPAC_OK;
	const char *path = tab_path();
	FILE *f = fopen(path, "rb");
	if (f == nullptr)
		return errno == ENOENT ? KPAC_OK : KPAC_ERR_IO;
	std::string data;
	char buf[4096];
	bool too_big = false;
	while (true) {
		size_t n = fread(buf, 1, sizeof(buf), f);
		if (n > 0)
			data.append(buf, n);
		if (data.size() > 262144) {
			too_big = true;
			break;
		}
		if (n < sizeof(buf))
			break;
	}
	int err = ferror(f);
	fclose(f);
	if (err != 0 || too_big)
		return KPAC_ERR_IO;
	std::string next;
	bool dropped = false;
	size_t i = 0;
	while (i < data.size()) {
		size_t line = i;
		while (i < data.size() && data[i] != '\n')
			i++;
		size_t end = i;
		if (i < data.size() && data[i] == '\n')
			i++;
		std::string one = data.substr(line, end - line);
		if (!one.empty() && one[one.size() - 1] == '\r')
			one.erase(one.size() - 1);
		size_t t1 = one.find('\t');
		size_t t2 = t1 == std::string::npos ? t1 : one.find('\t', t1 + 1);
		bool drop = false;
		if (t2 != std::string::npos) {
			std::string prog = one.substr(t2 + 1);
			size_t t3 = prog.find('\t');
			if (t3 != std::string::npos)
				prog.resize(t3);
			for (size_t p = 0; p < paths.size(); p++) {
				if (paths[p] == prog)
					drop = true;
			}
		}
		if (drop) {
			dropped = true;
			continue;
		}
		next.append(data, line, i - line);
	}
	if (!dropped)
		return KPAC_OK;
	std::string tmp = std::string(path) + ".kpac-new";
	int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return KPAC_ERR_IO;
	size_t off = 0;
	while (off < next.size()) {
		ssize_t w = write(fd, next.data() + off, next.size() - off);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			unlink(tmp.c_str());
			return KPAC_ERR_IO;
		}
		off += (size_t)w;
	}
	if (fsync(fd) != 0) {
		close(fd);
		unlink(tmp.c_str());
		return KPAC_ERR_IO;
	}
	close(fd);
	*pending = tmp;
	return KPAC_OK;
}

static kpac_status
commit_tab(const std::string &pending)
{
	if (pending.empty())
		return KPAC_OK;
	std::string dest = pending;
	const std::string suffix = ".kpac-new";
	if (dest.size() <= suffix.size()
		|| dest.compare(dest.size() - suffix.size(), suffix.size(), suffix) != 0)
		return KPAC_ERR_IO;
	dest.erase(dest.size() - suffix.size());
	if (rename(pending.c_str(), dest.c_str()) != 0) {
		unlink(pending.c_str());
		return KPAC_ERR_IO;
	}
	return KPAC_OK;
}

// Host tests set this to a scratch directory. The guest leaves it unset,
// so a program path is the real /usr/bin file Deskbar starts.
static std::string
prog_root(void)
{
	const char *r = getenv("KANSO_PROG_ROOT");
	if (r == nullptr || r[0] != '/')
		return "";
	std::string s = r;
	while (s.size() > 1 && s[s.size() - 1] == '/')
		s.erase(s.size() - 1);
	return s;
}

static std::string
disk_of(const std::string &abs)
{
	return prog_root() + abs;
}

static bool
core_package(const std::string &name)
{
	return name == "deskbar" || name == "filemanager" || name == "tracker"
		|| name == "depot" || name == "drivesetup" || name == "installer"
		|| name == "kanso-system" || name == "kanso-updater";
}

static bool
core_exec_path(const std::string &path)
{
	static const char *kPath[] = {
		"/usr/bin/Deskbar",
		"/usr/bin/FileManager",
		"/usr/bin/Depot",
		"/usr/bin/DriveSetup",
		"/usr/bin/Installer",
		"/usr/lib/kanso/apps/Deskbar.so",
		"/usr/lib/kanso/apps/FileManager.so",
		"/usr/lib/kanso/apps/Depot.so",
		"/usr/lib/kanso/apps/DriveSetup.so",
		"/usr/lib/kanso/apps/Installer.so",
	};
	for (size_t i = 0; i < sizeof(kPath) / sizeof(kPath[0]); i++) {
		if (path == kPath[i])
			return true;
	}
	return false;
}

// The App Store's package may carry the App Store's own two files. No
// other package may carry a core program.
static bool
core_path_denied(const std::string &package, const std::string &path)
{
	if (package == kStorePackage && (path == "/usr/bin/Depot"
			|| path == "/usr/lib/kanso/apps/Depot.so"))
		return false;
	return core_exec_path(path);
}

// Compiler support files. Only the SDK package may write or remove them.
// Runtime libraries that apps already need (libstdc++.so.6, libgcc_s)
// stay in the image and are not in this list.
static bool
sdk_file_ok(const std::string &path)
{
	if (path.find('\n') != std::string::npos
		|| path.find('\r') != std::string::npos)
		return false;
	static const char *kPrefix[] = {
		"/usr/include/",
		"/usr/libexec/",
		"/usr/lib/gcc/",
		"/usr/lib/cmake/",
	};
	for (size_t i = 0; i < sizeof(kPrefix) / sizeof(kPrefix[0]); i++) {
		size_t n = strlen(kPrefix[i]);
		if (path.size() > n && path.compare(0, n, kPrefix[i]) == 0)
			return true;
	}
	if (path == "/etc/profile.d/kanso-sdk.sh")
		return true;
	/* Link-time names. The runtime copies (libc.so.6, libstdc++.so.6,
	   libgcc_s.so.1) stay in the image and are not owned. */
	if (path == "/usr/lib/libc.so" || path == "/usr/lib/libm.so"
		|| path == "/usr/lib/libcrypt.so")
		return true;
	std::string base;
	size_t slash = path.rfind('/');
	if (slash != std::string::npos)
		base = path.substr(slash + 1);
	if (path.compare(0, 9, "/usr/lib/") != 0 || base.find('/') != std::string::npos)
		return false;
	static const char *kLib[] = {
		"crt1.o", "crti.o", "crtn.o", "Scrt1.o", "grcrt1.o", "rcrt1.o",
		"Mcrt1.o", "crtbegin.o", "crtbeginS.o", "crtbeginT.o",
		"crtend.o", "crtendS.o", "libc_nonshared.a", "libgcc.a",
		"libgcc_eh.a", "libsupc++.a", "libstdc++.a", "libstdc++fs.a",
		"libstdc++exp.a", "libdl.a", "libpthread.a", "librt.a",
		"libutil.a", "libanl.a",
	};
	for (size_t i = 0; i < sizeof(kLib) / sizeof(kLib[0]); i++) {
		if (base == kLib[i])
			return true;
	}
	if (base.compare(0, 9, "libgmp.so") == 0
		|| base.compare(0, 10, "libmpfr.so") == 0
		|| base.compare(0, 9, "libmpc.so") == 0)
		return true;
	return false;
}

static bool
path_components_ok(const std::string &path)
{
	size_t i = 0;
	while (i < path.size()) {
		if (path[i] == '/')
			i++;
		size_t j = path.find('/', i);
		if (j == std::string::npos)
			j = path.size();
		if (j == i)
			return false;
		std::string comp = path.substr(i, j - i);
		if (comp == "." || comp == "..")
			return false;
		i = j;
	}
	return !path.empty() && path[0] == '/' && path[path.size() - 1] != '/';
}

static bool
member_disk_ok(const std::string &package, const std::string &path, bool lib)
{
	if (core_path_denied(package, path))
		return false;
	std::string rel = !path.empty() && path[0] == '/' ? path.substr(1) : path;
	if (lib)
		return kpac_lib_file_ok(package, rel);
	if (kpac_in_lib_tree(rel))
		return false;
	if (program_path_ok(path))
		return true;
	if (package == "kanso-sdk" && sdk_file_ok(path) && path_components_ok(path))
		return true;
	return false;
}

static std::string
parent_dir(const std::string &path)
{
	size_t s = path.rfind('/');
	if (s == std::string::npos || s == 0)
		return "/";
	return path.substr(0, s);
}

static kpac_status
stage_one(const kpac *pkg, const KpacMember &m, const std::vector<uint8_t> *raw,
	Attempt &attempt, std::vector<ProgFile> *out)
{
	if (pkg->cli)
		return KPAC_OK;
	if (m.kind != 2 && m.kind != 3)
		return KPAC_OK;
	std::string abs = std::string("/") + m.path;
	if (!member_disk_ok(pkg->name, abs, pkg->lib)) {
		/* Library members were refused before anything was written.
		   An app file must not be skipped and reported as success. */
		if (pkg->lib)
			return KPAC_OK;
		fprintf(stderr, "kpac-activate: refused %s\n", abs.c_str());
		return KPAC_ERR_META;
	}
	std::string final_path = disk_of(abs);
	std::string tmp = final_path + ".kpac-new";
	kpac_status st = mkdir_p(parent_dir(final_path));
	if (st != KPAC_OK)
		return st;
	if (m.kind == 2) {
		if (raw == nullptr)
			return KPAC_ERR_IO;
		st = write_new_file(tmp, raw->empty() ? nullptr : raw->data(),
			raw->size(), (mode_t)(m.mode & 0755));
		if (st != KPAC_OK)
			return st;
	} else {
		if (unlink(tmp.c_str()) != 0 && errno != ENOENT)
			return KPAC_ERR_IO;
		if (symlink(m.link_target.c_str(), tmp.c_str()) != 0)
			return KPAC_ERR_IO;
	}
	attempt.blobs.push_back(tmp);
	ProgFile one;
	one.tmp = tmp;
	one.final_path = final_path;
	out->push_back(one);
	return KPAC_OK;
}

static kpac_status
publish_programs(const std::vector<ProgFile> &files)
{
	for (size_t i = 0; i < files.size(); i++) {
		kpac_status st = rename_over(files[i].tmp, files[i].final_path);
		if (st != KPAC_OK)
			return st;
	}
	return KPAC_OK;
}

static kpac_status
unlink_programs(const std::string &package, const std::vector<std::string> &paths,
	bool lib)
{
	for (size_t i = 0; i < paths.size(); i++) {
		if (!member_disk_ok(package, paths[i], lib))
			continue;
		std::string disk = disk_of(paths[i]);
		struct stat st;
		if (lstat(disk.c_str(), &st) != 0) {
			if (errno == ENOENT)
				continue;
			return KPAC_ERR_IO;
		}
		if (!S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode))
			continue;
		if (unlink(disk.c_str()) != 0 && errno != ENOENT)
			return KPAC_ERR_IO;
	}
	return KPAC_OK;
}

static bool
removable_dir(const std::string &package, const std::string &dir, bool lib)
{
	if (dir.empty() || dir[0] != '/')
		return false;
	std::string rel = dir.substr(1);
	if (shared_prefix(rel))
		return false;
	return member_disk_ok(package, dir + "/f", lib);
}

static kpac_status
rmdir_owned(const std::string &package, std::vector<std::string> dirs, bool lib)
{
	std::sort(dirs.begin(), dirs.end(),
		[](const std::string &a, const std::string &b) {
			return a.size() > b.size();
		});
	for (size_t i = 0; i < dirs.size(); i++) {
		if (i > 0 && dirs[i] == dirs[i - 1])
			continue;
		if (!removable_dir(package, dirs[i], lib))
			continue;
		std::string disk = disk_of(dirs[i]);
		if (rmdir(disk.c_str()) != 0 && errno != ENOENT && errno != ENOTEMPTY)
			return KPAC_ERR_IO;
	}
	return KPAC_OK;
}

static kpac_status
deactivate_impl(PGconn *conn, const char *package_name, const char *blob_dir)
{
	if (conn == nullptr || package_name == nullptr || package_name[0] == '\0')
		return KPAC_ERR_USAGE;
	if (core_package(package_name))
		return KPAC_ERR_META;
	kpac_status st = require_writer(conn);
	if (st != KPAC_OK)
		return st;
	std::string dir = blob_dir_of(blob_dir);
	Attempt attempt(conn);
	PGresult *began = PQexec(conn, "BEGIN");
	if (began == nullptr || PQresultStatus(began) != PGRES_COMMAND_OK) {
		if (began != nullptr)
			PQclear(began);
		return KPAC_ERR_IO;
	}
	PQclear(began);
	attempt.open_tx = true;

	const char *nv[1] = { package_name };
	PGresult *prow = nullptr;
	st = sql_rows(conn,
		"SELECT COALESCE(category, '') FROM packages WHERE name=$1 FOR UPDATE",
		1, nv, &prow);
	if (st != KPAC_OK)
		return st;
	bool found = PQntuples(prow) > 0;
	bool lib_pkg = found && PQgetvalue(prow, 0, 0) != nullptr
		&& strcmp(PQgetvalue(prow, 0, 0), "lib") == 0;
	PQclear(prow);
	if (!found)
		return KPAC_ERR_NOT_FOUND;

	std::vector<std::string> menu_paths;
	st = collect_text(conn, "SELECT path FROM applets WHERE package=$1",
		nv, &menu_paths);
	if (st != KPAC_OK)
		return st;
	std::vector<std::string> disk_paths;
	st = collect_text(conn,
		"SELECT path FROM package_manifest WHERE package_name=$1 AND attr_name='' AND kind IN ('file','symlink')",
		nv, &disk_paths);
	if (st != KPAC_OK)
		return st;
	std::vector<std::string> dir_paths;
	st = collect_text(conn,
		"SELECT path FROM package_manifest WHERE package_name=$1 AND attr_name='' AND kind='dir'",
		nv, &dir_paths);
	if (st != KPAC_OK)
		return st;

	std::vector<std::string> cli_names;
	st = cli_retired_names(conn, package_name, &cli_names);
	if (st != KPAC_OK)
		return st;

	std::vector<std::string> uuids;
	st = drop_owned_files(conn, package_name, &uuids);
	if (st != KPAC_OK)
		return st;
	st = sql_exec(conn, "DELETE FROM package_manifest WHERE package_name=$1",
		1, nv);
	if (st != KPAC_OK)
		return st;
	st = delete_resolvables(conn, package_name);
	if (st != KPAC_OK)
		return st;
	// The image list and a package-added row both name this program.
	st = sql_exec(conn,
		"DELETE FROM applications WHERE origin=$1 OR path IN (SELECT path FROM applets WHERE package=$1)",
		1, nv);
	if (st != KPAC_OK)
		return st;
	st = sql_exec(conn, "DELETE FROM applets WHERE package=$1", 1, nv);
	if (st != KPAC_OK)
		return st;
	st = sql_exec(conn,
		"UPDATE packages SET installed=false, file_count=0, activated_at=0, kpac_path=NULL, trust='unsigned' WHERE name=$1",
		1, nv);
	if (st != KPAC_OK)
		return st;

	std::string pending_tab;
	st = prepare_tab(menu_paths, &pending_tab);
	if (st != KPAC_OK)
		return st;

	PGresult *committed = PQexec(conn, "COMMIT");
	if (committed == nullptr
		|| PQresultStatus(committed) != PGRES_COMMAND_OK) {
		if (committed != nullptr)
			PQclear(committed);
		if (!pending_tab.empty())
			unlink(pending_tab.c_str());
		return KPAC_ERR_IO;
	}
	PQclear(committed);
	attempt.keep();
	st = commit_tab(pending_tab);
	if (st != KPAC_OK)
		return st;
	st = unlink_programs(package_name, disk_paths, lib_pkg);
	if (st != KPAC_OK)
		return st;
	st = rmdir_owned(package_name, dir_paths, lib_pkg);
	if (st != KPAC_OK)
		return st;
	if (!cli_names.empty()) {
		CliStage gone;
		st = cli_dirs(package_name, &gone);
		if (st != KPAC_OK)
			return st;
		gone.retired.swap(cli_names);
		st = cli_publish(&gone);
		if (st != KPAC_OK)
			return st;
	}
	st = kpac_launch_retire(package_name);
	if (st != KPAC_OK)
		return st;
	return unlink_unreferenced(conn, dir, uuids);
}

static std::string
package_name_for(const std::string &base)
{
	if (base == "2048")
		return "kanso2048";
	std::string n;
	n.reserve(base.size());
	for (size_t i = 0; i < base.size(); i++) {
		unsigned char c = (unsigned char)base[i];
		if (c >= 'A' && c <= 'Z')
			c = (unsigned char)(c - 'A' + 'a');
		n.push_back((char)c);
	}
	return n;
}

// kanso-stage.sh writes "<name> <version>" for each signed store package
// built into the image. A store package at a newer version replaces the
// seeded one. A development image built without that list keeps the old
// fallbacks.
static std::string
seed_version(const std::string &name)
{
	FILE *f = fopen(disk_of("/usr/share/kanso/image-kpacs.versions").c_str(),
		"re");
	if (f != nullptr) {
		char n[128];
		char v[64];
		while (fscanf(f, "%127s %63s", n, v) == 2) {
			if (name == n) {
				fclose(f);
				return v;
			}
		}
		fclose(f);
	}
	if (name == "iceweasel")
		return "153.5.1";
	if (name == "mailhound")
		return "160.0";
	return "1.0.0";
}

struct SeedEnt {
	std::string path;
	std::string kind;
	int mode;
	std::string link;
};

static kpac_status
add_disk(const std::string &logical, bool recurse, std::vector<SeedEnt> *out)
{
	std::string disk = disk_of(logical);
	struct stat st;
	if (lstat(disk.c_str(), &st) != 0) {
		if (errno == ENOENT)
			return KPAC_OK;
		return KPAC_ERR_IO;
	}
	SeedEnt e;
	e.path = logical;
	e.mode = (int)(st.st_mode & 0777);
	e.link.clear();
	if (S_ISLNK(st.st_mode)) {
		char buf[4096];
		ssize_t n = readlink(disk.c_str(), buf, sizeof(buf));
		if (n < 0 || (size_t)n >= sizeof(buf))
			return KPAC_ERR_IO;
		e.kind = "symlink";
		e.link.assign(buf, (size_t)n);
		out->push_back(e);
		return KPAC_OK;
	}
	if (S_ISREG(st.st_mode)) {
		e.kind = "file";
		out->push_back(e);
		return KPAC_OK;
	}
	if (!S_ISDIR(st.st_mode) || !recurse)
		return KPAC_OK;
	e.kind = "dir";
	out->push_back(e);
	DIR *d = opendir(disk.c_str());
	if (d == nullptr)
		return KPAC_ERR_IO;
	kpac_status stcode = KPAC_OK;
	while (stcode == KPAC_OK) {
		errno = 0;
		dirent *de = readdir(d);
		if (de == nullptr) {
			if (errno != 0)
				stcode = KPAC_ERR_IO;
			break;
		}
		std::string name = de->d_name;
		if (name == "." || name == "..")
			continue;
		if (name.find('/') != std::string::npos || name == "."
			|| name.find('\n') != std::string::npos)
			stcode = KPAC_ERR_META;
		else
			stcode = add_disk(logical + "/" + name, true, out);
	}
	closedir(d);
	return stcode;
}

static std::string
share_link(const std::string &section, const std::string &menu)
{
	const char *top = "apps";
	if (section == "Preferences")
		top = "preferences";
	else if (section == "Demos")
		top = "demos";
	return std::string("/usr/share/kanso/") + top + "/" + menu;
}

static kpac_status
rollback(PGconn *conn, kpac_status st = KPAC_ERR_IO)
{
	PGresult *r = PQexec(conn, "ROLLBACK");
	if (r != nullptr)
		PQclear(r);
	return st == KPAC_OK ? KPAC_ERR_IO : st;
}

static kpac_status
seed_app(PGconn *conn, const std::string &section, const std::string &menu,
	const std::string &bin_path)
{
	if (section.empty() || menu.empty() || menu.find('/') != std::string::npos
		|| menu.find('\t') != std::string::npos)
		return KPAC_OK;
	if (bin_path.compare(0, 9, "/usr/bin/") != 0)
		return KPAC_OK;
	std::string base = bin_path.substr(9);
	if (base.empty() || base.find('/') != std::string::npos)
		return KPAC_OK;
	std::string name = package_name_for(base);
	if (core_path_denied(name, bin_path))
		return KPAC_OK;
	if (!kpac_name_ok(name)
		|| (core_package(name) && name != kStorePackage))
		return KPAC_OK;
	struct stat st;
	if (lstat(disk_of(bin_path).c_str(), &st) != 0 || !S_ISREG(st.st_mode))
		return KPAC_OK;

	std::string ver = seed_version(name);
	const char *vals[3] = { name.c_str(), menu.c_str(), ver.c_str() };
	PGresult *began = PQexec(conn, "BEGIN");
	if (began == nullptr || PQresultStatus(began) != PGRES_COMMAND_OK) {
		if (began != nullptr)
			PQclear(began);
		return KPAC_ERR_IO;
	}
	PQclear(began);
	kpac_status stcode = sql_exec(conn,
		"INSERT INTO packages (name, display_name, version, architecture, summary, category, has_binary, installed, installed_by, trust, scope, activated_at) VALUES ($1, $2, $3, 'x86_64', $2, 'app', true, true, 'system', 'unsigned', 'system', 0) ON CONFLICT (name) DO UPDATE SET display_name = EXCLUDED.display_name, summary = EXCLUDED.summary, version = EXCLUDED.version WHERE packages.kpac_path IS NULL AND packages.installed = true",
		3, vals);
	if (stcode != KPAC_OK)
		return rollback(conn, stcode);
	const char *nv[1] = { name.c_str() };
	PGresult *row = nullptr;
	stcode = sql_rows(conn,
		"SELECT installed::text, COALESCE(kpac_path, '') FROM packages WHERE name=$1",
		1, nv, &row);
	if (stcode != KPAC_OK)
		return rollback(conn, stcode);
	bool keep = false;
	if (PQntuples(row) == 1 && !PQgetisnull(row, 0, 0)) {
		std::string installed = PQgetvalue(row, 0, 0);
		std::string kpath = PQgetisnull(row, 0, 1) ? "" : PQgetvalue(row, 0, 1);
		keep = kpath.empty() && (installed == "t" || installed == "true");
	}
	PQclear(row);
	if (!keep) {
		PGresult *done = PQexec(conn, "COMMIT");
		if (done == nullptr || PQresultStatus(done) != PGRES_COMMAND_OK) {
			if (done != nullptr)
				PQclear(done);
			return rollback(conn);
		}
		PQclear(done);
		return KPAC_OK;
	}

	std::vector<SeedEnt> ents;
	stcode = add_disk(bin_path, false, &ents);
	if (stcode != KPAC_OK)
		return rollback(conn, stcode);
	std::string so = "/usr/lib/kanso/apps/" + base + ".so";
	stcode = add_disk(so, false, &ents);
	if (stcode != KPAC_OK)
		return rollback(conn, stcode);
	stcode = add_disk(share_link(section, menu), false, &ents);
	if (stcode != KPAC_OK)
		return rollback(conn, stcode);
	stcode = add_disk("/usr/share/kanso/deskbar/menu/" + section + "/" + menu,
		false, &ents);
	if (stcode != KPAC_OK)
		return rollback(conn, stcode);
	if (base == "Iceweasel")
		stcode = add_disk("/usr/lib/iceweasel", true, &ents);
	else if (base == "Mailhound")
		stcode = add_disk("/usr/lib/mailhound", true, &ents);
	if (stcode != KPAC_OK)
		return rollback(conn, stcode);

	stcode = sql_exec(conn, "DELETE FROM package_manifest WHERE package_name=$1",
		1, nv);
	if (stcode != KPAC_OK)
		return rollback(conn, stcode);
	stcode = sql_exec(conn, "DELETE FROM applets WHERE package=$1", 1, nv);
	if (stcode != KPAC_OK)
		return rollback(conn, stcode);
	for (size_t i = 0; i < ents.size(); i++) {
		char seq[32];
		char mode[16];
		snprintf(seq, sizeof(seq), "%u", (unsigned)i);
		snprintf(mode, sizeof(mode), "%d", ents[i].mode);
		const char *mv[6] = {
			name.c_str(), ents[i].path.c_str(), ents[i].kind.c_str(),
			seq, mode, ents[i].link.c_str()
		};
		stcode = sql_exec(conn,
			"INSERT INTO package_manifest (package_name, path, kind, attr_name, seq, mode, link_target) VALUES ($1, $2, $3, '', $4::integer, $5::integer, $6)",
			6, mv);
		if (stcode != KPAC_OK)
			return rollback(conn);
	}
	const char *av[3] = { name.c_str(), menu.c_str(), bin_path.c_str() };
	stcode = sql_exec(conn,
		"INSERT INTO applets (package, name, path) VALUES ($1, $2, $3)",
		3, av);
	if (stcode != KPAC_OK)
		return rollback(conn, stcode);
	PGresult *done = PQexec(conn, "COMMIT");
	if (done == nullptr || PQresultStatus(done) != PGRES_COMMAND_OK) {
		if (done != nullptr)
			PQclear(done);
		return rollback(conn);
	}
	PQclear(done);
	return KPAC_OK;
}

extern "C" kpac_status
kpac_seed_image_apps(PGconn *conn)
{
	try {
		if (conn == nullptr)
			return KPAC_ERR_USAGE;
		kpac_status st = require_writer(conn);
		if (st != KPAC_OK)
			return st;
		const char *path = tab_path();
		FILE *f = fopen(path, "rb");
		if (f == nullptr)
			return errno == ENOENT ? KPAC_OK : KPAC_ERR_IO;
		std::string data;
		char buf[4096];
		bool too_big = false;
		while (true) {
			size_t n = fread(buf, 1, sizeof(buf), f);
			if (n > 0)
				data.append(buf, n);
			if (data.size() > 262144) {
				too_big = true;
				break;
			}
			if (n < sizeof(buf))
				break;
		}
		int err = ferror(f);
		fclose(f);
		if (err != 0 || too_big)
			return KPAC_ERR_IO;
		std::vector<std::string> seen;
		size_t i = 0;
		while (i < data.size()) {
			size_t line = i;
			while (i < data.size() && data[i] != '\n')
				i++;
			size_t end = i;
			if (i < data.size() && data[i] == '\n')
				i++;
			std::string one = data.substr(line, end - line);
			if (!one.empty() && one[one.size() - 1] == '\r')
				one.erase(one.size() - 1);
			if (one.empty() || one[0] == '#')
				continue;
			size_t t1 = one.find('\t');
			size_t t2 = t1 == std::string::npos ? t1 : one.find('\t', t1 + 1);
			if (t1 == std::string::npos || t2 == std::string::npos)
				continue;
			std::string section = one.substr(0, t1);
			std::string menu = one.substr(t1 + 1, t2 - t1 - 1);
			std::string prog = one.substr(t2 + 1);
			size_t t3 = prog.find('\t');
			if (t3 != std::string::npos)
				prog.resize(t3);
			std::string pname = package_name_for(
				prog.size() > 9 ? prog.substr(9) : prog);
			bool again = false;
			for (size_t s = 0; s < seen.size(); s++) {
				if (seen[s] == pname)
					again = true;
			}
			if (again)
				continue;
			seen.push_back(pname);
			st = seed_app(conn, section, menu, prog);
			if (st != KPAC_OK)
				return st;
		}
		return KPAC_OK;
	} catch (const std::bad_alloc &) {
		return KPAC_ERR_IO;
	}
}

extern "C" int
kpac_core_package(const char *name)
{
	return name != nullptr && core_package(name) ? 1 : 0;
}

extern "C" kpac_status
kpac_activate(PGconn *conn, const kpac *pkg, const kpac_activate_opts *opts)
{
	try {
		return activate_impl(conn, pkg, opts);
	} catch (const std::bad_alloc &) {
		return KPAC_ERR_IO;
	}
}

extern "C" kpac_status
kpac_deactivate(PGconn *conn, const char *package_name, const char *blob_dir)
{
	try {
		return deactivate_impl(conn, package_name, blob_dir);
	} catch (const std::bad_alloc &) {
		return KPAC_ERR_IO;
	}
}

std::string
kpac_vfs_disk(const std::string &path)
{
	return disk_of(path);
}

kpac_status
kpac_vfs_member_bytes(const kpac *pkg, const KpacMember &m,
	std::vector<uint8_t> *raw)
{
	return decode_member(pkg, m, *raw);
}

std::string
kpac_vfs_package_for(const std::string &base)
{
	return package_name_for(base);
}
