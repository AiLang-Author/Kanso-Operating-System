/*
 * The system package, kanso-system: libraries, programs and services that
 * ship on the image. docs/UPDATE_POLICY.md has the version rules.
 *
 * The files are replaced in place. Every step can be cut short by a power
 * failure, so the work is kept on disk under /data/system:
 *
 *   new/staging     every path that may get a temporary file beside it
 *   new/list        what is being replaced, synced before any replacing
 *   new/<n>         the old copy of line n
 *   new/done        every new file is in place
 *   previous/...    the same folder after the update, for going back
 *   previous/undo   going back has started
 *
 * kpac_system_recover() runs when the helper starts. An update without
 * "done" is put back. An update with it is finished. Putting a file back is
 * a copy and a rename, so it can be repeated.
 *
 * The version is the one in /usr/share/kanso/base-provides. It is replaced
 * with the other files, and the package table follows it.
 */

#include "kpac_vfs.h"

#include "vfs_internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/xattr.h>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

static const char kSystemPackage[] = "kanso-system";
static const char kBasePath[] = "/usr/share/kanso/base-provides";
static const char kReleasePath[] = "/usr/lib/os-release";
static const char kTestedPath[] = "/usr/share/kanso/tested-apps";
static const char kListHead[] = "KANSO-UPDATE 1";

struct Entry {
	std::string path;
	bool had;
};

struct Staged {
	std::string path;
	std::string tmp;
	bool had;
};

/* Tests stop the program at the nth change to the disk. */
static void
checkpoint(void)
{
#ifdef KPAC_TEST_UNSIGNED
	static int left = 0;
	const char *stop = getenv("KPAC_TEST_STOP_AT");
	if (stop == nullptr)
		return;
	if (left == 0)
		left = atoi(stop);
	if (--left == 0)
		_exit(99);
#endif
}

static std::string
state_dir(void)
{
	const char *dir = getenv("KANSO_SYSTEM_DIR");
	return dir != nullptr && dir[0] == '/' ? dir : "/data/system";
}

static bool
exists(const std::string &path)
{
	struct stat st;
	return lstat(path.c_str(), &st) == 0;
}

static std::string
parent_of(const std::string &path)
{
	size_t slash = path.rfind('/');
	return slash == std::string::npos || slash == 0 ? "/"
		: path.substr(0, slash);
}

static bool
sync_dir(const std::string &path)
{
	int fd = open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0)
		return false;
	bool ok = fsync(fd) == 0;
	close(fd);
	return ok;
}

static bool
make_dirs(const std::string &path)
{
	for (size_t i = 1; i <= path.size(); i++) {
		if (i != path.size() && path[i] != '/')
			continue;
		std::string one = path.substr(0, i);
		struct stat st;
		/* stat, not lstat: an image folder may be a link to a folder. */
		if (stat(one.c_str(), &st) == 0) {
			if (!S_ISDIR(st.st_mode))
				return false;
			continue;
		}
		if (mkdir(one.c_str(), 0755) != 0 || chmod(one.c_str(), 0755) != 0
			|| !sync_dir(parent_of(one)))
			return false;
	}
	return true;
}

static bool
write_all(int fd, const uint8_t *data, size_t size)
{
	while (size > 0) {
		ssize_t n = write(fd, data, size);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return false;
		data += n;
		size -= (size_t)n;
	}
	return true;
}

/* A finished, synced file. like gives the owner and the attributes (icons,
   file types), which a plain copy would lose. */
static bool
write_file(const std::string &path, const uint8_t *data, size_t size,
	mode_t mode, const std::string &like)
{
	if (unlink(path.c_str()) != 0 && errno != ENOENT)
		return false;
	int fd = open(path.c_str(),
		O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0)
		return false;
	bool ok = write_all(fd, data, size);
	struct stat st;
	int from = like.empty() ? -1
		: open(like.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (ok && from >= 0 && fstat(from, &st) == 0) {
		if (fchown(fd, st.st_uid, st.st_gid) != 0)
			ok = false;
		ssize_t n = flistxattr(from, nullptr, 0);
		std::vector<char> names(n > 0 ? (size_t)n : 0);
		if (n > 0)
			n = flistxattr(from, names.data(), names.size());
		for (ssize_t i = 0; ok && i < n;
				i += (ssize_t)strlen(&names[(size_t)i]) + 1) {
			const char *name = &names[(size_t)i];
			if (strncmp(name, "user.", 5) != 0)
				continue;
			ssize_t len = fgetxattr(from, name, nullptr, 0);
			std::vector<char> value(len > 0 ? (size_t)len : 0);
			if (len < 0 || (len > 0 && fgetxattr(from, name, value.data(),
					value.size()) != len)
				|| fsetxattr(fd, name, value.data(), value.size(), 0) != 0)
				ok = false;
		}
	}
	if (from >= 0)
		close(from);
	if (fchmod(fd, mode) != 0 || fsync(fd) != 0)
		ok = false;
	if (close(fd) != 0)
		ok = false;
	if (!ok)
		unlink(path.c_str());
	return ok;
}

static bool
read_file(const std::string &path, std::vector<uint8_t> *out)
{
	int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return false;
	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		close(fd);
		return false;
	}
	out->resize((size_t)st.st_size);
	size_t off = 0;
	while (off < out->size()) {
		ssize_t n = read(fd, out->data() + off, out->size() - off);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		off += (size_t)n;
	}
	close(fd);
	return off == out->size();
}

/* A file with its owner, mode and attributes, or a symbolic link. */
static bool
copy_entry(const std::string &from, const std::string &to)
{
	struct stat st;
	if (lstat(from.c_str(), &st) != 0)
		return false;
	if (S_ISLNK(st.st_mode)) {
		char target[4096];
		ssize_t n = readlink(from.c_str(), target, sizeof(target) - 1);
		if (n < 0)
			return false;
		target[n] = '\0';
		if (unlink(to.c_str()) != 0 && errno != ENOENT)
			return false;
		return symlink(target, to.c_str()) == 0;
	}
	std::vector<uint8_t> data;
	return read_file(from, &data)
		&& write_file(to, data.data(), data.size(), st.st_mode & 07777, from);
}

static void
remove_state(const std::string &dir)
{
	/* The list goes before the copies it names, so a list that can be read
	   always has its copies. */
	unlink((dir + "/undo").c_str());
	unlink((dir + "/list").c_str());
	sync_dir(dir);
	checkpoint();
	DIR *d = opendir(dir.c_str());
	if (d == nullptr)
		return;
	while (dirent *e = readdir(d)) {
		std::string name = e->d_name;
		if (name != "." && name != "..")
			unlink((dir + "/" + name).c_str());
	}
	closedir(d);
	rmdir(dir.c_str());
	sync_dir(parent_of(dir));
}

static bool
path_ok(const std::string &path)
{
	static const char *kAllowed[] = {
		"/usr/bin/", "/usr/sbin/", "/usr/lib/", "/usr/libexec/",
		"/usr/share/", "/sbin/"
	};
	/* The kernel's modules and the database server need the kernel or the
	   data folder changed with them. The key decides what is trusted. */
	static const char *kDenied[] = {
		"/usr/lib/modules/", "/usr/lib/postgresql/", "/usr/bin/postgres",
		"/usr/share/kanso/keys/"
	};
	if (path.find('\n') != std::string::npos || path[path.size() - 1] == '/'
		|| path.find("//") != std::string::npos
		|| (path + "/").find("/../") != std::string::npos
		|| (path + "/").find("/./") != std::string::npos)
		return false;
	for (size_t i = 0; i < sizeof(kDenied) / sizeof(kDenied[0]); i++) {
		if (path.compare(0, strlen(kDenied[i]), kDenied[i]) == 0)
			return false;
	}
	for (size_t i = 0; i < sizeof(kAllowed) / sizeof(kAllowed[0]); i++) {
		if (path.compare(0, strlen(kAllowed[i]), kAllowed[i]) == 0)
			return true;
	}
	return false;
}

static bool
read_list(const std::string &file, std::vector<Entry> *out)
{
	std::vector<uint8_t> data;
	if (!read_file(file, &data))
		return false;
	std::string text(data.begin(), data.end());
	size_t pos = 0;
	bool head = false;
	bool end = false;
	while (pos < text.size() && !end) {
		size_t eol = text.find('\n', pos);
		if (eol == std::string::npos)
			return false;
		std::string line = text.substr(pos, eol - pos);
		pos = eol + 1;
		if (!head) {
			if (line != kListHead)
				return false;
			head = true;
		} else if (line == "end") {
			end = true;
		} else {
			if (line.size() < 3 || (line[0] != '0' && line[0] != '1')
				|| !path_ok(line.substr(2)))
				return false;
			Entry e;
			e.had = line[0] == '1';
			e.path = line.substr(2);
			out->push_back(e);
		}
	}
	return head && end;
}

/* Folders the update made for a new file. Others are not empty. */
static void
remove_empty(const std::string &path)
{
	for (std::string up = parent_of(path);
			std::count(up.begin(), up.end(), '/') > 2; up = parent_of(up)) {
		if (rmdir(kpac_vfs_disk(up).c_str()) != 0 && errno != ENOENT)
			break;
	}
}

/* Every file as it was before the update. Can be repeated. */
static bool
put_back(const std::string &dir)
{
	std::vector<Entry> list;
	if (!read_list(dir + "/list", &list))
		return false;
	std::set<std::string> folders;
	for (size_t i = 0; i < list.size(); i++) {
		std::string disk = kpac_vfs_disk(list[i].path);
		std::string tmp = disk + ".kanso-new";
		if (list[i].had) {
			if (!copy_entry(dir + "/" + std::to_string(i), tmp)
				|| rename(tmp.c_str(), disk.c_str()) != 0)
				return false;
		} else {
			unlink(tmp.c_str());
			if (unlink(disk.c_str()) != 0 && errno != ENOENT)
				return false;
			remove_empty(list[i].path);
		}
		folders.insert(parent_of(disk));
		checkpoint();
	}
	for (std::set<std::string>::iterator it = folders.begin();
			it != folders.end(); ++it)
		sync_dir(*it);
	return true;
}

static bool
mark(const std::string &path)
{
	return write_file(path, nullptr, 0, 0600, "") && sync_dir(parent_of(path));
}

static bool
finish_update(const std::string &state)
{
	checkpoint();
	remove_state(state + "/previous");
	checkpoint();
	if (rename((state + "/new").c_str(), (state + "/previous").c_str()) != 0)
		return false;
	checkpoint();
	return sync_dir(state);
}

static bool
finish_undo(const std::string &state)
{
	if (!put_back(state + "/previous"))
		return false;
	remove_state(state + "/previous");
	return true;
}

extern "C" int
kpac_system_recover(void)
{
	std::string state = state_dir();
	if (exists(state + "/new")) {
		if (exists(state + "/new/done")) {
			if (!finish_update(state))
				return -1;
		} else {
			/* Without a complete list nothing was replaced yet. */
			std::vector<Entry> list;
			if (read_list(state + "/new/list", &list)
				&& !put_back(state + "/new"))
				return -1;
			list.clear();
			if (read_list(state + "/new/staging", &list)) {
				for (size_t i = 0; i < list.size(); i++) {
					unlink((kpac_vfs_disk(list[i].path) + ".kanso-new").c_str());
					if (!list[i].had)
						remove_empty(list[i].path);
				}
			}
			remove_state(state + "/new");
		}
	}
	if (exists(state + "/previous/undo") && !finish_undo(state))
		return -1;
	return 0;
}

static std::string
value_of(const std::vector<uint8_t> &data, const std::string &key)
{
	std::string text = "\n" + std::string(data.begin(), data.end()) + "\n";
	size_t at = text.find("\n" + key);
	if (at == std::string::npos)
		return "";
	at += 1 + key.size();
	std::string v = text.substr(at, text.find('\n', at) - at);
	if (v.size() >= 2 && v[0] == '"' && v[v.size() - 1] == '"')
		v = v.substr(1, v.size() - 2);
	return v;
}

extern "C" int
kpac_system_version(char *dst, size_t cap)
{
	std::vector<uint8_t> data;
	if (dst == nullptr || cap == 0)
		return -1;
	std::string v;
	if (read_file(kpac_vfs_disk(kBasePath), &data))
		v = value_of(data, "kanso_base = ");
	if (v.empty() || v.size() >= cap)
		return -1;
	memcpy(dst, v.c_str(), v.size() + 1);
	return 0;
}

extern "C" int
kpac_system_year(const char *version)
{
	if (version == nullptr || strspn(version, "0123456789") != 4
		|| (version[4] != '.' && version[4] != '\0'))
		return 0;
	return atoi(version);
}

extern "C" int
kpac_system_tested(const kpac *pkg, const char *app, const char *version,
	int (*newer)(const char *installed, const char *candidate))
{
	std::vector<uint8_t> data;
	if (app == nullptr || version == nullptr)
		return 0;
	if (pkg == nullptr) {
		if (!read_file(kpac_vfs_disk(kTestedPath), &data))
			return 0;
	} else {
		for (size_t i = 0; i < pkg->members.size(); i++) {
			if (pkg->members[i].kind == 2
				&& "/" + pkg->members[i].path == kTestedPath
				&& kpac_vfs_member_bytes(pkg, pkg->members[i], &data) != KPAC_OK)
				return 0;
		}
	}
	std::string tested = value_of(data, std::string(app) + " ");
	return !tested.empty() && !newer(version, tested.c_str());
}

static bool
run_sql(PGconn *conn, const char *sql, int n, const char *const *vals)
{
	PGresult *r = PQexecParams(conn, sql, n, nullptr, vals, nullptr, nullptr,
		0);
	bool ok = r != nullptr && PQresultStatus(r) == PGRES_COMMAND_OK;
	if (r != nullptr)
		PQclear(r);
	return ok;
}

extern "C" int
kpac_system_sync(PGconn *conn)
{
	char version[65];
	if (conn == nullptr || kpac_system_version(version, sizeof(version)) != 0)
		return -1;
	static const char *kNames[2][2] = {
		{ kSystemPackage, "Kanso OS" }, { "kanso_base", "Kanso base" }
	};
	if (!run_sql(conn, "BEGIN", 0, nullptr))
		return -1;
	bool ok = true;
	for (int i = 0; ok && i < 2; i++) {
		const char *row[3] = { kNames[i][0], kNames[i][1], version };
		const char *dep[2] = { kNames[i][0], version };
		ok = run_sql(conn,
			"INSERT INTO packages (name, display_name, version, architecture, "
			"summary, installed, installed_by, has_binary) VALUES ($1, $2, $3, "
			"'x86_64', $2, true, 'system', false) ON CONFLICT (name) DO UPDATE "
			"SET version = EXCLUDED.version, installed = true", 3, row)
			&& run_sql(conn,
				"DELETE FROM package_resolvables WHERE package_name=$1", 1, dep)
			&& run_sql(conn,
				"INSERT INTO package_resolvables (package_name, scope, kind, "
				"name, op, version) VALUES ($1, 'system', 'provides', $1, '=', "
				"$2)", 2, dep);
	}
	if (!run_sql(conn, ok ? "COMMIT" : "ROLLBACK", 0, nullptr))
		return -1;
	return ok ? 0 : -1;
}

extern "C" int
kpac_system_package(const char *name)
{
	return name != nullptr && strcmp(name, kSystemPackage) == 0;
}

extern "C" int
kpac_system_can_go_back(void)
{
	std::vector<Entry> list;
	return read_list(state_dir() + "/previous/list", &list) ? 1 : 0;
}

/* An app the user removed stays removed, and one the store replaced with
   its own package stays at the store's version. */
static kpac_status
app_kept(PGconn *conn, const std::string &path, bool *kept)
{
	*kept = false;
	std::string base;
	if (path.compare(0, 9, "/usr/bin/") == 0)
		base = path.substr(9);
	else if (path.compare(0, 20, "/usr/lib/kanso/apps/") == 0
		&& path.size() > 23 && path.compare(path.size() - 3, 3, ".so") == 0)
		base = path.substr(20, path.size() - 23);
	if (base.empty() || base.find('/') != std::string::npos)
		return KPAC_OK;
	std::string name = kpac_vfs_package_for(base);
	const char *vals[1] = { name.c_str() };
	PGresult *r = PQexecParams(conn,
		"SELECT 1 FROM packages WHERE name=$1 AND (installed IS NOT TRUE "
		"OR kpac_path IS NOT NULL)", 1, nullptr, vals, nullptr, nullptr, 0);
	if (r == nullptr || PQresultStatus(r) != PGRES_TUPLES_OK) {
		if (r != nullptr)
			PQclear(r);
		return KPAC_ERR_IO;
	}
	*kept = PQntuples(r) > 0;
	PQclear(r);
	return KPAC_OK;
}

/* Written whole or not at all. */
static bool
write_list(const std::string &file, const std::vector<Staged> &files)
{
	std::string text = std::string(kListHead) + "\n";
	for (size_t i = 0; i < files.size(); i++)
		text += std::string(files[i].had ? "1 " : "0 ") + files[i].path + "\n";
	text += "end\n";
	return write_file(file + ".tmp",
			reinterpret_cast<const uint8_t *>(text.data()), text.size(), 0600, "")
		&& rename((file + ".tmp").c_str(), file.c_str()) == 0
		&& sync_dir(parent_of(file));
}

static void
drop_staged(const std::vector<Staged> &files, const std::string &state)
{
	for (size_t i = 0; i < files.size(); i++) {
		unlink(files[i].tmp.c_str());
		if (!files[i].had)
			remove_empty(files[i].path);
	}
	remove_state(state + "/new");
}

extern "C" kpac_status
kpac_system_apply(PGconn *conn, const kpac *pkg)
{
	if (conn == nullptr || pkg == nullptr || pkg->name != kSystemPackage)
		return KPAC_ERR_USAGE;
	if (kpac_system_recover() != 0)
		return KPAC_ERR_IO;
	kpac_status st = kpac_verify(const_cast<kpac *>(pkg));
	if (st != KPAC_OK)
		return st;
	if (pkg->cli || pkg->lib || !pkg->applets.empty()
		|| !pkg->launches.empty())
		return KPAC_ERR_META;

	/* Check everything before anything is written. */
	bool base = false;
	bool release = false;
	uint64_t need = 0;
	for (size_t i = 0; i < pkg->members.size(); i++) {
		const KpacMember &m = pkg->members[i];
		std::string path = "/" + m.path;
		if (m.kind == 1)
			continue;
		if ((m.kind != 2 && m.kind != 3) || !path_ok(path)) {
			fprintf(stderr, "kpac-system: refused %s\n", path.c_str());
			return KPAC_ERR_META;
		}
		/* The new file, the old copy, and room to spare below. */
		need += 2 * m.raw_size;
		if (m.kind != 2 || (path != kBasePath && path != kReleasePath))
			continue;
		std::vector<uint8_t> raw;
		st = kpac_vfs_member_bytes(pkg, m, &raw);
		if (st != KPAC_OK)
			return st;
		if (path == kBasePath)
			base = value_of(raw, "kanso_base = ") == pkg->version;
		else
			release = value_of(raw, "VERSION=") == pkg->version;
	}
	if (!base || !release) {
		fprintf(stderr, "kpac-system: the package's files do not say %s\n",
			pkg->version.c_str());
		return KPAC_ERR_META;
	}
	std::string state = state_dir();
	std::string work = state + "/new";
	struct statvfs fs;
	if (!make_dirs(state) || chmod(state.c_str(), 0700) != 0
		|| statvfs(state.c_str(), &fs) != 0
		|| (uint64_t)fs.f_bavail * fs.f_frsize < need + (64ull << 20)
		|| !make_dirs(work))
		return KPAC_ERR_IO;

	std::vector<Staged> files;
	std::vector<const KpacMember *> members;
	for (size_t i = 0; i < pkg->members.size() && st == KPAC_OK; i++) {
		const KpacMember &m = pkg->members[i];
		if (m.kind == 1)
			continue;
		Staged one;
		one.path = "/" + m.path;
		bool kept = false;
		st = app_kept(conn, one.path, &kept);
		if (st != KPAC_OK || kept)
			continue;
		std::string disk = kpac_vfs_disk(one.path);
		one.tmp = disk + ".kanso-new";
		one.had = exists(disk);
		struct stat old;
		if (one.had && (lstat(disk.c_str(), &old) != 0
				|| S_ISDIR(old.st_mode))) {
			st = KPAC_ERR_META;
			break;
		}
		files.push_back(one);
		members.push_back(&m);
	}
	if (st == KPAC_OK && !write_list(work + "/staging", files))
		st = KPAC_ERR_IO;
	for (size_t i = 0; i < files.size() && st == KPAC_OK; i++) {
		const KpacMember &m = *members[i];
		const Staged &one = files[i];
		std::string disk = kpac_vfs_disk(one.path);
		struct stat old;
		if (!make_dirs(parent_of(disk))
			|| (one.had && lstat(disk.c_str(), &old) != 0)) {
			st = KPAC_ERR_IO;
			break;
		}
		checkpoint();
		if (m.kind == 3) {
			unlink(one.tmp.c_str());
			if (symlink(m.link_target.c_str(), one.tmp.c_str()) != 0)
				st = KPAC_ERR_IO;
		} else {
			std::vector<uint8_t> raw;
			st = kpac_vfs_member_bytes(pkg, m, &raw);
			bool plain = one.had && S_ISREG(old.st_mode);
			if (st == KPAC_OK && !write_file(one.tmp, raw.data(), raw.size(),
					(mode_t)(m.mode & 0755), plain ? disk : ""))
				st = KPAC_ERR_IO;
		}
		if (st == KPAC_OK && one.had && !copy_entry(disk,
				work + "/" + std::to_string(i)))
			st = KPAC_ERR_IO;
	}
	/* The old copies are on disk before the list that names them. */
	if (st == KPAC_OK && (!sync_dir(work) || !sync_dir(state)
			|| !write_list(work + "/list", files)))
		st = KPAC_ERR_IO;
	if (st != KPAC_OK) {
		drop_staged(files, state);
		return st;
	}
	checkpoint();

	std::set<std::string> folders;
	bool ok = true;
	for (size_t i = 0; ok && i < files.size(); i++) {
		std::string disk = kpac_vfs_disk(files[i].path);
		ok = rename(files[i].tmp.c_str(), disk.c_str()) == 0;
		folders.insert(parent_of(disk));
		checkpoint();
	}
	for (std::set<std::string>::iterator it = folders.begin();
			ok && it != folders.end(); ++it)
		ok = sync_dir(*it);
	if (!ok || !mark(work + "/done")) {
		unlink((work + "/done").c_str());
		if (put_back(work))
			drop_staged(files, state);
		return KPAC_ERR_IO;
	}
	if (!finish_update(state))
		return KPAC_ERR_IO;
	return kpac_system_sync(conn) == 0 ? KPAC_OK : KPAC_ERR_IO;
}

extern "C" kpac_status
kpac_system_go_back(PGconn *conn)
{
	if (conn == nullptr)
		return KPAC_ERR_USAGE;
	if (kpac_system_recover() != 0)
		return KPAC_ERR_IO;
	std::string state = state_dir();
	if (!kpac_system_can_go_back())
		return KPAC_ERR_NOT_FOUND;
	if (!mark(state + "/previous/undo"))
		return KPAC_ERR_IO;
	checkpoint();
	if (!finish_undo(state))
		return KPAC_ERR_IO;
	return kpac_system_sync(conn) == 0 ? KPAC_OK : KPAC_ERR_IO;
}
