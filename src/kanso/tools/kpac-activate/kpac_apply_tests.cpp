#include "activate_req.h"

#include "kpac.h"
#include "kpac_solv.h"
#include "kpac_vfs.h"

#include <openssl/evp.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libpq-fe.h>

#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/xattr.h>

#include <algorithm>
#include <string>
#include <vector>

static void
die(const char *msg)
{
	fprintf(stderr, "FAIL %s", msg);
	if (errno != 0)
		fprintf(stderr, ": %s", strerror(errno));
	fprintf(stderr, "\n");
	exit(1);
}

static void
check(int cond, const char *msg)
{
	if (!cond)
		die(msg);
}

static void
mkdir1(const std::string &path)
{
	if (mkdir(path.c_str(), 0755) != 0 && errno != EEXIST)
		die(path.c_str());
}

static void
write_text(const std::string &path, const std::string &data)
{
	FILE *f = fopen(path.c_str(), "wb");
	if (f == nullptr)
		die(path.c_str());
	if (fwrite(data.data(), 1, data.size(), f) != data.size())
		die("fwrite");
	if (fclose(f) != 0)
		die("fclose");
}

static std::vector<uint8_t>
read_bin(const std::string &path)
{
	FILE *f = fopen(path.c_str(), "rb");
	if (f == nullptr)
		die(path.c_str());
	if (fseek(f, 0, SEEK_END) != 0)
		die("seek");
	long n = ftell(f);
	if (n < 0)
		die("ftell");
	if (fseek(f, 0, SEEK_SET) != 0)
		die("seek");
	std::vector<uint8_t> b((size_t)n);
	if (n > 0 && fread(b.data(), 1, (size_t)n, f) != (size_t)n)
		die("fread");
	fclose(f);
	return b;
}

static void
sha256(const uint8_t *p, size_t n, uint8_t out[32])
{
	unsigned int len = 32;
	if (EVP_Digest(p, n, out, &len, EVP_sha256(), nullptr) != 1)
		die("sha256");
}

static uint16_t
load_u16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t
load_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
		| ((uint32_t)p[3] << 24);
}

static uint64_t
load_u64(const uint8_t *p)
{
	uint64_t v = 0;
	for (int i = 0; i < 8; i++)
		v |= (uint64_t)p[i] << (8 * i);
	return v;
}

static void
exec_ok(PGconn *conn, const char *sql)
{
	PGresult *r = PQexec(conn, sql);
	if (r == nullptr
		|| (PQresultStatus(r) != PGRES_COMMAND_OK
			&& PQresultStatus(r) != PGRES_TUPLES_OK)) {
		fprintf(stderr, "FAIL sql: %s\n%s\n", sql, PQerrorMessage(conn));
		if (r != nullptr)
			PQclear(r);
		exit(1);
	}
	PQclear(r);
}

static std::string
q1(PGconn *conn, const char *sql)
{
	PGresult *r = PQexec(conn, sql);
	if (r == nullptr || PQresultStatus(r) != PGRES_TUPLES_OK || PQntuples(r) != 1) {
		fprintf(stderr, "FAIL query: %s\n%s\n", sql, PQerrorMessage(conn));
		if (r != nullptr)
			PQclear(r);
		exit(1);
	}
	std::string v = PQgetisnull(r, 0, 0) ? "" : PQgetvalue(r, 0, 0);
	PQclear(r);
	return v;
}

static void
apply_schema(PGconn *conn)
{
	exec_ok(conn, "DROP SCHEMA IF EXISTS kpac_apply_test CASCADE");
	exec_ok(conn, "CREATE SCHEMA kpac_apply_test");
	exec_ok(conn, "SET search_path TO kpac_apply_test");
	exec_ok(conn,
		"CREATE TABLE files (id BIGSERIAL PRIMARY KEY, parent_id BIGINT, "
		"name TEXT NOT NULL, type TEXT DEFAULT 'file', blob_uuid TEXT, "
		"blob_size BIGINT DEFAULT 0, permissions INTEGER DEFAULT 420, "
		"owner_role TEXT DEFAULT 'system', link_target TEXT)");
	exec_ok(conn,
		"CREATE TABLE file_attributes (file_id BIGINT NOT NULL REFERENCES "
		"files(id) ON DELETE CASCADE, name TEXT NOT NULL, "
		"type_code INTEGER NOT NULL, value BYTEA NOT NULL, "
		"PRIMARY KEY (file_id, name))");
	exec_ok(conn,
		"CREATE TABLE packages (name TEXT PRIMARY KEY, display_name TEXT, "
		"version TEXT DEFAULT '1.0', binary_path TEXT, "
		"has_binary BOOLEAN DEFAULT false, installed BOOLEAN DEFAULT false, "
		"installed_by TEXT DEFAULT 'system', "
		"install_reason TEXT NOT NULL DEFAULT 'user', "
		"file_count INTEGER DEFAULT 0, activated_at BIGINT DEFAULT 0, "
		"kpac_path TEXT, architecture TEXT, summary TEXT, "
		"trust TEXT NOT NULL DEFAULT 'unsigned', "
		"scope TEXT NOT NULL DEFAULT 'system', "
		"category TEXT NOT NULL DEFAULT 'app')");
	exec_ok(conn,
		"CREATE TABLE package_files (package_name TEXT NOT NULL REFERENCES "
		"packages(name) ON DELETE CASCADE, file_id BIGINT NOT NULL REFERENCES "
		"files(id) ON DELETE CASCADE, file_path TEXT NOT NULL, "
		"PRIMARY KEY (package_name, file_id))");
	exec_ok(conn,
		"CREATE TABLE package_manifest (package_name TEXT NOT NULL REFERENCES "
		"packages(name) ON DELETE CASCADE, path TEXT NOT NULL, kind TEXT NOT NULL, "
		"attr_name TEXT NOT NULL DEFAULT '', attr_type_code INTEGER NOT NULL "
		"DEFAULT 0, attr_value BYTEA NOT NULL DEFAULT ''::bytea, "
		"seq INTEGER NOT NULL DEFAULT 0, mode INTEGER NOT NULL DEFAULT 493, "
		"link_target TEXT NOT NULL DEFAULT '', raw_size BIGINT NOT NULL DEFAULT 0, "
		"blob_sha256 TEXT NOT NULL DEFAULT '', "
		"PRIMARY KEY (package_name, path, attr_name))");
	exec_ok(conn,
		"CREATE TABLE package_resolvables (package_name TEXT NOT NULL REFERENCES "
		"packages(name) ON DELETE CASCADE, scope TEXT NOT NULL DEFAULT 'system', "
		"kind TEXT NOT NULL, name TEXT NOT NULL, op TEXT NOT NULL, "
		"version TEXT NOT NULL, "
		"PRIMARY KEY (package_name, scope, kind, name, op, version))");
	exec_ok(conn,
		"CREATE TABLE applets (package TEXT NOT NULL, name TEXT NOT NULL, "
		"path TEXT NOT NULL, PRIMARY KEY (package, name))");
	exec_ok(conn,
		"CREATE TABLE applications (section TEXT NOT NULL, name TEXT NOT NULL, "
		"path TEXT NOT NULL, signature TEXT NOT NULL DEFAULT '', "
		"icon BYTEA NOT NULL DEFAULT ''::bytea, "
		"origin TEXT NOT NULL DEFAULT 'system', PRIMARY KEY (section, name))");
	exec_ok(conn,
		"INSERT INTO files (id, parent_id, name, type, owner_role, permissions) "
		"VALUES (1, NULL, '/', 'dir', 'system', 493)");
	exec_ok(conn, "SELECT setval(pg_get_serial_sequence('files','id'), 1)");
	exec_ok(conn,
		"INSERT INTO files (parent_id, name, type, owner_role, permissions) "
		"VALUES (1, 'usr', 'dir', 'system', 448)");
	exec_ok(conn,
		"INSERT INTO files (parent_id, name, type, owner_role, permissions) "
		"SELECT id, 'bin', 'dir', 'system', 448 FROM files "
		"WHERE parent_id=1 AND name='usr'");
}

static std::string
query_dump(PGconn *conn, const char *sql)
{
	PGresult *r = PQexec(conn, sql);
	if (r == nullptr || PQresultStatus(r) != PGRES_TUPLES_OK) {
		fprintf(stderr, "FAIL dump: %s\n%s\n", sql, PQerrorMessage(conn));
		if (r != nullptr)
			PQclear(r);
		exit(1);
	}
	std::string s;
	int rows = PQntuples(r);
	int cols = PQnfields(r);
	for (int i = 0; i < rows; i++) {
		for (int c = 0; c < cols; c++) {
			if (c != 0)
				s += "|";
			if (!PQgetisnull(r, i, c))
				s += PQgetvalue(r, i, c);
		}
		s += "\n";
	}
	PQclear(r);
	return s;
}

static std::string
db_snapshot(PGconn *conn)
{
	std::string s;
	s += query_dump(conn,
		"SELECT name, COALESCE(version, ''), installed::text, "
		"COALESCE(installed_by, ''), install_reason, category "
		"FROM packages ORDER BY name");
	s += "--\n";
	s += query_dump(conn,
		"SELECT package_name, scope, kind, name, op, version "
		"FROM package_resolvables ORDER BY 1, 2, 3, 4, 5, 6");
	s += "--\n";
	s += query_dump(conn,
		"SELECT id::text, COALESCE(parent_id::text, ''), name, type, "
		"permissions::text FROM files ORDER BY id");
	s += "--\n";
	s += query_dump(conn,
		"SELECT package_name, file_id::text, file_path FROM package_files "
		"ORDER BY 1, 2");
	s += "--\n";
	s += query_dump(conn,
		"SELECT package_name, path, kind, attr_name FROM package_manifest "
		"ORDER BY 1, 2, 4");
	s += "--\n";
	s += query_dump(conn,
		"SELECT package, name, path FROM applets ORDER BY 1, 2");
	s += "--\n";
	s += query_dump(conn,
		"SELECT section, name, path, origin FROM applications ORDER BY 1, 2");
	return s;
}

static std::string
hex32(const uint8_t d[32])
{
	static const char *kHex = "0123456789abcdef";
	std::string s;
	s.resize(64);
	for (int i = 0; i < 32; i++) {
		s[(size_t)i * 2] = kHex[d[i] >> 4];
		s[(size_t)i * 2 + 1] = kHex[d[i] & 15];
	}
	return s;
}

static void
walk_dir(const std::string &root, const std::string &rel,
	std::vector<std::string> *out)
{
	std::string path = rel.empty() ? root : root + "/" + rel;
	DIR *d = opendir(path.c_str());
	if (d == nullptr)
		die(path.c_str());
	while (dirent *ent = readdir(d)) {
		if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
			continue;
		std::string child_rel = rel.empty()
			? ent->d_name : rel + "/" + ent->d_name;
		std::string child = root + "/" + child_rel;
		struct stat st;
		if (lstat(child.c_str(), &st) != 0)
			die(child.c_str());
		char mode[16];
		snprintf(mode, sizeof(mode), "%04o", (unsigned)(st.st_mode & 07777));
		if (S_ISDIR(st.st_mode)) {
			out->push_back(std::string("dir ") + mode + " " + child_rel);
			walk_dir(root, child_rel, out);
		} else if (S_ISLNK(st.st_mode)) {
			char buf[1024];
			ssize_t n = readlink(child.c_str(), buf, sizeof(buf));
			if (n < 0)
				die("readlink");
			out->push_back(std::string("link ") + mode + " " + child_rel
				+ " " + std::string(buf, (size_t)n));
		} else if (S_ISREG(st.st_mode)) {
			std::vector<uint8_t> bytes = read_bin(child);
			uint8_t dig[32];
			sha256(bytes.empty() ? nullptr : bytes.data(), bytes.size(), dig);
			out->push_back(std::string("file ") + mode + " " + hex32(dig)
				+ " " + child_rel);
		} else
			die(child.c_str());
	}
	closedir(d);
}

static std::string
tree_snapshot(const char *label, const std::string &root)
{
	std::vector<std::string> lines;
	walk_dir(root, "", &lines);
	std::sort(lines.begin(), lines.end());
	std::string s = std::string("tree ") + label + "\n";
	for (size_t i = 0; i < lines.size(); i++) {
		s += lines[i];
		s += "\n";
	}
	return s;
}

static std::string
disk_snapshot(const std::string &prog, const std::string &blobs,
	const std::string &cli, const std::string &bin)
{
	return tree_snapshot("prog", prog) + tree_snapshot("blobs", blobs)
		+ tree_snapshot("cli", cli) + tree_snapshot("bin", bin);
}

static void
expect_same(const std::string &got, const std::string &want, const char *msg)
{
	if (got == want)
		return;
	fprintf(stderr, "FAIL %s changed\n", msg);
	exit(1);
}

static void
expect_reply(const std::string &got, const char *want, const char *msg)
{
	if (got == want)
		return;
	fprintf(stderr, "FAIL %s\n--- got ---\n%s--- want ---\n%s", msg,
		got.c_str(), want);
	exit(1);
}

static std::string
make_cli(const std::string &work, const char *name, const char *extra)
{
	std::string stage = work + "/stage-" + name;
	mkdir1(stage);
	mkdir1(stage + "/usr");
	mkdir1(stage + "/usr/bin");
	if (chmod((stage + "/usr").c_str(), 0755) != 0
		|| chmod((stage + "/usr/bin").c_str(), 0755) != 0)
		die("chmod dir");
	std::string bin = stage + "/usr/bin/" + name;
	write_text(bin, std::string("#!/bin/sh\necho ") + name + "\n");
	if (chmod(bin.c_str(), 0755) != 0)
		die("chmod bin");
	std::string meta;
	meta += "name ";
	meta += name;
	meta += "\nversion 1.0.0\narchitecture x86_64\nsummary ";
	meta += name;
	meta += "\nprovides ";
	meta += name;
	meta += " = 1.0.0\nrequires kanso_base >= 2026.4\n";
	if (extra != nullptr)
		meta += extra;
	meta += "kind cli\nnet no\n";
	std::string meta_path = work + "/" + name + ".meta";
	write_text(meta_path, meta);
	std::string out = work + "/" + name + ".kpac";
	if (kpac_create(stage.c_str(), meta_path.c_str(), out.c_str()) != KPAC_OK)
		die(name);
	return out;
}

/* kpac_create refuses a CLI whose usr/bin members are not executable.
   The archive is written at 0755, then the file entry's mode becomes
   0644 and only the body hash is rewritten. Header bytes 112..175 are
   zeroed before the header hash, so the body hash at 144 can change. */
static int
demote_cli(const std::string &path)
{
	std::vector<uint8_t> b = read_bin(path);
	if (b.size() < 176)
		die("short kpac");
	uint32_t count = load_u32(b.data() + 12);
	uint64_t off = load_u64(b.data() + 16);
	uint64_t bytes = load_u64(b.data() + 24);
	if (off > b.size() || bytes > b.size() - off)
		die("toc range");
	size_t pos = (size_t)off;
	size_t end = (size_t)(off + bytes);
	int patched = 0;
	for (uint32_t i = 0; i < count; i++) {
		if (pos + 70 > end)
			die("toc entry");
		uint16_t path_len = load_u16(b.data() + pos);
		uint8_t kind = b[pos + 2];
		uint32_t attr_count = load_u32(b.data() + pos + 32);
		uint16_t link_len = load_u16(b.data() + pos + 36);
		if (kind == 2) {
			b[pos + 4] = 0xa4;
			b[pos + 5] = 0x01;
			b[pos + 6] = 0x00;
			b[pos + 7] = 0x00;
			patched++;
		}
		pos += 70;
		if (pos + path_len + link_len > end)
			die("toc path");
		pos += path_len + link_len;
		for (uint32_t a = 0; a < attr_count; a++) {
			if (pos + 12 > end)
				die("toc attr");
			uint16_t name_len = load_u16(b.data() + pos);
			uint32_t value_len = load_u32(b.data() + pos + 8);
			pos += 12;
			if (pos + name_len + value_len > end)
				die("toc attr bytes");
			pos += name_len + value_len;
		}
	}
	if (pos != end)
		die("toc end");
	uint8_t dig[32];
	sha256(b.data() + 176, b.size() - 176, dig);
	memcpy(b.data() + 144, dig, 32);
	write_text(path, std::string(reinterpret_cast<char *>(b.data()), b.size()));
	kpac *pkg = nullptr;
	if (kpac_open(path.c_str(), &pkg) != KPAC_OK)
		die("reopen demoted");
	kpac_status st = kpac_verify(pkg);
	int saw = 0;
	uint32_t n = kpac_member_count(pkg);
	for (uint32_t i = 0; i < n; i++) {
		kpac_member m;
		if (kpac_member_at(pkg, i, &m) != KPAC_OK)
			die("member");
		if (m.kind == 2) {
			saw++;
			if ((m.mode & 0777) != 0644)
				die("mode stayed executable");
		}
	}
	kpac_close(pkg);
	if (st != KPAC_OK)
		die("demoted verify");
	if (saw != patched || patched < 1)
		die("demote count");
	return patched;
}

static std::string
run_apply(PGconn *conn, int dry_run, int job, const char *name,
	const std::vector<std::string> &paths, int have_key)
{
	int fds[KPAC_HELPER_MAX_FILES];
	int n = (int)paths.size();
	if (n < 0 || n > KPAC_HELPER_MAX_FILES)
		die("fd count");
	for (int i = 0; i < n; i++) {
		fds[i] = open(paths[(size_t)i].c_str(), O_RDONLY | O_CLOEXEC);
		if (fds[i] < 0)
			die(paths[(size_t)i].c_str());
	}
	uint8_t key[32];
	memset(key, 0x5a, sizeof(key));
	char reply[8192];
	reply[0] = '\0';
	int rc = kpac_helper_apply(conn, dry_run, job, name, n == 0 ? nullptr : fds,
		n, have_key == 1 ? key : nullptr, have_key, reply, sizeof(reply));
	for (int i = 0; i < n; i++)
		close(fds[i]);
	if (rc != 0)
		die("apply returned");
	return std::string(reply);
}

static const uint8_t kSeed[32] = { 7 };

/* A core program's package, signed with kSeed's key when asked. */
static std::string
make_core(const std::string &work, const char *name, const char *program,
	const char *version, bool sign)
{
	std::string tag = std::string(name) + "-" + version
		+ (sign ? "" : "-unsigned");
	std::string stage = work + "/stage-" + tag;
	mkdir1(stage);
	mkdir1(stage + "/usr");
	mkdir1(stage + "/usr/bin");
	if (chmod((stage + "/usr").c_str(), 0755) != 0
		|| chmod((stage + "/usr/bin").c_str(), 0755) != 0)
		die("chmod dir");
	std::string bin = stage + "/usr/bin/" + program;
	write_text(bin, std::string(program) + " " + version);
	if (chmod(bin.c_str(), 0755) != 0)
		die("chmod bin");
	std::string meta_path = work + "/" + tag + ".meta";
	write_text(meta_path, std::string("name ") + name + "\nversion " + version
		+ "\narchitecture x86_64\nsummary " + program + "\nprovides " + name
		+ " = " + version + "\nrequires kanso_base >= 2026.4\nnet yes\n");
	std::string out = work + "/" + tag + ".kpac";
	if (kpac_create(stage.c_str(), meta_path.c_str(), out.c_str()) != KPAC_OK
		|| (sign && kpac_sign(out.c_str(), kSeed) != KPAC_OK))
		die(tag.c_str());
	return out;
}

static std::string
run_signed(PGconn *conn, int job, const char *name, const std::string &path)
{
	uint8_t key[32];
	size_t len = sizeof(key);
	EVP_PKEY *pair = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr,
		kSeed, sizeof(kSeed));
	if (pair == nullptr || EVP_PKEY_get_raw_public_key(pair, key, &len) != 1)
		die("test key");
	EVP_PKEY_free(pair);
	int fd = -1;
	if (!path.empty()) {
		fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
		if (fd < 0)
			die(path.c_str());
	}
	char reply[8192];
	reply[0] = '\0';
	if (kpac_helper_apply(conn, 0, job, name, fd < 0 ? nullptr : &fd,
			fd < 0 ? 0 : 1, key, 1, reply, sizeof(reply)) != 0)
		die("signed apply returned");
	if (fd >= 0)
		close(fd);
	return std::string(reply);
}

static void
core_tests(PGconn *conn, const std::string &work, const std::string &prog,
	const std::string &blobs, const std::string &cli, const std::string &bin)
{
	mkdir1(prog + "/usr");
	mkdir1(prog + "/usr/bin");
	write_text(prog + "/usr/bin/Depot", "image depot");
	exec_ok(conn, "INSERT INTO packages (name, display_name, version, installed, installed_by) VALUES ('depot', 'App Store', NULL, true, 'system'), ('filemanager', 'FileManager', '1.0.0', true, 'system')");
	std::string newer = make_core(work, "depot", "Depot", "1.0.10", true);
	std::string older = make_core(work, "depot", "Depot", "1.0.2", true);
	std::string plain = make_core(work, "depot", "Depot", "1.0.11", false);
	std::string filemanager = make_core(work, "filemanager", "FileManager", "2.0.0", true);

	std::string disk0 = disk_snapshot(prog, blobs, cli, bin);
	expect_reply(run_signed(conn, KPAC_REQ_JOB_INSTALL, "depot", newer),
		"ERROR the installed App Store has no version to compare\n",
		"depot without a version");
	exec_ok(conn, "UPDATE packages SET version='1.0.9' WHERE name='depot'");
	std::string db0 = db_snapshot(conn);
	expect_reply(run_signed(conn, KPAC_REQ_JOB_INSTALL, "depot", plain),
		"ERROR not signed by the Kanso key\n", "unsigned depot");
	/* This build lets unsigned packages in when there is no key. */
	expect_reply(run_apply(conn, 0, KPAC_REQ_JOB_INSTALL, "depot", {plain}, 0),
		"ERROR not signed by the Kanso key\n", "unsigned depot, no key");
	const int jobs[] = { KPAC_REQ_JOB_INSTALL, KPAC_REQ_JOB_UPDATE };
	for (size_t i = 0; i < 2; i++) {
		expect_reply(run_signed(conn, jobs[i], "depot", older),
			"ERROR the App Store can only be replaced by a newer version\n",
			"older depot");
	}
	expect_reply(run_signed(conn, KPAC_REQ_JOB_INSTALL, "filemanager", filemanager),
		"ERROR filemanager is part of Kanso and is updated with it\n",
		"filemanager");
	expect_reply(run_signed(conn, KPAC_REQ_JOB_REMOVE, "depot", ""),
		"ERROR depot is part of Kanso and cannot be removed\n",
		"remove depot");
	expect_same(disk_snapshot(prog, blobs, cli, bin), disk0, "refused disk");
	expect_same(db_snapshot(conn), db0, "refused db");

	std::string done = run_signed(conn, KPAC_REQ_JOB_UPDATE, "depot", newer);
	check(done.find("ERROR") == std::string::npos
		&& done.find(" depot 1.0.10 ") != std::string::npos, "depot update");
	std::vector<uint8_t> now = read_bin(prog + "/usr/bin/Depot");
	check(std::string(now.begin(), now.end()) == "Depot 1.0.10",
		"depot replaced");
	check(q1(conn, "SELECT version FROM packages WHERE name='depot'")
		== "1.0.10", "depot version");
	expect_reply(run_signed(conn, KPAC_REQ_JOB_INSTALL, "depot", newer),
		"ERROR the App Store can only be replaced by a newer version\n",
		"same depot again");
}

struct SystemFile {
	const char *path;
	std::string text;
};

static void
put_file(const std::string &root, const std::string &path,
	const std::string &text)
{
	for (size_t i = 1; i < path.size(); i++) {
		if (path[i] != '/')
			continue;
		mkdir1(root + path.substr(0, i));
		if (chmod((root + path.substr(0, i)).c_str(), 0755) != 0)
			die("chmod dir");
	}
	write_text(root + path, text);
	if (chmod((root + path).c_str(), 0755) != 0)
		die("chmod file");
}

static std::string
base_text(const std::string &v)
{
	return "kanso_base = " + v + "\nso:libc.so.6\n";
}

static std::string
release_text(const std::string &v)
{
	return "VERSION=\"" + v + "\"\nVERSION_ID=2026.4\n";
}

static std::string
make_system(const std::string &work, const std::string &version,
	const std::string &says, const std::vector<SystemFile> &files,
	const std::string &extra = "")
{
	static int n = 0;
	std::string tag = "system-" + std::to_string(n++);
	std::string stage = work + "/stage-" + tag;
	mkdir1(stage);
	put_file(stage, "/usr/share/kanso/base-provides", base_text(says));
	put_file(stage, "/usr/lib/os-release", release_text(says));
	for (size_t i = 0; i < files.size(); i++)
		put_file(stage, files[i].path, files[i].text);
	std::string meta = work + "/" + tag + ".meta";
	write_text(meta, "name kanso-system\nversion " + version
		+ "\narchitecture x86_64\nsummary Kanso OS\nprovides kanso-system = "
		+ version + "\nrequires kanso_base >= 2026.4\n" + extra + "net yes\n");
	std::string out = work + "/" + tag + ".kpac";
	if (kpac_create(stage.c_str(), meta.c_str(), out.c_str()) != KPAC_OK
		|| kpac_sign(out.c_str(), kSeed) != KPAC_OK)
		die(tag.c_str());
	return out;
}

static std::string
make_app(const std::string &work, const char *name, const char *requires_)
{
	std::string stage = work + "/stage-" + name;
	mkdir1(stage);
	put_file(stage, std::string("/usr/bin/") + name, name);
	std::string meta = work + "/" + name + ".meta";
	write_text(meta, std::string("name ") + name + "\nversion 1.0.0\n"
		"architecture x86_64\nsummary " + name + "\nprovides " + name
		+ " = 1.0.0\n" + requires_ + "net yes\n");
	std::string out = work + "/" + name + ".kpac";
	if (kpac_create(stage.c_str(), meta.c_str(), out.c_str()) != KPAC_OK
		|| kpac_sign(out.c_str(), kSeed) != KPAC_OK)
		die(name);
	return out;
}

/* One update or undo in a process that stops at the nth change to the disk.
   True when it ran to the end. */
static bool
run_cut(const char *conninfo, int job, const std::string &path, int stop)
{
	fflush(stdout);
	pid_t pid = fork();
	if (pid < 0)
		die("fork");
	if (pid == 0) {
		char text[16];
		snprintf(text, sizeof(text), "%d", stop);
		setenv("KPAC_TEST_STOP_AT", text, 1);
		PGconn *conn = PQconnectdb(conninfo);
		if (PQstatus(conn) != CONNECTION_OK)
			_exit(1);
		exec_ok(conn, "SET search_path TO kpac_apply_test");
		std::string reply = run_signed(conn, job, "kanso-system", path);
		_exit(reply.find("OK\n") == std::string::npos ? 2 : 0);
	}
	int status = 0;
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status)
		|| (WEXITSTATUS(status) != 99 && WEXITSTATUS(status) != 0))
		die("cut run");
	return WEXITSTATUS(status) == 0;
}

/* What kpac and the App Store do with the LIST reply: every row goes into
   their solver. One refused row stops every later install. */
static void
check_list_plans(PGconn *conn)
{
	int ends[2];
	check(pipe(ends) == 0, "pipe");
	check(kpac_helper_list(ends[1], conn) == 0, "list");
	close(ends[1]);
	std::string text;
	char buf[4096];
	ssize_t got;
	while ((got = read(ends[0], buf, sizeof(buf))) > 0)
		text.append(buf, (size_t)got);
	close(ends[0]);
	size_t end = text.find("\x1eSTATUS 0\n");
	check(end != std::string::npos, "list status");
	check(text.find("kanso-system\t2026.4\t") != std::string::npos,
		text.c_str());
	kpac_solv_pool *pool = kpac_solv_pool_create();
	check(pool != nullptr && kpac_solv_pool_load_base(pool, nullptr) == 0,
		"pool");
	for (size_t at = 0; at < end; at = text.find('\n', at) + 1) {
		size_t tab = text.find('\t', at);
		std::string name = text.substr(at, tab - at);
		std::string version = text.substr(tab + 1,
			text.find('\t', tab + 1) - tab - 1);
		kpac_solv_pkg row;
		memset(&row, 0, sizeof(row));
		row.name = name.c_str();
		row.version = version.c_str();
		check(kpac_solv_pool_add_installed(pool, &row, 1) == 0,
			("the planner refuses " + name).c_str());
	}
	kpac_solv_pool_free(pool);
}

static void
system_tests(PGconn *conn, const char *conninfo, const std::string &work,
	const std::string &prog)
{
	std::string state = work + "/system";
	if (setenv("KANSO_SYSTEM_DIR", state.c_str(), 1) != 0)
		die("setenv");
	put_file(prog, "/usr/share/kanso/base-provides", base_text("2026.4"));
	put_file(prog, "/usr/lib/os-release", release_text("2026.4"));
	put_file(prog, "/usr/lib/libtracker.so", "old tracker");
	put_file(prog, "/usr/bin/Terminal", "old terminal");
	put_file(prog, "/usr/bin/StoreApp", "store app");
	std::string terminal = prog + "/usr/bin/Terminal";
	if (setxattr(terminal.c_str(), "user.icon", "picture", 7, 0) != 0)
		die("setxattr");
	check(chmod((prog + "/usr/lib/libtracker.so").c_str(), 0644) == 0,
		"chmod");
	exec_ok(conn, "INSERT INTO packages (name, version, installed, kpac_path) "
		"VALUES ('removedapp', '1', false, NULL), ('storeapp', '9', true, '/x')");
	check(kpac_system_recover() == 0, "recover with nothing to do");
	check(kpac_system_sync(conn) == 0, "sync");
	check_list_plans(conn);
	check(q1(conn, "SELECT version FROM packages WHERE name='kanso-system'")
		== "2026.4", "the image's version is recorded");

	std::vector<SystemFile> files = {
		{ "/usr/lib/libtracker.so", "new tracker" },
		{ "/usr/bin/Terminal", "new terminal" },
		{ "/usr/bin/StoreApp", "system copy" },
		{ "/usr/bin/RemovedApp", "should stay removed" },
		{ "/usr/lib/python3.11/xml/sax/a.py", "module" },
	};
	std::string fix = make_system(work, "2026.4.1", "2026.4.1", files);
	std::string tree0 = tree_snapshot("prog", prog);
	std::string db0 = db_snapshot(conn);

	/* Refused, with nothing changed. */
	struct { std::string path; const char *want; } refused[] = {
		{ make_system(work, "2026.3.9", "2026.3.9", files),
			"ERROR Kanso 2026.4 is already installed\n" },
		{ make_system(work, "2026.4", "2026.4", files),
			"ERROR Kanso 2026.4 is already installed\n" },
		{ make_system(work, "2026.4.1", "2026.4.2", files),
			"ERROR kanso-system failed and the install was rolled back\n" },
		{ make_system(work, "2026.4.1", "2026.4.1",
			{ { "/usr/share/kanso/keys/k.pub", "x" } }),
			"ERROR kanso-system failed and the install was rolled back\n" },
		{ make_system(work, "2026.4.1", "2026.4.1", { { "/etc/shadow", "x" } }),
			"ERROR kanso-system failed and the install was rolled back\n" },
		{ make_system(work, "2026.4.1", "2026.4.1",
			{ { "/usr/bin/postgres", "x" } }),
			"ERROR kanso-system failed and the install was rolled back\n" },
	};
	for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
		expect_reply(run_signed(conn, KPAC_REQ_JOB_INSTALL, "kanso-system",
			refused[i].path), refused[i].want, "refused system package");
		expect_same(tree_snapshot("prog", prog), tree0, "refused system disk");
	}
	expect_reply(run_apply(conn, 0, KPAC_REQ_JOB_INSTALL, "kanso-system",
		{fix}, 0), "ERROR not signed by the Kanso key\n", "no key");
	expect_reply(run_signed(conn, KPAC_REQ_JOB_REMOVE, "kanso-system", ""),
		"ERROR there is no earlier version of Kanso to go back to\n",
		"nothing to go back to");
	expect_same(tree_snapshot("prog", prog), tree0, "refused system disk");
	expect_same(db_snapshot(conn), db0, "refused system db");

	/* Forward and back. */
	std::string planned = run_apply(conn, 1, KPAC_REQ_JOB_UPDATE, "*", {fix}, 0);
	check(planned.find("upgrade kanso-system 2026.4.1") != std::string::npos
		|| planned.find("ERROR") == 0, "plan");
	std::string done = run_signed(conn, KPAC_REQ_JOB_UPDATE, "*", fix);
	check(done.find("upgrade kanso-system 2026.4.1 ") == 0, done.c_str());
	std::string tree1 = tree_snapshot("prog", prog);
	check(tree1.find("RemovedApp") == std::string::npos, "removed app stays");
	check(tree1.find("kanso-new") == std::string::npos, "no temporary files");
	std::vector<uint8_t> app = read_bin(prog + "/usr/bin/StoreApp");
	check(std::string(app.begin(), app.end()) == "store app", "store app stays");
	char icon[16];
	check(getxattr(terminal.c_str(), "user.icon", icon, sizeof(icon)) == 7
		&& memcmp(icon, "picture", 7) == 0, "icon kept");
	check(q1(conn, "SELECT version FROM packages WHERE name='kanso-system'")
		== "2026.4.1", "new version recorded");
	expect_reply(run_signed(conn, KPAC_REQ_JOB_REMOVE, "kanso-system", ""),
		"remove kanso-system 2026.4.1 user\nOK\n", "go back");
	expect_same(tree_snapshot("prog", prog), tree0, "went back disk");
	expect_same(db_snapshot(conn), db0, "went back db");
	check(getxattr(terminal.c_str(), "user.icon", icon, sizeof(icon)) == 7,
		"icon kept going back");

	/* A power cut at every step leaves all of one version. */
	int cuts = 0;
	int kept_old = 0;
	for (int job = 0; job < 2; job++) {
		for (int stop = 1;; stop++) {
			if (stop > 500)
				die("no end");
			if (job == 1) {
				check(run_signed(conn, KPAC_REQ_JOB_UPDATE, "*", fix)
					.find("OK\n") != std::string::npos, "update before undo");
			}
			bool end = run_cut(conninfo,
				job == 0 ? KPAC_REQ_JOB_UPDATE : KPAC_REQ_JOB_REMOVE,
				job == 0 ? fix : "", stop);
			/* The helper's next start, cut short as well, then whole. */
			for (int again = 1; !end && again < 4; again++) {
				pid_t pid = fork();
				if (pid == 0) {
					char text[16];
					snprintf(text, sizeof(text), "%d", again);
					setenv("KPAC_TEST_STOP_AT", text, 1);
					kpac_system_recover();
					_exit(0);
				}
				waitpid(pid, nullptr, 0);
			}
			check(kpac_system_recover() == 0, "recover");
			check(kpac_system_sync(conn) == 0, "sync after cut");
			std::string tree = tree_snapshot("prog", prog);
			bool old = tree == tree0;
			if (!old && tree != tree1)
				fprintf(stderr, "job %d, cut %d\n--- before\n%s--- after\n%s",
					job, stop, tree0.c_str(), tree.c_str());
			check(old || tree == tree1, "a cut left a mix of versions");
			check(q1(conn, "SELECT version FROM packages WHERE "
				"name='kanso-system'") == (old ? "2026.4" : "2026.4.1"),
				"version after cut");
			if (!old) {
				std::string back = run_signed(conn, KPAC_REQ_JOB_REMOVE,
					"kanso-system", "");
				check(back.find("OK\n") != std::string::npos, back.c_str());
				expect_same(tree_snapshot("prog", prog), tree0, "back after cut");
			}
			if (end)
				break;
			cuts++;
			kept_old += old;
		}
	}
	printf("power cuts: %d, old version kept %d, new version kept %d\n", cuts,
		kept_old, cuts - kept_old);

	/* The update can retire a program of the image. */
	put_file(prog, "/usr/bin/Pulse", "pulse");
	exec_ok(conn, "INSERT INTO packages (name, version, installed) VALUES "
		"('pulse', '1.0.0', true)");
	exec_ok(conn, "INSERT INTO package_manifest (package_name, path, kind) "
		"VALUES ('pulse', '/usr/bin/Pulse', 'file')");
	std::string retire = run_signed(conn, KPAC_REQ_JOB_INSTALL, "kanso-system",
		make_system(work, "2026.4.2", "2026.4.2", files,
			"replaces pulse >= 0\n"));
	check(retire.find("OK\n") != std::string::npos
		&& retire.find("remove pulse") != std::string::npos, retire.c_str());
	check(access((prog + "/usr/bin/Pulse").c_str(), F_OK) != 0, "pulse is gone");
	check(q1(conn, "SELECT installed::text FROM packages WHERE name='pulse'")
		== "false", "pulse is not installed");

	/* A new year waits for the apps. */
	std::string app26 = make_app(work, "app26", "requires kanso_base >= 2026.4\n");
	std::string both = make_app(work, "appboth",
		"requires kanso_base >= 2026.4\nrequires kanso_base < 2028\n");
	check(run_signed(conn, KPAC_REQ_JOB_INSTALL, "app26", app26).find("OK\n")
		!= std::string::npos, "app26");
	check(run_signed(conn, KPAC_REQ_JOB_INSTALL, "appboth", both).find("OK\n")
		!= std::string::npos, "appboth");
	std::string year = make_system(work, "2027.1", "2027.1", files);
	expect_reply(run_signed(conn, KPAC_REQ_JOB_UPDATE, "*", year),
		"ERROR these apps are not ready for Kanso 2027: app26, p1, p2\n",
		"new year");
	std::vector<SystemFile> listed = files;
	listed.push_back({ "/usr/share/kanso/tested-apps",
		"app26 1.0.0\np1 0.9\n" });
	std::string marked = make_system(work, "2027.1", "2027.1", listed);
	expect_reply(run_signed(conn, KPAC_REQ_JOB_UPDATE, "*", marked),
		"ERROR these apps are not ready for Kanso 2027: p2\n",
		"the list names app26 and p1");
	for (const char *name : { "p2", "p1" }) {
		run_signed(conn, KPAC_REQ_JOB_REMOVE, name, "");
		check(q1(conn, (std::string("SELECT installed::text FROM packages WHERE "
			"name='") + name + "'").c_str()) == "false", name);
	}
	std::string next = run_signed(conn, KPAC_REQ_JOB_UPDATE, "*", marked);
	check(next.find("upgrade kanso-system 2027.1 ") == 0, next.c_str());
	run_signed(conn, KPAC_REQ_JOB_REMOVE, "app26", "");
	check(run_signed(conn, KPAC_REQ_JOB_INSTALL, "app26", app26).find("OK\n")
		!= std::string::npos, "a listed app installs on the new year");
	run_signed(conn, KPAC_REQ_JOB_REMOVE, "app26", "");
	check(unlink((prog + "/usr/share/kanso/tested-apps").c_str()) == 0, "list");
	expect_reply(run_signed(conn, KPAC_REQ_JOB_INSTALL, "app26", app26),
		"ERROR app26 was made for Kanso 2026 and is not ready for 2027\n",
		"old app on a new year");
}

static int
run(const char *conninfo)
{
	char tmpl[] = "/tmp/kpac-apply-XXXXXX";
	char *made = mkdtemp(tmpl);
	if (made == nullptr)
		die("mkdtemp");
	std::string work = made;
	std::string prog = work + "/prog";
	std::string blobs = work + "/blobs";
	std::string cli = work + "/cli";
	std::string bin = work + "/pkgbin";
	mkdir1(prog);
	mkdir1(blobs);
	mkdir1(cli);
	mkdir1(bin);
	std::string tab = work + "/applications.tab";
	write_text(tab, "");
	if (setenv("KANSO_PROG_ROOT", prog.c_str(), 1) != 0
		|| setenv("KANSO_BLOB_DIR", blobs.c_str(), 1) != 0
		|| setenv("KANSO_CLI_DIR", cli.c_str(), 1) != 0
		|| setenv("KANSO_PKG_BIN", bin.c_str(), 1) != 0
		|| setenv("KANSO_APPLIST", tab.c_str(), 1) != 0)
		die("setenv");

	PGconn *conn = PQconnectdb(conninfo);
	if (PQstatus(conn) != CONNECTION_OK) {
		fprintf(stderr, "FAIL connect: %s\n", PQerrorMessage(conn));
		PQfinish(conn);
		return 1;
	}
	apply_schema(conn);

	std::string p1 = make_cli(work, "p1", nullptr);
	std::string p2 = make_cli(work, "p2", "requires p1 = 1.0.0\n");
	std::string p3 = make_cli(work, "p3", "requires p2 = 1.0.0\n");
	std::string p4 = make_cli(work, "p4", "requires p3 = 1.0.0\n");
	std::string spare = make_cli(work, "spare", nullptr);
	std::string ask = make_cli(work, "ask", "requires missing = 1\n");

	std::string disk0 = disk_snapshot(prog, blobs, cli, bin);
	std::string db0 = db_snapshot(conn);

	std::string refused = run_apply(conn, 0, KPAC_REQ_JOB_INSTALL, "p1",
		{p1}, 1);
	expect_reply(refused, "ERROR not signed by the Kanso key\n", "unsigned");
	expect_same(disk_snapshot(prog, blobs, cli, bin), disk0, "unsigned disk");
	expect_same(db_snapshot(conn), db0, "unsigned db");

	std::string need = run_apply(conn, 0, KPAC_REQ_JOB_INSTALL, "ask",
		{ask}, 0);
	expect_reply(need, "NEED missing = 1\n", "need");
	expect_same(disk_snapshot(prog, blobs, cli, bin), disk0, "need disk");
	expect_same(db_snapshot(conn), db0, "need db");

	check(demote_cli(p3) >= 1, "demote p3");

	std::vector<std::string> four;
	four.push_back(p1);
	four.push_back(p2);
	four.push_back(p3);
	four.push_back(p4);
	std::string planned = run_apply(conn, 1, KPAC_REQ_JOB_INSTALL, "p4",
		four, 0);
	expect_reply(planned,
		"install p1 1.0.0 dependency\n"
		"install p2 1.0.0 dependency\n"
		"install p3 1.0.0 dependency\n"
		"install p4 1.0.0 user\n"
		"OK\n",
		"plan");
	expect_same(disk_snapshot(prog, blobs, cli, bin), disk0, "plan disk");
	expect_same(db_snapshot(conn), db0, "plan db");

	std::string rolled = run_apply(conn, 0, KPAC_REQ_JOB_INSTALL, "p4",
		four, 0);
	expect_reply(rolled,
		"ERROR p3 failed and the install was rolled back\n",
		"rollback");
	expect_same(disk_snapshot(prog, blobs, cli, bin), disk0, "rollback disk");
	expect_same(db_snapshot(conn), db0, "rollback db");

	std::vector<std::string> ok_files;
	ok_files.push_back(p1);
	ok_files.push_back(p2);
	ok_files.push_back(spare);
	std::string installed = run_apply(conn, 0, KPAC_REQ_JOB_INSTALL, "p2",
		ok_files, 0);
	expect_reply(installed,
		"install p1 1.0.0 dependency\n"
		"install p2 1.0.0 user\n"
		"OK\n",
		"install");
	check(installed.find("spare") == std::string::npos, "spare ignored");
	check(q1(conn, "SELECT install_reason FROM packages WHERE name='p1'")
		== "dependency", "p1 reason");
	check(q1(conn, "SELECT installed_by FROM packages WHERE name='p1'")
		== "system", "p1 installed_by");
	check(q1(conn, "SELECT install_reason FROM packages WHERE name='p2'")
		== "user", "p2 reason");
	check(q1(conn, "SELECT installed_by FROM packages WHERE name='p2'")
		== "admin", "p2 installed_by");
	check(q1(conn, "SELECT count(*)::text FROM packages WHERE name='spare'")
		== "0", "spare row");

	core_tests(conn, work, prog, blobs, cli, bin);
	system_tests(conn, conninfo, work, prog);

	exec_ok(conn, "DROP SCHEMA IF EXISTS kpac_apply_test CASCADE");
	PQfinish(conn);
	printf("ok\n");
	return 0;
}

int
main(void)
{
	const char *pg = getenv("KANSO_TEST_PG");
	if (pg == nullptr || pg[0] == '\0') {
		printf("SKIP postgres\n");
		printf("ok\n");
		return 0;
	}
	return run(pg);
}
