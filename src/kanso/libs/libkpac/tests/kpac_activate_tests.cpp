#include "kpac_vfs.h"
#include "kpac_internal.h"

#include <openssl/evp.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/stat.h>

#include <algorithm>
#include <string>
#include <vector>

static std::string g_dir;

static void
die(const char *msg)
{
	fprintf(stderr, "FAIL %s", msg);
	if (errno != 0)
		fprintf(stderr, ": %s", strerror(errno));
	fprintf(stderr, "\n");
	if (!g_dir.empty())
		fprintf(stderr, "dir %s\n", g_dir.c_str());
	exit(1);
}

static void
fail(const char *msg)
{
	errno = 0;
	die(msg);
}

static void
check(bool cond, const char *msg)
{
	if (!cond)
		fail(msg);
}

static void
expect_st(kpac_status got, kpac_status want, const char *msg)
{
	if (got != want) {
		fprintf(stderr, "FAIL %s: got %d want %d\n", msg, (int)got,
			(int)want);
		exit(1);
	}
}

static void
mkdir1(const std::string &path)
{
	if (mkdir(path.c_str(), 0755) != 0 && errno != EEXIST)
		die(path.c_str());
}

static void
write_text(const std::string &path, const std::string &body)
{
	FILE *f = fopen(path.c_str(), "wb");
	if (f == nullptr)
		die(path.c_str());
	if (!body.empty() && fwrite(body.data(), 1, body.size(), f) != body.size())
		die("fwrite");
	if (fclose(f) != 0)
		die("fclose");
}

static std::string
read_text(const std::string &path)
{
	FILE *f = fopen(path.c_str(), "rb");
	if (f == nullptr)
		die(path.c_str());
	std::string s;
	char buf[1024];
	while (true) {
		size_t n = fread(buf, 1, sizeof(buf), f);
		if (n > 0)
			s.append(buf, n);
		if (n < sizeof(buf))
			break;
	}
	if (ferror(f) != 0)
		die("fread");
	fclose(f);
	return s;
}

static void
sha256(const uint8_t *data, size_t n, uint8_t out[32])
{
	EVP_MD_CTX *ctx = EVP_MD_CTX_new();
	if (ctx == nullptr)
		die("evp");
	const uint8_t *p = data != nullptr ? data : reinterpret_cast<const uint8_t *>("");
	if (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1
		|| EVP_DigestUpdate(ctx, p, n) != 1
		|| EVP_DigestFinal_ex(ctx, out, nullptr) != 1)
		die("sha256");
	EVP_MD_CTX_free(ctx);
}

static std::string
hex32(const uint8_t dig[32])
{
	static const char kHex[] = "0123456789abcdef";
	std::string s(64, '0');
	for (int i = 0; i < 32; i++) {
		s[(size_t)i * 2] = kHex[dig[i] >> 4];
		s[(size_t)i * 2 + 1] = kHex[dig[i] & 0xf];
	}
	return s;
}

static void
rm_rf(const std::string &path)
{
	DIR *d = opendir(path.c_str());
	if (d == nullptr) {
		unlink(path.c_str());
		return;
	}
	struct dirent *de;
	while ((de = readdir(d)) != nullptr) {
		if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
			continue;
		rm_rf(path + "/" + de->d_name);
	}
	closedir(d);
	rmdir(path.c_str());
}

static std::vector<std::string>
list_names(const std::string &path)
{
	DIR *d = opendir(path.c_str());
	if (d == nullptr)
		die(path.c_str());
	std::vector<std::string> names;
	struct dirent *de;
	while ((de = readdir(d)) != nullptr) {
		if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
			continue;
		names.push_back(de->d_name);
	}
	closedir(d);
	std::sort(names.begin(), names.end());
	return names;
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
	if (r == nullptr || PQresultStatus(r) != PGRES_TUPLES_OK
		|| PQntuples(r) < 1) {
		fprintf(stderr, "FAIL query: %s\n%s\n", sql, PQerrorMessage(conn));
		if (r != nullptr)
			PQclear(r);
		exit(1);
	}
	std::string v;
	if (!PQgetisnull(r, 0, 0))
		v = PQgetvalue(r, 0, 0);
	PQclear(r);
	return v;
}

static void
apply_schema(PGconn *conn)
{
	static const char *kSql[] = {
		"DO $$ BEGIN IF NOT EXISTS (SELECT 1 FROM pg_roles WHERE rolname='app_user') THEN CREATE ROLE app_user NOLOGIN; END IF; END $$",
		"DO $$ BEGIN IF NOT EXISTS (SELECT 1 FROM pg_roles WHERE rolname='ailang_system_role') THEN CREATE ROLE ailang_system_role NOLOGIN; END IF; END $$",
		"DROP SCHEMA IF EXISTS kpac_act_test CASCADE",
		"CREATE SCHEMA kpac_act_test",
		"SET search_path TO kpac_act_test",
		"CREATE TABLE files (id BIGSERIAL PRIMARY KEY, parent_id BIGINT, name TEXT NOT NULL, type TEXT DEFAULT 'file', blob_uuid TEXT, blob_size BIGINT DEFAULT 0, permissions INTEGER DEFAULT 420, owner_role TEXT DEFAULT 'system', link_target TEXT)",
		"CREATE TABLE file_attributes (file_id BIGINT NOT NULL REFERENCES files(id) ON DELETE CASCADE, name TEXT NOT NULL, type_code INTEGER NOT NULL, value BYTEA NOT NULL, PRIMARY KEY (file_id, name))",
		"CREATE TABLE packages (name TEXT PRIMARY KEY, display_name TEXT, version TEXT DEFAULT '1.0', binary_path TEXT, has_binary BOOLEAN DEFAULT false, installed BOOLEAN DEFAULT false, installed_by TEXT DEFAULT 'system', file_count INTEGER DEFAULT 0, activated_at BIGINT DEFAULT 0, kpac_path TEXT, architecture TEXT, summary TEXT, trust TEXT NOT NULL DEFAULT 'unsigned', scope TEXT NOT NULL DEFAULT 'system', category TEXT NOT NULL DEFAULT 'app')",
		"CREATE TABLE package_files (package_name TEXT NOT NULL REFERENCES packages(name) ON DELETE CASCADE, file_id BIGINT NOT NULL REFERENCES files(id) ON DELETE CASCADE, file_path TEXT NOT NULL, PRIMARY KEY (package_name, file_id))",
		"CREATE TABLE package_manifest (package_name TEXT NOT NULL REFERENCES packages(name) ON DELETE CASCADE, path TEXT NOT NULL, kind TEXT NOT NULL, attr_name TEXT NOT NULL DEFAULT '', attr_type_code INTEGER NOT NULL DEFAULT 0, attr_value BYTEA NOT NULL DEFAULT ''::bytea, seq INTEGER NOT NULL DEFAULT 0, mode INTEGER NOT NULL DEFAULT 493, link_target TEXT NOT NULL DEFAULT '', raw_size BIGINT NOT NULL DEFAULT 0, blob_sha256 TEXT NOT NULL DEFAULT '', PRIMARY KEY (package_name, path, attr_name))",
		"CREATE TABLE package_resolvables (package_name TEXT NOT NULL REFERENCES packages(name) ON DELETE CASCADE, scope TEXT NOT NULL DEFAULT 'system', kind TEXT NOT NULL, name TEXT NOT NULL, op TEXT NOT NULL, version TEXT NOT NULL, PRIMARY KEY (package_name, scope, kind, name, op, version))",
		"CREATE TABLE applets (package TEXT NOT NULL, name TEXT NOT NULL, path TEXT NOT NULL, PRIMARY KEY (package, name))",
		"CREATE TABLE applications (section TEXT NOT NULL, name TEXT NOT NULL, path TEXT NOT NULL, signature TEXT NOT NULL DEFAULT '', icon BYTEA NOT NULL DEFAULT ''::bytea, origin TEXT NOT NULL DEFAULT 'system', PRIMARY KEY (section, name))",
		"CREATE TABLE users (username TEXT PRIMARY KEY, is_admin BOOLEAN NOT NULL DEFAULT false)",
		"CREATE TABLE capabilities (id BIGSERIAL PRIMARY KEY, principal TEXT NOT NULL, object_kind TEXT NOT NULL, object TEXT NOT NULL, verb TEXT NOT NULL)",
		"CREATE TABLE sandboxes (id TEXT PRIMARY KEY)",
		"CREATE OR REPLACE FUNCTION vfs_owner_known(role_name text) RETURNS boolean LANGUAGE sql STABLE SECURITY DEFINER SET search_path = pg_catalog, kpac_act_test AS $$ SELECT role_name IN ('shared', 'system', 'admin') OR EXISTS (SELECT 1 FROM users WHERE username = role_name) OR EXISTS (SELECT 1 FROM pg_roles WHERE rolname = role_name || '_user') OR EXISTS (SELECT 1 FROM sandboxes WHERE role_name = 'sandbox_' || id) $$",
		"REVOKE ALL ON FUNCTION vfs_owner_known(text) FROM PUBLIC",
		"GRANT EXECUTE ON FUNCTION vfs_owner_known(text) TO app_user",
		"GRANT INSERT, UPDATE, DELETE ON TABLE files TO app_user",
		"GRANT INSERT, UPDATE, DELETE ON TABLE file_attributes TO app_user",
		"GRANT USAGE, SELECT ON ALL SEQUENCES IN SCHEMA kpac_act_test TO app_user",
		"ALTER TABLE files ENABLE ROW LEVEL SECURITY",
		"ALTER TABLE file_attributes ENABLE ROW LEVEL SECURITY",
		"ALTER TABLE package_files ENABLE ROW LEVEL SECURITY",
		"ALTER TABLE package_manifest ENABLE ROW LEVEL SECURITY",
		"ALTER TABLE packages ENABLE ROW LEVEL SECURITY",
		"ALTER TABLE applications ENABLE ROW LEVEL SECURITY",
		"ALTER TABLE users ENABLE ROW LEVEL SECURITY",
		"ALTER TABLE sandboxes ENABLE ROW LEVEL SECURITY",
		"ALTER TABLE capabilities ENABLE ROW LEVEL SECURITY",
		"CREATE POLICY files_user ON files FOR ALL TO app_user USING (owner_role = replace(current_user, '_user', '') OR owner_role = 'shared' OR owner_role = 'system' OR EXISTS (SELECT 1 FROM users u WHERE u.is_admin = true AND u.username = replace(current_user, '_user', ''))) WITH CHECK (owner_role = replace(current_user, '_user', '') OR owner_role = 'shared' OR owner_role = 'system' OR (EXISTS (SELECT 1 FROM users u WHERE u.is_admin = true AND u.username = replace(current_user, '_user', '')) AND vfs_owner_known(owner_role)))",
		"CREATE POLICY files_system ON files FOR ALL TO ailang_system_role USING (true)",
		"CREATE POLICY fileattr_user ON file_attributes FOR ALL TO app_user USING (file_id IN (SELECT id FROM files))",
		"CREATE POLICY fileattr_system ON file_attributes FOR ALL TO ailang_system_role USING (true)",
		"CREATE POLICY users_self ON users FOR ALL TO app_user USING (username = replace(current_user, '_user', ''))",
		"CREATE POLICY users_system ON users FOR ALL TO ailang_system_role USING (true)",
		"CREATE POLICY packages_read ON packages FOR SELECT TO app_user USING (installed_by = 'system' OR installed_by = replace(current_user, '_user', '') OR EXISTS (SELECT 1 FROM capabilities c WHERE c.object_kind = 'package' AND c.verb = 'launch' AND c.object = packages.name AND (c.principal = 'everyone' OR c.principal = replace(current_user, '_user', '') OR (c.principal = 'admin' AND EXISTS (SELECT 1 FROM users u WHERE u.is_admin = true AND u.username = replace(current_user, '_user', ''))))) OR EXISTS (SELECT 1 FROM users u WHERE u.is_admin = true AND u.username = replace(current_user, '_user', '')))",
		"CREATE POLICY packages_system ON packages FOR ALL TO ailang_system_role USING (true)",
		"CREATE POLICY pkgfiles_read ON package_files FOR SELECT TO app_user USING (true)",
		"CREATE POLICY pkgfiles_system ON package_files FOR ALL TO ailang_system_role USING (true)",
		"CREATE POLICY pkgman_read ON package_manifest FOR SELECT TO app_user USING (true)",
		"CREATE POLICY pkgman_system ON package_manifest FOR ALL TO ailang_system_role USING (true)",
		"ALTER TABLE package_resolvables ENABLE ROW LEVEL SECURITY",
		"DROP POLICY IF EXISTS pkgres_read ON package_resolvables",
		"CREATE POLICY pkgres_read ON package_resolvables FOR SELECT TO app_user USING (true)",
		"DROP POLICY IF EXISTS pkgres_system ON package_resolvables",
		"CREATE POLICY pkgres_system ON package_resolvables FOR ALL TO ailang_system_role USING (true)",
		"ALTER TABLE applets ENABLE ROW LEVEL SECURITY",
		"DROP POLICY IF EXISTS applets_read ON applets",
		"CREATE POLICY applets_read ON applets FOR SELECT TO app_user USING (true)",
		"DROP POLICY IF EXISTS applets_system ON applets",
		"CREATE POLICY applets_system ON applets FOR ALL TO ailang_system_role USING (true)",
		"CREATE POLICY sandboxes_read ON sandboxes FOR SELECT TO app_user USING (true)",
		"CREATE POLICY sandboxes_system ON sandboxes FOR ALL TO ailang_system_role USING (true)",
		"CREATE POLICY apps_read ON applications FOR SELECT TO app_user USING (true)",
		"CREATE POLICY apps_system ON applications FOR ALL TO ailang_system_role USING (true)",
		"CREATE POLICY caps_read ON capabilities FOR SELECT TO app_user USING (true)",
		"CREATE POLICY caps_system ON capabilities FOR ALL TO ailang_system_role USING (true)",
		"INSERT INTO files (id, parent_id, name, type, owner_role, permissions) VALUES (1, NULL, '/', 'dir', 'system', 493)",
		"SELECT setval(pg_get_serial_sequence('files','id'), 1)",
		"INSERT INTO files (parent_id, name, type, owner_role, permissions) VALUES (1, 'usr', 'dir', 'system', 448)",
		"INSERT INTO files (parent_id, name, type, owner_role, permissions) SELECT id, 'bin', 'dir', 'system', 448 FROM files WHERE parent_id=1 AND name='usr'",
		"INSERT INTO packages (name, display_name, binary_path, has_binary, installed, installed_by) VALUES ('stylededit', 'StyledEdit', '', false, true, 'system')"
	};
	for (size_t i = 0; i < sizeof(kSql) / sizeof(kSql[0]); i++)
		exec_ok(conn, kSql[i]);
}

static void
must_chmod(const std::string &path, mode_t mode)
{
	if (chmod(path.c_str(), mode) != 0)
		die(path.c_str());
}

static kpac *
make_pkg(const std::string &work, const char *leaf, const std::string &meta)
{
	std::string stage = work + "/" + leaf + "-stage";
	mkdir1(stage);
	std::string meta_path = work + "/" + leaf + ".meta";
	write_text(meta_path, meta);
	std::string out = work + "/" + leaf + ".kpac";
	expect_st(kpac_create(stage.c_str(), meta_path.c_str(), out.c_str()),
		KPAC_OK, leaf);
	kpac *pkg = nullptr;
	expect_st(kpac_open(out.c_str(), &pkg), KPAC_OK, leaf);
	return pkg;
}

static void
add_dir(const std::string &stage, const char *rel)
{
	mkdir1(stage + "/" + rel);
	must_chmod(stage + "/" + rel, 0755);
}

static kpac *
styledit_pkg(const std::string &work)
{
	std::string stage = work + "/styledit-stage";
	mkdir1(stage);
	const char *dirs[] = {
		"usr", "usr/bin", "usr/lib", "usr/lib/kanso", "usr/lib/kanso/apps",
		"usr/share", "usr/share/kanso", "usr/share/kanso/apps"
	};
	for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
		add_dir(stage, dirs[i]);
	write_text(stage + "/usr/bin/StyledEdit", "stylededit\n");
	must_chmod(stage + "/usr/bin/StyledEdit", 0755);
	write_text(stage + "/usr/lib/kanso/apps/StyledEdit.so", "");
	must_chmod(stage + "/usr/lib/kanso/apps/StyledEdit.so", 0644);
	if (symlink("../../../bin/StyledEdit",
			(stage + "/usr/share/kanso/apps/StyledEdit").c_str()) != 0)
		die("symlink");
	std::string meta;
	meta += "name stylededit\n";
	meta += "version 1.0.0\n";
	meta += "architecture x86_64\n";
	meta += "summary StyledEdit\n";
	meta += "provides stylededit = 1.0.0\n";
	meta += "requires kanso_base >= 2026.4\n";
	meta += "applet\tProductivity\tStyledEdit\t/usr/bin/StyledEdit\n";
	meta += "attr\tusr/bin/StyledEdit\tBEOS:APP_SIG\t4d494d53\t";
	meta += "6170706c69636174696f6e2f782d766e642e4b616e736f2d5374796c656445646974\n";
	std::string meta_path = work + "/styledit.meta";
	write_text(meta_path, meta);
	std::string out = work + "/styledit.kpac";
	expect_st(kpac_create(stage.c_str(), meta_path.c_str(), out.c_str()),
		KPAC_OK, "styledit");
	kpac *pkg = nullptr;
	expect_st(kpac_open(out.c_str(), &pkg), KPAC_OK, "styledit open");
	return pkg;
}

/* A package named name that carries the App Store's two files. */
static kpac *
store_pkg(const std::string &work, const char *name, const char *version)
{
	std::string tag = std::string(name) + "-" + version;
	std::string stage = work + "/" + tag + "-stage";
	mkdir1(stage);
	const char *dirs[] = {
		"usr", "usr/bin", "usr/lib", "usr/lib/kanso", "usr/lib/kanso/apps"
	};
	for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
		add_dir(stage, dirs[i]);
	write_text(stage + "/usr/bin/Depot", std::string("depot ") + version);
	must_chmod(stage + "/usr/bin/Depot", 0755);
	write_text(stage + "/usr/lib/kanso/apps/Depot.so",
		std::string("so ") + version);
	must_chmod(stage + "/usr/lib/kanso/apps/Depot.so", 0644);
	std::string meta = std::string("name ") + name + "\nversion " + version
		+ "\narchitecture x86_64\nsummary App Store\nprovides " + name + " = "
		+ version + "\nrequires kanso_base >= 2026.4\nnet yes\n"
		"applet\tSystem\tApp Store\t/usr/bin/Depot\n";
	return make_pkg(work, tag.c_str(), meta);
}

static kpac *
simple_pkg(const std::string &work, const char *name, const char *summary,
	const char *file_name, const char *body, const char *applet)
{
	std::string stage = work + "/" + name + "-stage";
	mkdir1(stage);
	add_dir(stage, "usr");
	add_dir(stage, "usr/bin");
	std::string file = stage + "/usr/bin/" + file_name;
	write_text(file, body);
	must_chmod(file, 0755);
	std::string meta;
	meta += "name ";
	meta += name;
	meta += "\nversion 1.0.0\narchitecture x86_64\nsummary ";
	meta += summary;
	meta += "\nprovides ";
	meta += name;
	meta += " = 1.0.0\nrequires kanso_base >= 2026.4\n";
	if (applet != nullptr)
		meta += applet;
	return make_pkg(work, name, meta);
}

static void
check_blob(PGconn *conn, const kpac *pkg, const char *pkg_name,
	const char *file_path, const char *rel, const std::string &body,
	const std::string &blob_dir)
{
	std::string sql = "SELECT f.blob_uuid, f.blob_size::text FROM files f "
		"JOIN package_files pf ON pf.file_id=f.id WHERE pf.package_name='";
	sql += pkg_name;
	sql += "' AND pf.file_path='";
	sql += file_path;
	sql += "'";
	PGresult *r = PQexec(conn, sql.c_str());
	if (r == nullptr || PQresultStatus(r) != PGRES_TUPLES_OK || PQntuples(r) != 1)
		die("blob row");
	check(!PQgetisnull(r, 0, 0), "blob_uuid");
	std::string uuid = PQgetvalue(r, 0, 0);
	std::string sz = PQgetvalue(r, 0, 1);
	PQclear(r);
	check(!uuid.empty(), "blob_uuid empty");
	char expect_sz[32];
	snprintf(expect_sz, sizeof(expect_sz), "%zu", body.size());
	check(sz == expect_sz, "blob_size");
	std::string path = blob_dir + "/" + uuid + ".blob";
	struct stat st;
	if (stat(path.c_str(), &st) != 0)
		die(path.c_str());
	check((st.st_mode & 0777) == 0600, "blob mode");
	std::string got = read_text(path);
	check(got == body, "blob bytes");
	uint8_t dig[32];
	uint8_t md[32];
	sha256(reinterpret_cast<const uint8_t *>(body.data()), body.size(), dig);
	sha256(reinterpret_cast<const uint8_t *>(got.data()), got.size(), md);
	check(memcmp(dig, md, 32) == 0, "blob sha");
	bool found = false;
	uint32_t n = kpac_member_count(pkg);
	for (uint32_t i = 0; i < n; i++) {
		kpac_member m;
		expect_st(kpac_member_at(pkg, i, &m), KPAC_OK, "member_at");
		if (strcmp(m.path, rel) != 0)
			continue;
		found = true;
		check(m.sha256 != nullptr && memcmp(m.sha256, dig, 32) == 0,
			"member sha");
	}
	check(found, rel);
}

static int
run_pg(const char *conninfo)
{
	char tmpl[] = "/tmp/kpac-act-XXXXXX";
	char *made = mkdtemp(tmpl);
	if (made == nullptr)
		die("mkdtemp");
	g_dir = made;
	std::string work = g_dir;
	std::string blobs = work + "/blobs";
	mkdir1(blobs);
	std::string pkgbin = work + "/pkgbin";
	std::string clidir = work + "/clidir";
	mkdir1(pkgbin);
	mkdir1(clidir);
	if (setenv("KANSO_PKG_BIN", pkgbin.c_str(), 1) != 0)
		die("pkg bin");
	if (setenv("KANSO_CLI_DIR", clidir.c_str(), 1) != 0)
		die("cli dir");
	std::string clibin = work + "/clibin";
	std::string launchdir = work + "/launch";
	mkdir1(clibin);
	mkdir1(launchdir);
	if (setenv("KANSO_CLI_BIN", clibin.c_str(), 1) != 0)
		die("cli bin");
	if (setenv("KANSO_CLI_LAUNCH", launchdir.c_str(), 1) != 0)
		die("cli launch");
	std::string tab = work + "/applications.tab";
	write_text(tab, "Productivity\tStyledEdit\t/usr/bin/StyledEdit\n");
	if (setenv("KANSO_APPLIST", tab.c_str(), 1) != 0)
		die("setenv");
	if (setenv("KANSO_PROG_ROOT", work.c_str(), 1) != 0)
		die("prog root");

	PGconn *conn = PQconnectdb(conninfo);
	if (PQstatus(conn) != CONNECTION_OK) {
		fprintf(stderr, "FAIL connect: %s\n", PQerrorMessage(conn));
		PQfinish(conn);
		return 1;
	}
	apply_schema(conn);

	kpac_activate_opts opt;
	opt.scope = nullptr;
	opt.blob_dir = blobs.c_str();
	opt.kpac_path = nullptr;
	opt.core_update = 0;

	kpac *styled = styledit_pkg(work);
	exec_ok(conn, "SET ROLE app_user");
	expect_st(kpac_activate(conn, styled, &opt), KPAC_ERR_IO, "app_user");
	exec_ok(conn, "RESET ROLE");
	check(list_names(blobs).empty(), "app_user blobs");
	check(q1(conn, "SELECT activated_at::text FROM packages WHERE name='stylededit'") == "0",
		"app_user activated");

	expect_st(kpac_activate(conn, styled, &opt), KPAC_OK, "activate");
	check(q1(conn, "SELECT count(*)::text FROM package_manifest WHERE package_name='stylededit' AND path NOT LIKE '/%'") == "0",
		"manifest absolute");
	check(q1(conn, "SELECT path FROM package_manifest WHERE package_name='stylededit' AND attr_name='' AND path='/usr/bin/StyledEdit'") == "/usr/bin/StyledEdit",
		"manifest file");
	check_blob(conn, styled, "stylededit", "/usr/bin/StyledEdit",
		"usr/bin/StyledEdit", "stylededit\n", blobs);
	check_blob(conn, styled, "stylededit", "/usr/lib/kanso/apps/StyledEdit.so",
		"usr/lib/kanso/apps/StyledEdit.so", "", blobs);
	check(q1(conn, "SELECT link_target FROM files WHERE type='symlink' AND name='StyledEdit'") == "../../../bin/StyledEdit",
		"symlink");
	check(q1(conn, "SELECT permissions::text FROM files WHERE name='bin' AND parent_id=(SELECT id FROM files WHERE name='usr' AND parent_id=1)") == "448",
		"usr/bin mode");
	check(q1(conn, "SELECT kpac_path FROM packages WHERE name='stylededit'") == "/usr/share/kanso/packages/stylededit-1.0.0-x86_64.kpac",
		"kpac_path");
	check(q1(conn, "SELECT binary_path FROM packages WHERE name='stylededit'").empty(),
		"binary_path");
	check(q1(conn, "SELECT installed_by FROM packages WHERE name='stylededit'") == "system",
		"installed_by");
	check(q1(conn, "SELECT file_count::text FROM packages WHERE name='stylededit'") == "4",
		"file_count");
	check(q1(conn, "SELECT trust FROM packages WHERE name='stylededit'") == "unsigned",
		"trust");
	check(q1(conn, "SELECT category FROM packages WHERE name='stylededit'") == "app",
		"stylededit category");
	check(list_names(pkgbin).empty(), "app has no path link");
	std::string has = q1(conn, "SELECT has_binary::text FROM packages WHERE name='stylededit'");
	check(has == "t" || has == "true", "has_binary");
	check(q1(conn, "SELECT activated_at::text FROM packages WHERE name='stylededit'") != "0",
		"activated_at");
	check(q1(conn, "SELECT path FROM applets WHERE package='stylededit' AND name='StyledEdit'") == "/usr/bin/StyledEdit",
		"applet");
	check(q1(conn, "SELECT count(*)::text FROM applications WHERE section='Productivity' AND name='StyledEdit'") == "0",
		"no tab overwrite");
	check(read_text(work + "/usr/bin/StyledEdit") == "stylededit\n", "disk bin");
	{
		struct stat dst;
		check(lstat((work + "/usr/lib/kanso/apps/StyledEdit.so").c_str(), &dst) == 0
			&& S_ISREG(dst.st_mode), "disk module");
		check(lstat((work + "/usr/share/kanso/apps/StyledEdit").c_str(), &dst) == 0
			&& S_ISLNK(dst.st_mode), "disk menu link");
		check(lstat((work + "/usr/share/kanso/deskbar/menu/Productivity/StyledEdit").c_str(), &dst) == 0
			&& S_ISLNK(dst.st_mode), "disk deskbar link");
		check((dst.st_mode & 07000) == 0, "disk not setuid");
	}
	check(q1(conn, "SELECT link_target FROM package_manifest WHERE package_name='stylededit' AND path='/usr/share/kanso/deskbar/menu/Productivity/StyledEdit'") == "../../../apps/StyledEdit",
		"deskbar manifest link");
	check(q1(conn, "SELECT count(*)::text FROM package_resolvables WHERE package_name='stylededit'") == "2",
		"resolvable count");
	check(q1(conn, "SELECT scope || ' ' || kind || ' ' || name || ' ' || op || ' ' || version FROM package_resolvables WHERE package_name='stylededit' AND kind='provides'") == "system provides stylededit = 1.0.0",
		"provides");
	check(q1(conn, "SELECT scope || ' ' || kind || ' ' || name || ' ' || op || ' ' || version FROM package_resolvables WHERE package_name='stylededit' AND kind='requires'") == "system requires kanso_base >= 2026.4",
		"requires");
	check(q1(conn, "SELECT count(*)::text FROM packages WHERE name='kanso_base'") == "0",
		"no kanso_base package");
	check(q1(conn, "SELECT count(*)::text FROM package_resolvables WHERE kind='provides' AND name='kanso_base'") == "0",
		"no kanso_base provider");

	kpac *side = simple_pkg(work, "sidetool", "SideTool", "SideTool", "side\n",
		"applet\tProductivity\tSideTool\t/usr/bin/SideTool\n");
	expect_st(kpac_activate(conn, side, &opt), KPAC_OK, "sidetool");
	check(q1(conn, "SELECT origin FROM applications WHERE section='Productivity' AND name='SideTool'") == "sidetool",
		"origin");
	check(q1(conn, "SELECT path FROM applications WHERE section='Productivity' AND name='SideTool'") == "/usr/bin/SideTool",
		"app path");
	check(list_names(pkgbin).empty(), "sidetool has no path link");

	expect_st(kpac_deactivate(conn, "stylededit", blobs.c_str()), KPAC_OK,
		"deactivate");
	check(read_text(tab).find("StyledEdit") == std::string::npos,
		"tab line gone");
	{
		struct stat dst;
		check(lstat((work + "/usr/bin/StyledEdit").c_str(), &dst) != 0,
			"disk bin gone");
		check(lstat((work + "/usr/share/kanso/deskbar/menu/Productivity/StyledEdit").c_str(), &dst) != 0,
			"deskbar link gone");
		check(lstat((work + "/usr/share/kanso/deskbar/menu/Productivity/SideTool").c_str(), &dst) == 0
			&& S_ISLNK(dst.st_mode), "sidetool deskbar stayed");
		check(read_text(work + "/usr/bin/SideTool") == "side\n", "sidetool stayed");
	}
	check(q1(conn, "SELECT count(*)::text FROM applications WHERE name='StyledEdit'") == "0",
		"stylededit menu");
	check(q1(conn, "SELECT permissions::text FROM files WHERE name='bin' AND parent_id=(SELECT id FROM files WHERE name='usr' AND parent_id=1)") == "448",
		"usr/bin kept");
	check(q1(conn, "SELECT count(*)::text FROM package_files WHERE package_name='sidetool'") == "1",
		"second package file");
	check(q1(conn, "SELECT f.name FROM package_files pf JOIN files f ON f.id=pf.file_id WHERE pf.package_name='sidetool'") == "SideTool",
		"sidetool name");
	check(q1(conn, "SELECT count(*)::text FROM package_files WHERE package_name='stylededit'") == "0",
		"stylededit files gone");
	check(q1(conn, "SELECT count(*)::text FROM package_resolvables WHERE package_name='stylededit'") == "0",
		"resolvables deleted");
	check(q1(conn, "SELECT count(*)::text FROM package_resolvables WHERE package_name='sidetool'") == "2",
		"sidetool resolvables");

	exec_ok(conn, "INSERT INTO files (parent_id, name, type, owner_role, permissions) SELECT id, 'BoomLate', 'file', 'system', 420 FROM files WHERE name='bin' AND parent_id=(SELECT id FROM files WHERE name='usr' AND parent_id=1)");
	std::string planted = blobs + "/01234567-89ab-4def-8012-3456789abcde.blob";
	write_text(planted, "planted\n");
	std::vector<std::string> before = list_names(blobs);

	std::string boom_stage = work + "/boom-stage";
	mkdir1(boom_stage);
	add_dir(boom_stage, "usr");
	add_dir(boom_stage, "usr/bin");
	write_text(boom_stage + "/usr/bin/BoomEarly", "early\n");
	must_chmod(boom_stage + "/usr/bin/BoomEarly", 0755);
	write_text(boom_stage + "/usr/bin/BoomLate", "late\n");
	must_chmod(boom_stage + "/usr/bin/BoomLate", 0644);
	std::string boom_meta;
	boom_meta += "name boom\nversion 1.0.0\narchitecture x86_64\nsummary Boom\n";
	boom_meta += "provides boom = 1.0.0\nrequires kanso_base >= 2026.4\n";
	kpac *boom = make_pkg(work, "boom", boom_meta);
	expect_st(kpac_activate(conn, boom, &opt), KPAC_ERR_META, "boom");
	check(list_names(blobs) == before, "failed blobs absent");
	check(read_text(planted) == "planted\n", "existing blob");
	check(q1(conn, "SELECT count(*)::text FROM package_files WHERE package_name='boom'") == "0",
		"boom rows");
	check(q1(conn, "SELECT count(*)::text FROM package_resolvables WHERE package_name='boom'") == "0",
		"boom resolvables");
	check(q1(conn, "SELECT count(*)::text FROM packages WHERE name='boom'") == "0",
		"boom package");
	check(q1(conn, "SELECT count(*)::text FROM files WHERE name='BoomLate'") == "1",
		"preexisting child");

	expect_st(kpac_deactivate(conn, "sidetool", blobs.c_str()), KPAC_OK,
		"sidetool off");
	check(q1(conn, "SELECT count(*)::text FROM applications WHERE name='SideTool'") == "0",
		"sidetool menu");
	check(read_text(tab).find("SideTool") == std::string::npos,
		"sidetool not in tab");
	{
		struct stat dst;
		check(lstat((work + "/usr/bin/SideTool").c_str(), &dst) != 0,
			"sidetool disk gone");
	}

	std::string cli_stage = work + "/clitool-stage";
	mkdir1(cli_stage);
	add_dir(cli_stage, "usr");
	add_dir(cli_stage, "usr/bin");
	write_text(cli_stage + "/usr/bin/clitool", "#!/bin/sh\necho hi\n");
	must_chmod(cli_stage + "/usr/bin/clitool", 0755);
	std::string cli_meta;
	cli_meta += "name clitool\nversion 1.0.0\narchitecture x86_64\nsummary Cli tool\n";
	cli_meta += "provides clitool = 1.0.0\nrequires kanso_base >= 2026.4\n";
	cli_meta += "kind cli\nnet no\n";
	kpac *cli = make_pkg(work, "clitool", cli_meta);
	expect_st(kpac_activate(conn, cli, &opt), KPAC_OK, "cli");
	check(q1(conn, "SELECT category FROM packages WHERE name='clitool'") == "cli",
		"cli category");
	check(q1(conn, "SELECT count(*)::text FROM applets WHERE package='clitool'") == "0",
		"cli applets");
	check(q1(conn, "SELECT count(*)::text FROM applications WHERE origin='clitool'") == "0",
		"cli menu");
	check(read_text(tab).find("clitool") == std::string::npos, "cli not in tab");
	std::string link = pkgbin + "/clitool";
	struct stat lst;
	if (lstat(link.c_str(), &lst) != 0)
		die(link.c_str());
	check(S_ISLNK(lst.st_mode), "cli symlink");
	char lbuf[256];
	ssize_t ln = readlink(link.c_str(), lbuf, sizeof(lbuf));
	check(ln == (ssize_t)strlen("/usr/lib/kanso/kanso-cli-run"), "runner len");
	check(ln > 0 && memcmp(lbuf, "/usr/lib/kanso/kanso-cli-run", (size_t)ln) == 0,
		"runner target");
	std::string elf = clidir + "/clitool/clitool";
	struct stat est;
	if (stat(elf.c_str(), &est) != 0)
		die(elf.c_str());
	check((est.st_mode & 07777) == 0755, "cli mode");
	check(read_text(clidir + "/index/clitool") == "net no\n" + elf + "\n",
		"cli index");
	std::string other_stage = work + "/othercli-stage";
	mkdir1(other_stage);
	add_dir(other_stage, "usr");
	add_dir(other_stage, "usr/bin");
	write_text(other_stage + "/usr/bin/clitool", "other\n");
	must_chmod(other_stage + "/usr/bin/clitool", 0755);
	std::string other_meta;
	other_meta += "name othercli\nversion 1.0.0\narchitecture x86_64\nsummary Other\n";
	other_meta += "provides othercli = 1.0.0\nrequires kanso_base >= 2026.4\n";
	other_meta += "kind cli\nnet no\n";
	kpac *other = make_pkg(work, "othercli", other_meta);
	expect_st(kpac_activate(conn, other, &opt), KPAC_ERR_META, "cli conflict");
	check(q1(conn, "SELECT count(*)::text FROM packages WHERE name='othercli'") == "0",
		"conflict wrote no row");
	check(read_text(clidir + "/index/clitool") == "net no\n" + elf + "\n",
		"conflict kept index");
	write_text(cli_stage + "/usr/bin/clitool", "#!/bin/sh\necho two\n");
	must_chmod(cli_stage + "/usr/bin/clitool", 0755);
	cli_meta = "name clitool\nversion 1.0.1\narchitecture x86_64\nsummary Cli tool\n";
	cli_meta += "provides clitool = 1.0.1\nrequires kanso_base >= 2026.4\n";
	cli_meta += "kind cli\nnet no\n";
	kpac *cli2 = make_pkg(work, "clitool", cli_meta);
	expect_st(kpac_activate(conn, cli2, &opt), KPAC_OK, "cli replace");
	check(q1(conn, "SELECT version FROM packages WHERE name='clitool'") == "1.0.1",
		"cli version");
	check(read_text(elf) == "#!/bin/sh\necho two\n", "replaced elf");
	check(list_names(pkgbin).size() == 1, "one path link");
	expect_st(kpac_deactivate(conn, "clitool", blobs.c_str()), KPAC_OK, "cli off");
	check(lstat(link.c_str(), &lst) != 0 && errno == ENOENT, "link removed");
	check(lstat(elf.c_str(), &est) != 0, "elf removed");
	check(lstat((clidir + "/index/clitool").c_str(), &est) != 0, "index removed");
	check(q1(conn, "SELECT count(*)::text FROM package_files WHERE package_name='clitool'") == "0",
		"cli rows gone");
	kpac_close(cli2);
	kpac_close(other);
	kpac_close(cli);

	const char *fetch_body = "vendor-elf\n";
	uint8_t fetch_dig[32];
	sha256(reinterpret_cast<const uint8_t *>(fetch_body), strlen(fetch_body),
		fetch_dig);
	std::string fetch_meta;
	fetch_meta += "name fetchcli\nversion 1.0.0\narchitecture x86_64\nsummary Fetch cli\n";
	fetch_meta += "provides fetchcli = 1.0.0\nrequires kanso_base >= 2026.4\n";
	fetch_meta += "kind cli\nnet yes\n";
	fetch_meta += "fetch\tusr/libexec/kanso-cli/fetchcli/fetchcli\t0755\t";
	fetch_meta += hex32(fetch_dig);
	fetch_meta += "\t";
	fetch_meta += std::to_string(strlen(fetch_body));
	fetch_meta += "\thttps://example.com/fetchcli\n";
	fetch_meta += "cli\tfetchcli\t/usr/libexec/kanso-cli/fetchcli/fetchcli\t.grok\n";
	fetch_meta += "env\tDISABLE_AUTOUPDATER=1\n";
	kpac *fetch = make_pkg(work, "fetchcli", fetch_meta);
	uint32_t fetch_index = 0;
	bool fetch_found = false;
	uint32_t fetch_n = kpac_member_count(fetch);
	for (uint32_t i = 0; i < fetch_n; i++) {
		kpac_member m;
		expect_st(kpac_member_at(fetch, i, &m), KPAC_OK, "fetch member");
		if (m.kind != 4)
			continue;
		fetch_index = i;
		fetch_found = true;
	}
	check(fetch_found, "fetch member index");
	std::vector<std::string> fetch_before = list_names(blobs);
	expect_st(kpac_activate(conn, fetch, &opt), KPAC_ERR_IO, "fetch empty");
	check(list_names(blobs) == fetch_before, "fetch empty blobs");
	check(q1(conn, "SELECT count(*)::text FROM packages WHERE name='fetchcli'") == "0",
		"fetch empty package");
	check(q1(conn, "SELECT count(*)::text FROM package_files WHERE package_name='fetchcli'") == "0",
		"fetch empty rows");
	std::string fetch_long = std::string(fetch_body) + "x";
	expect_st(kpac_fetch_set(fetch, fetch_index,
		reinterpret_cast<const uint8_t *>(fetch_long.data()),
		fetch_long.size()), KPAC_OK, "fetch set long");
	expect_st(kpac_activate(conn, fetch, &opt), KPAC_ERR_CHECKSUM, "fetch size");
	check(list_names(blobs) == fetch_before, "fetch size blobs");
	check(q1(conn, "SELECT count(*)::text FROM packages WHERE name='fetchcli'") == "0",
		"fetch size package");
	std::string fetch_bad = fetch_body;
	fetch_bad[0] = 'V';
	expect_st(kpac_fetch_set(fetch, fetch_index,
		reinterpret_cast<const uint8_t *>(fetch_bad.data()),
		fetch_bad.size()), KPAC_OK, "fetch set bad");
	expect_st(kpac_activate(conn, fetch, &opt), KPAC_ERR_CHECKSUM, "fetch hash");
	check(list_names(blobs) == fetch_before, "fetch hash blobs");
	check(q1(conn, "SELECT count(*)::text FROM package_files WHERE package_name='fetchcli'") == "0",
		"fetch hash rows");
	expect_st(kpac_fetch_set(fetch, fetch_index,
		reinterpret_cast<const uint8_t *>(fetch_body),
		strlen(fetch_body)), KPAC_OK, "fetch set good");
	expect_st(kpac_activate(conn, fetch, &opt), KPAC_OK, "fetch");
	check_blob(conn, fetch, "fetchcli",
		"/usr/libexec/kanso-cli/fetchcli/fetchcli",
		"usr/libexec/kanso-cli/fetchcli/fetchcli", fetch_body, blobs);
	std::string fetch_link = clibin + "/fetchcli";
	struct stat fetch_st;
	if (lstat(fetch_link.c_str(), &fetch_st) != 0)
		die(fetch_link.c_str());
	check(S_ISLNK(fetch_st.st_mode), "fetch symlink");
	char fetch_lbuf[64];
	ssize_t fetch_ln = readlink(fetch_link.c_str(), fetch_lbuf, sizeof(fetch_lbuf));
	check(fetch_ln == (ssize_t)strlen("/usr/bin/kpac-cli"), "fetch runner len");
	check(fetch_ln > 0 && memcmp(fetch_lbuf, "/usr/bin/kpac-cli",
		(size_t)fetch_ln) == 0, "fetch runner");
	std::string fetch_index_text = read_text(launchdir + "/fetchcli");
	check(fetch_index_text.find("package fetchcli\n") == 0, "fetch index package");
	check(fetch_index_text.find(
		"exec usr/libexec/kanso-cli/fetchcli/fetchcli\n") != std::string::npos,
		"fetch index exec");
	check(fetch_index_text.find("state .grok\n") != std::string::npos,
		"fetch index state");
	check(fetch_index_text.find("net yes\n") != std::string::npos, "fetch index net");
	check(fetch_index_text.find("cpu 0\n") != std::string::npos, "fetch index cpu");
	check(fetch_index_text.find("env DISABLE_AUTOUPDATER=1\n") != std::string::npos,
		"fetch index env");
	check(fetch_index_text.find("blob ") != std::string::npos, "fetch index blob");
	check(lstat((clidir + "/fetchcli").c_str(), &fetch_st) != 0,
		"fetch elf stays off ext4");
	expect_st(kpac_deactivate(conn, "fetchcli", blobs.c_str()), KPAC_OK,
		"fetch off");
	check(lstat(fetch_link.c_str(), &fetch_st) != 0 && errno == ENOENT,
		"fetch link removed");
	check(lstat((launchdir + "/fetchcli").c_str(), &fetch_st) != 0,
		"fetch index removed");
	check(q1(conn, "SELECT count(*)::text FROM package_files WHERE package_name='fetchcli'") == "0",
		"fetch rows gone");
	kpac_close(fetch);

	write_text(work + "/usr/bin/Workspaces", "spaces\n");
	must_chmod(work + "/usr/bin/Workspaces", 0755);
	write_text(work + "/usr/bin/FileManager", "filemanager\n");
	must_chmod(work + "/usr/bin/FileManager", 0755);
	write_text(work + "/usr/bin/Depot", "image depot");
	must_chmod(work + "/usr/bin/Depot", 0755);
	/* The schema's own row for the store has no version. */
	exec_ok(conn, "INSERT INTO packages (name, display_name, version, installed, installed_by) VALUES ('depot', 'App Store', NULL, true, 'system')");
	write_text(tab,
		"Productivity\tWorkspaces\t/usr/bin/Workspaces\n"
		"Productivity\tFileManager\t/usr/bin/FileManager\n"
		"Productivity\tApp Store\t/usr/bin/Depot\n");
	expect_st(kpac_seed_image_apps(conn), KPAC_OK, "seed");
	check(q1(conn, "SELECT installed::text FROM packages WHERE name='workspaces'") == "t"
		|| q1(conn, "SELECT installed::text FROM packages WHERE name='workspaces'") == "true",
		"workspaces seeded");
	check(q1(conn, "SELECT path FROM package_manifest WHERE package_name='workspaces' AND path='/usr/bin/Workspaces'") == "/usr/bin/Workspaces",
		"workspaces manifest");
	check(q1(conn, "SELECT path FROM applets WHERE package='workspaces'") == "/usr/bin/Workspaces",
		"workspaces applet");
	check(q1(conn, "SELECT count(*)::text FROM packages WHERE name='filemanager'") == "0",
		"filemanager not seeded");
	check(q1(conn, "SELECT version FROM packages WHERE name='depot' AND installed") == "1.0.0",
		"depot seeded with a version");
	check(q1(conn, "SELECT installed_by FROM packages WHERE name='depot'") == "system",
		"depot is the system's");
	exec_ok(conn, "INSERT INTO packages (name, display_name, installed, installed_by) VALUES ('filemanager', 'FileManager', true, 'system')");
	expect_st(kpac_deactivate(conn, "filemanager", blobs.c_str()), KPAC_ERR_META,
		"filemanager stays");
	check(read_text(work + "/usr/bin/FileManager") == "filemanager\n", "filemanager file");
	{
		kpac *next = store_pkg(work, "depot", "1.0.1");
		kpac *thief = store_pkg(work, "thief", "9.0.0");
		kpac *filemanager = simple_pkg(work, "filemanager", "FileManager", "FileManager",
			"new filemanager\n", nullptr);
		size_t had = list_names(blobs).size();
		expect_st(kpac_activate(conn, next, &opt), KPAC_ERR_META,
			"depot without the flag");
		expect_st(kpac_activate(conn, next, nullptr), KPAC_ERR_META,
			"depot without options");
		opt.core_update = 1;
		expect_st(kpac_activate(conn, thief, &opt), KPAC_ERR_META,
			"another package with the store's files");
		expect_st(kpac_activate(conn, filemanager, &opt), KPAC_ERR_META,
			"filemanager with the flag");
		check(read_text(work + "/usr/bin/Depot") == "image depot",
			"depot untouched");
		check(read_text(work + "/usr/bin/FileManager") == "filemanager\n",
			"filemanager untouched");
		check(list_names(blobs).size() == had, "refused depot blobs");
		expect_st(kpac_activate(conn, next, &opt), KPAC_OK, "depot update");
		opt.core_update = 0;
		check(read_text(work + "/usr/bin/Depot") == "depot 1.0.1",
			"depot program replaced");
		check(read_text(work + "/usr/lib/kanso/apps/Depot.so") == "so 1.0.1",
			"depot module replaced");
		check(q1(conn, "SELECT version FROM packages WHERE name='depot'") == "1.0.1",
			"depot version");
		check(q1(conn, "SELECT installed_by FROM packages WHERE name='depot'") == "system",
			"depot stays the system's");
		expect_st(kpac_deactivate(conn, "depot", blobs.c_str()), KPAC_ERR_META,
			"depot stays");
		check(read_text(work + "/usr/bin/Depot") == "depot 1.0.1",
			"depot still there");
		expect_st(kpac_seed_image_apps(conn), KPAC_OK, "seed after update");
		check(q1(conn, "SELECT version FROM packages WHERE name='depot'") == "1.0.1",
			"seeding keeps the updated version");
		kpac_close(next);
		kpac_close(thief);
		kpac_close(filemanager);
	}
	expect_st(kpac_deactivate(conn, "workspaces", blobs.c_str()), KPAC_OK,
		"workspaces off");
	{
		struct stat dst;
		check(lstat((work + "/usr/bin/Workspaces").c_str(), &dst) != 0,
			"workspaces gone");
	}
	check(read_text(tab).find("Workspaces") == std::string::npos, "workspaces tab");
	expect_st(kpac_seed_image_apps(conn), KPAC_OK, "seed again");
	check(q1(conn, "SELECT installed::text FROM packages WHERE name='workspaces'") == "f"
		|| q1(conn, "SELECT installed::text FROM packages WHERE name='workspaces'") == "false",
		"removed stays removed");

	std::string eng = work + "/engine-stage";
	mkdir1(eng);
	add_dir(eng, "usr");
	add_dir(eng, "usr/bin");
	add_dir(eng, "usr/lib");
	add_dir(eng, "usr/lib/iceweasel");
	write_text(eng + "/usr/bin/Iceweasel", "iw\n");
	must_chmod(eng + "/usr/bin/Iceweasel", 0755);
	write_text(eng + "/usr/lib/iceweasel/iceweasel", "engine\n");
	must_chmod(eng + "/usr/lib/iceweasel/iceweasel", 0755);
	std::string eng_meta;
	eng_meta += "name iceweasel\nversion 153.5.1\narchitecture x86_64\nsummary Iceweasel\n";
	eng_meta += "provides iceweasel = 153.5.1\nrequires kanso_base >= 2026.4\n";
	eng_meta += "net yes\n";
	eng_meta += "applet\tProductivity\tIceweasel\t/usr/bin/Iceweasel\n";
	kpac *iw = make_pkg(work, "engine", eng_meta);
	expect_st(kpac_activate(conn, iw, &opt), KPAC_OK, "iceweasel");
	check(read_text(work + "/usr/lib/iceweasel/iceweasel") == "engine\n", "engine file");
	expect_st(kpac_deactivate(conn, "iceweasel", blobs.c_str()), KPAC_OK, "iceweasel off");
	{
		struct stat dst;
		check(lstat((work + "/usr/lib/iceweasel/iceweasel").c_str(), &dst) != 0,
			"engine file gone");
		check(lstat((work + "/usr/lib/iceweasel").c_str(), &dst) != 0,
			"engine dir gone");
		check(lstat((work + "/usr/bin/Iceweasel").c_str(), &dst) != 0,
			"launcher gone");
	}

	std::string hdr = work + "/headers-stage";
	mkdir1(hdr);
	add_dir(hdr, "usr");
	add_dir(hdr, "usr/include");
	add_dir(hdr, "usr/include/kanso");
	write_text(hdr + "/usr/include/kanso/hello.h", "nope\n");
	add_dir(hdr, "usr/lib");
	write_text(hdr + "/usr/lib/libc.so", "nope\n");
	std::string hdr_meta;
	hdr_meta += "name headers\nversion 1.0.0\narchitecture x86_64\nsummary Headers\n";
	hdr_meta += "provides headers = 1.0.0\nrequires kanso_base >= 2026.4\n";
	kpac *headers = make_pkg(work, "headers", hdr_meta);
	size_t blobs_before = list_names(blobs).size();
	expect_st(kpac_activate(conn, headers, &opt), KPAC_ERR_META, "headers");
	{
		struct stat dst;
		check(lstat((work + "/usr/include/kanso/hello.h").c_str(), &dst) != 0,
			"app cannot write headers");
		check(lstat((work + "/usr/lib/libc.so").c_str(), &dst) != 0,
			"app cannot write libc.so");
	}
	check(q1(conn, "SELECT count(*)::text FROM packages WHERE name='headers'") == "0",
		"headers not recorded");
	check(list_names(blobs).size() == blobs_before, "headers blobs");

	std::string bad = work + "/elsewhere-stage";
	mkdir1(bad);
	add_dir(bad, "usr");
	add_dir(bad, "usr/lib");
	add_dir(bad, "usr/lib/elsewhere");
	write_text(bad + "/usr/lib/elsewhere/prog", "nope\n");
	must_chmod(bad + "/usr/lib/elsewhere/prog", 0755);
	std::string bad_meta;
	bad_meta += "name elsewhere\nversion 1.0.0\narchitecture x86_64\nsummary Elsewhere\n";
	bad_meta += "provides elsewhere = 1.0.0\nrequires kanso_base >= 2026.4\n";
	kpac *elsewhere = make_pkg(work, "elsewhere", bad_meta);
	std::string errfile = work + "/elsewhere.err";
	int saved_err = dup(STDERR_FILENO);
	int errfd = open(errfile.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	check(saved_err >= 0 && errfd >= 0, "elsewhere stderr");
	check(dup2(errfd, STDERR_FILENO) == STDERR_FILENO, "elsewhere dup");
	close(errfd);
	blobs_before = list_names(blobs).size();
	kpac_status bad_st = kpac_activate(conn, elsewhere, &opt);
	fflush(stderr);
	check(dup2(saved_err, STDERR_FILENO) == STDERR_FILENO, "elsewhere restore");
	close(saved_err);
	expect_st(bad_st, KPAC_ERR_META, "elsewhere");
	check(read_text(errfile).find(
		"kpac-activate: refused /usr/lib/elsewhere/prog\n") != std::string::npos,
		"elsewhere log");
	{
		struct stat dst;
		check(lstat((work + "/usr/lib/elsewhere/prog").c_str(), &dst) != 0,
			"elsewhere file");
		check(lstat((work + "/usr/lib/elsewhere").c_str(), &dst) != 0,
			"elsewhere dir");
	}
	check(q1(conn, "SELECT count(*)::text FROM packages WHERE name='elsewhere'") == "0",
		"elsewhere not recorded");
	check(list_names(blobs).size() == blobs_before, "elsewhere blobs");
	kpac_close(elsewhere);
	std::string sdk_stage = work + "/sdk-stage";
	mkdir1(sdk_stage);
	add_dir(sdk_stage, "usr");
	add_dir(sdk_stage, "usr/include");
	add_dir(sdk_stage, "usr/include/kanso");
	write_text(sdk_stage + "/usr/include/kanso/hello.h", "yes\n");
	add_dir(sdk_stage, "usr/lib");
	write_text(sdk_stage + "/usr/lib/libc.so", "GROUP ( /lib64/libc.so.6 )\n");
	std::string sdk_meta;
	sdk_meta += "name kanso-sdk\nversion 1.0.0\narchitecture x86_64\nsummary Kanso SDK\n";
	sdk_meta += "provides kanso-sdk = 1.0.0\nrequires kanso_base >= 2026.4\n";
	kpac *sdk = make_pkg(work, "sdk", sdk_meta);
	expect_st(kpac_activate(conn, sdk, &opt), KPAC_OK, "sdk");
	check(read_text(work + "/usr/include/kanso/hello.h") == "yes\n", "sdk header");
	check(read_text(work + "/usr/lib/libc.so") == "GROUP ( /lib64/libc.so.6 )\n",
		"sdk libc.so");
	expect_st(kpac_deactivate(conn, "kanso-sdk", blobs.c_str()), KPAC_OK, "sdk off");
	{
		struct stat dst;
		check(lstat((work + "/usr/include/kanso/hello.h").c_str(), &dst) != 0,
			"sdk header gone");
	}
	kpac_close(sdk);
	kpac_close(headers);
	kpac_close(iw);

	kpac_close(boom);
	kpac_close(side);
	kpac_close(styled);
	exec_ok(conn, "DROP SCHEMA IF EXISTS kpac_act_test CASCADE");
	PQfinish(conn);
	rm_rf(work);
	g_dir.clear();
	return 0;
}

int
main(void)
{
	const char *cs = getenv("KANSO_TEST_PG");
	if (cs == nullptr || cs[0] == '\0') {
		printf("SKIP\n");
		return 0;
	}
	return run_pg(cs);
}
