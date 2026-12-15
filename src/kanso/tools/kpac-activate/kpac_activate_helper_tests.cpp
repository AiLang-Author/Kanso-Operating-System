#include "activate_req.h"

#include "kpac.h"

#include <openssl/evp.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libpq-fe.h>

#include <sys/stat.h>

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

static void
store_u32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static void
store_u64(uint8_t *p, uint64_t v)
{
	for (int i = 0; i < 8; i++)
		p[i] = (uint8_t)(v >> (8 * i));
}

static void
store_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void
expect_parse(const char *text, int want, const char *msg)
{
	char user[33];
	char path[4096];
	const char *pass = nullptr;
	size_t pass_len = 0;
	int got = kpac_req_parse(text, strlen(text), user, sizeof(user), path,
		sizeof(path), &pass, &pass_len);
	if (got != want) {
		fprintf(stderr, "FAIL %s: got %d want %d\n", msg, got, want);
		exit(1);
	}
}

static void
test_parse_and_peer(void)
{
	check(kpac_helper_have_key() == 0, "key unnamed");
	check(kpac_peer_status(0) == 0, "root");
	check(kpac_peer_status(1000) == 0, "uid 1000");
	check(kpac_peer_status(1001) == 0, "uid 1001");
	check(kpac_peer_status(999) == 7, "uid 999");
	check(kpac_peer_status(1) == 7, "uid 1");

	char user[33];
	char path[4096];
	const char *pass = nullptr;
	size_t pass_len = 0;
	const char *ok = "ACTIVATE admin /tmp/tool.kpac\nPASS secret\n";
	check(kpac_req_parse(ok, strlen(ok), user, sizeof(user), path,
		sizeof(path), &pass, &pass_len) == 0, "parse ok");
	check(strcmp(user, "admin") == 0, "user");
	check(strcmp(path, "/tmp/tool.kpac") == 0, "path");
	check(pass_len == 6 && memcmp(pass, "secret", 6) == 0, "pass");

	std::string long_user(32, 'a');
	std::string line = "ACTIVATE " + long_user + " /tmp/a.kpac\nPASS x\n";
	check(kpac_req_parse(line.data(), line.size(), user, sizeof(user), path,
		sizeof(path), &pass, &pass_len) == 0, "user 32");
	line = "ACTIVATE " + long_user + "a /tmp/a.kpac\nPASS x\n";
	expect_parse(line.c_str(), 8, "user 33");
	expect_parse("ACTIVATE admin relative\nPASS x\n", 8, "relative");
	expect_parse("ACTIVATE admin /tmp/a.kpac\nPASS \n", 8, "empty pass");
	expect_parse("ACTIVATE admin /tmp/a.kpac\nPASS secret\nX", 8, "trailer");
	expect_parse("APPLY /dev/sdb\n", 8, "install verb");
	const char *sample = "ACTIVATE admin /tmp/a.kpac\nPASS secret\n";
	size_t sample_n = strlen(sample);
	char nulreq[64];
	memcpy(nulreq, sample, sample_n);
	nulreq[10] = '\0';
	char user_n[33];
	char path_n[64];
	const char *pass_n = nullptr;
	size_t pass_n_len = 0;
	check(kpac_req_parse(nulreq, sample_n, user_n, sizeof(user_n), path_n,
		sizeof(path_n), &pass_n, &pass_n_len) == 8, "nul in request");
	std::string pw(128, 'p');
	line = "ACTIVATE admin /tmp/a.kpac\nPASS " + pw + "\n";
	check(kpac_req_parse(line.data(), line.size(), user, sizeof(user), path,
		sizeof(path), &pass, &pass_len) == 0, "pass 128");
	line = "ACTIVATE admin /tmp/a.kpac\nPASS " + pw + "q\n";
	expect_parse(line.c_str(), 8, "pass 129");

	char reply[128];
	check(kpac_reply_text(reply, sizeof(reply), 0) > 0, "reply 0");
	check(strcmp(reply, "kpac-activate: ok\n\x1eSTATUS 0\n") == 0, "ok text");
	check(kpac_reply_text(reply, sizeof(reply), 3) > 0, "reply 3");
	check(strcmp(reply, "kpac-activate: activate failed\n\x1eSTATUS 3\n") == 0,
		"format text");
	check(kpac_reply_text(reply, sizeof(reply), 11) > 0, "reply 11");
	check(strstr(reply, "signature required") != nullptr, "status 11 text");
	check(strstr(reply, "STATUS 11\n") != nullptr, "status 11 number");

	const char *trust = reinterpret_cast<const char *>(1);
	check(kpac_sig_gate(0, 0, 0, &trust) == 0, "guest unsigned");
	check(trust == nullptr, "guest leaves trust");
	check(kpac_sig_gate(0, 1, 0, &trust) == 0, "guest present");
	check(kpac_sig_gate(1, 0, 0, &trust) == 11, "required missing");
	check(kpac_sig_gate(1, 1, 0, &trust) == 11, "required bad");
	check(kpac_sig_gate(1, 1, 1, &trust) == 0, "verified gate");
	check(trust != nullptr && strcmp(trust, "verified") == 0, "verified word");

	char log[256];
	check(kpac_log_line(log, sizeof(log), 0, "admin", "tool", "1",
		"unsigned", 1) == 0, "log");
	check(strstr(log, " admin tool 1 unsigned commit\n") != nullptr, "log fields");
	check(strstr(log, "s3cret-pass") == nullptr, "log has no password");
	check(kpac_log_line(log, sizeof(log), 0, "admin", "tool", "1",
		"s3cret-pass", 1) != 0, "password is not a trust word");

	check(kpac_helper_file_status("/no/such/kpac-file") == 10, "missing file");
	check(kpac_helper_file_status("/tmp") == 10, "directory");
}

static int
sign_file(const std::string &path, uint8_t pub[32], uint8_t bad_pub[32])
{
	EVP_PKEY_CTX *kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
	if (kctx == nullptr || EVP_PKEY_keygen_init(kctx) != 1)
		return -1;
	EVP_PKEY *pkey = nullptr;
	if (EVP_PKEY_keygen(kctx, &pkey) != 1) {
		EVP_PKEY_CTX_free(kctx);
		return -1;
	}
	EVP_PKEY_CTX_free(kctx);
	size_t pub_len = 32;
	if (EVP_PKEY_get_raw_public_key(pkey, pub, &pub_len) != 1 || pub_len != 32) {
		EVP_PKEY_free(pkey);
		return -1;
	}
	memcpy(bad_pub, pub, 32);
	bad_pub[0] ^= 0xff;

	std::vector<uint8_t> b = read_bin(path);
	uint64_t off = b.size();
	store_u32(b.data() + 8, 1);
	store_u64(b.data() + 88, off);
	uint8_t header[176];
	memcpy(header, b.data(), 176);
	memset(header + 112, 0, 64);
	uint8_t dig[32];
	sha256(header, 176, dig);
	memcpy(b.data() + 112, dig, 32);

	EVP_MD_CTX *md = EVP_MD_CTX_new();
	if (md == nullptr) {
		EVP_PKEY_free(pkey);
		return -1;
	}
	uint8_t sig[64];
	size_t sig_len = sizeof(sig);
	int ok = EVP_DigestSignInit(md, nullptr, nullptr, nullptr, pkey) == 1
		&& EVP_DigestSign(md, sig, &sig_len, b.data(), (size_t)off) == 1
		&& sig_len == 64;
	EVP_MD_CTX_free(md);
	EVP_PKEY_free(pkey);
	if (!ok)
		return -1;

	size_t at = b.size();
	b.resize(at + 12 + 64);
	memcpy(b.data() + at, "KSIG", 4);
	store_u16(b.data() + at + 4, 1);
	store_u16(b.data() + at + 6, 1);
	store_u16(b.data() + at + 8, 0);
	store_u16(b.data() + at + 10, 64);
	memcpy(b.data() + at + 12, sig, 64);
	write_text(path, std::string(reinterpret_cast<char *>(b.data()), b.size()));
	return 0;
}

static void
test_signature(void)
{
	std::string stage = g_dir + "/stage";
	mkdir1(stage);
	mkdir1(stage + "/usr");
	mkdir1(stage + "/usr/bin");
	std::string bin = stage + "/usr/bin/Tool";
	write_text(bin, "tool\n");
	if (chmod(bin.c_str(), 0755) != 0)
		die("chmod");
	std::string meta = g_dir + "/tool.meta";
	write_text(meta,
		"name tool\n"
		"version 1\n"
		"architecture x86_64\n"
		"summary Tool\n"
		"provides tool = 1\n"
		"requires kanso_base >= 2026.4\n");
	std::string out = g_dir + "/tool.kpac";
	kpac_status st = kpac_create(stage.c_str(), meta.c_str(), out.c_str());
	if (st != KPAC_OK) {
		fprintf(stderr, "FAIL create: %d\n", (int)st);
		exit(1);
	}
	kpac *pkg = nullptr;
	check(kpac_open(out.c_str(), &pkg) == KPAC_OK, "open unsigned");
	check(kpac_signature_present(pkg) == 0, "flag clear");
	uint8_t zero[32];
	memset(zero, 0, sizeof(zero));
	check(kpac_signature_verify(pkg, zero) == 0, "unsigned does not verify");
	kpac_close(pkg);

	uint8_t pub[32];
	uint8_t bad[32];
	check(sign_file(out, pub, bad) == 0, "sign");
	check(kpac_open(out.c_str(), &pkg) == KPAC_OK, "open signed");
	check(kpac_signature_present(pkg) == 1, "flag set");
	check(kpac_verify(pkg) == KPAC_OK, "checksums still match");
	check(kpac_signature_verify(pkg, pub) == 1, "ed25519");
	check(kpac_signature_verify(pkg, bad) == 0, "wrong key");
	const char *trust = nullptr;
	check(kpac_sig_gate(kpac_helper_have_key(), kpac_signature_present(pkg),
		kpac_signature_verify(pkg, pub), &trust) == 0, "production gate");
	check(trust == nullptr, "production does not mark verified");
	check(kpac_sig_gate(1, 1, kpac_signature_verify(pkg, pub), &trust) == 0,
		"named key would accept");
	check(strcmp(trust, "verified") == 0, "named key trust");
	check(kpac_sig_gate(1, 1, kpac_signature_verify(pkg, bad), &trust) == 11,
		"named key rejects");
	kpac_close(pkg);
}

static int
exec_ok(PGconn *conn, const char *sql)
{
	PGresult *r = PQexec(conn, sql);
	if (r == nullptr || PQresultStatus(r) != PGRES_COMMAND_OK) {
		fprintf(stderr, "FAIL sql: %s\n%s\n", sql, PQerrorMessage(conn));
		if (r != nullptr)
			PQclear(r);
		return -1;
	}
	PQclear(r);
	return 0;
}

static int
run_pg(const char *conninfo)
{
	PGconn *conn = PQconnectdb(conninfo);
	if (PQstatus(conn) != CONNECTION_OK) {
		fprintf(stderr, "FAIL connect: %s\n", PQerrorMessage(conn));
		PQfinish(conn);
		return 1;
	}
	if (exec_ok(conn, "DROP SCHEMA IF EXISTS kpac_helper_test CASCADE") != 0
		|| exec_ok(conn, "CREATE SCHEMA kpac_helper_test") != 0
		|| exec_ok(conn, "SET search_path TO kpac_helper_test, public") != 0
		|| exec_ok(conn, "CREATE EXTENSION IF NOT EXISTS pgcrypto") != 0
		|| exec_ok(conn,
			"CREATE TABLE users (username TEXT PRIMARY KEY, "
			"password_hash TEXT, is_admin BOOLEAN NOT NULL)") != 0
		|| exec_ok(conn,
			"CREATE TABLE packages (name TEXT PRIMARY KEY, trust TEXT)") != 0
		|| exec_ok(conn,
			"INSERT INTO users (username, password_hash, is_admin) VALUES "
			"('admin', crypt('secret', gen_salt('bf', 4)), true), "
			"('guest', crypt('guest', gen_salt('bf', 4)), false)") != 0
		|| exec_ok(conn,
			"INSERT INTO packages (name, trust) VALUES ('tool', 'present')") != 0) {
		PQfinish(conn);
		return 1;
	}
	check(kpac_helper_auth(conn, "admin", "secret") == 0, "auth ok");
	check(kpac_helper_auth(conn, "admin", "nope") == 9, "wrong password");
	check(kpac_helper_auth(conn, "guest", "guest") == 9, "not admin");
	check(kpac_helper_auth(conn, "missing", "secret") == 9, "missing user");
	check(kpac_helper_mark_verified(conn, "tool") == 0, "mark verified");
	PGresult *r = PQexec(conn, "SELECT trust FROM packages WHERE name='tool'");
	if (r == nullptr || PQresultStatus(r) != PGRES_TUPLES_OK
		|| PQntuples(r) != 1 || strcmp(PQgetvalue(r, 0, 0), "verified") != 0) {
		fprintf(stderr, "FAIL trust row\n");
		if (r != nullptr)
			PQclear(r);
		PQfinish(conn);
		return 1;
	}
	PQclear(r);
	exec_ok(conn, "DROP SCHEMA IF EXISTS kpac_helper_test CASCADE");
	PQfinish(conn);
	printf("pg ok\n");
	return 0;
}

int
main(void)
{
	char tmpl[] = "/tmp/kpac-helper-XXXXXX";
	char *made = mkdtemp(tmpl);
	if (made == nullptr)
		die("mkdtemp");
	g_dir = made;
	test_parse_and_peer();
	test_signature();
	const char *pg = getenv("KANSO_TEST_PG");
	if (pg == nullptr || pg[0] == '\0') {
		printf("SKIP postgres\n");
		printf("ok\n");
		return 0;
	}
	if (run_pg(pg) != 0)
		return 1;
	printf("ok\n");
	return 0;
}
