#include "activate_req.h"

#include "kpac.h"

#include <openssl/evp.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libpq-fe.h>
#include <openssl/pem.h>

#include <sys/socket.h>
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

static int
parse_of(const char *text, int *op, char *user, char *name,
	const char **pass, size_t *pass_len, int *job, int *file_count)
{
	return kpac_req_parse(text, strlen(text), op, user, 33, name, 129,
		pass, pass_len, job, file_count);
}

static void
expect_parse(const char *text, int want, const char *msg)
{
	int op = 0;
	char user[33];
	char name[129];
	const char *pass = nullptr;
	size_t pass_len = 0;
	int job = 0;
	int files = -1;
	int got = parse_of(text, &op, user, name, &pass, &pass_len, &job, &files);
	if (got != want) {
		fprintf(stderr, "FAIL %s: got %d want %d\n", msg, got, want);
		exit(1);
	}
}

static void
test_parse_and_peer(void)
{
	check(kpac_helper_have_key() == 0, "image key is not loaded");
	check(kpac_helper_key_status() == 11, "missing image key");
	check(kpac_peer_status(0) == 0, "root");
	check(kpac_peer_status(1000) == 0, "uid 1000");
	check(kpac_peer_status(1001) == 0, "uid 1001");
	check(kpac_peer_status(999) == 7, "uid 999");
	check(kpac_peer_status(1) == 7, "uid 1");

	int op = 0;
	char user[33];
	char name[129];
	const char *pass = nullptr;
	size_t pass_len = 0;
	int job = 0;
	int files = -1;
	const char *ok = "INSTALL admin\nPASS secret\n";
	check(parse_of(ok, &op, user, name, &pass, &pass_len, &job, &files) == 0,
		"parse ok");
	check(op == KPAC_OP_INSTALL, "install op");
	check(strcmp(user, "admin") == 0, "user");
	check(name[0] == '\0', "install has no name");
	check(pass_len == 6 && memcmp(pass, "secret", 6) == 0, "pass");

	std::string long_user(32, 'a');
	std::string line = "INSTALL " + long_user + "\nPASS x\n";
	check(parse_of(line.c_str(), &op, user, name, &pass, &pass_len, &job,
		&files) == 0, "user 32");
	line = "INSTALL " + long_user + "a\nPASS x\n";
	expect_parse(line.c_str(), 8, "user 33");
	expect_parse("INSTALL admin\nPASS \n", 8, "empty pass");
	expect_parse("INSTALL admin\nPASS secret\nX", 8, "trailer");
	expect_parse("ACTIVATE admin /tmp/tool.kpac\nPASS secret\n", 8,
		"old activate");
	expect_parse("APPLY /dev/sdb\n", 8, "install verb");
	const char *sample = "INSTALL admin\nPASS secret\n";
	size_t sample_n = strlen(sample);
	char nulreq[64];
	memcpy(nulreq, sample, sample_n);
	nulreq[10] = '\0';
	int op_n = 0;
	char user_n[33];
	char name_n[129];
	const char *pass_n = nullptr;
	size_t pass_n_len = 0;
	int job_n = 0;
	int files_n = -1;
	check(kpac_req_parse(nulreq, sample_n, &op_n, user_n, sizeof(user_n),
		name_n, sizeof(name_n), &pass_n, &pass_n_len, &job_n, &files_n) == 8,
		"nul in request");
	std::string pw(128, 'p');
	line = "INSTALL admin\nPASS " + pw + "\n";
	check(parse_of(line.c_str(), &op, user, name, &pass, &pass_len, &job,
		&files) == 0, "pass 128");
	line = "INSTALL admin\nPASS " + pw + "q\n";
	expect_parse(line.c_str(), 8, "pass 129");

	const char *rm = "REMOVE admin tool\nPASS x\n";
	check(parse_of(rm, &op, user, name, &pass, &pass_len, &job, &files) == 0,
		"remove");
	check(op == KPAC_OP_REMOVE, "remove op");
	check(strcmp(user, "admin") == 0 && strcmp(name, "tool") == 0,
		"remove fields");
	expect_parse("REMOVE admin\nPASS x\n", 8, "remove without name");
	expect_parse("REMOVE admin bad name\nPASS x\n", 8, "remove two names");
	expect_parse("LIST\n", 0, "list");
	check(parse_of("LIST\n", &op, user, name, &pass, &pass_len, &job, &files) == 0
		&& op == KPAC_OP_LIST && pass == nullptr && job == 0 && files == -1,
		"list fields");
	expect_parse("LIST\nPASS x\n", 8, "list password");
	expect_parse("LIST extra\n", 8, "list extra");
	check(kpac_req_fd_status(KPAC_OP_INSTALL, 0) == 10, "install missing fd");
	check(kpac_req_fd_status(KPAC_OP_INSTALL, 1) == 0, "install one fd");
	check(kpac_req_fd_status(KPAC_OP_INSTALL, 2) == 8, "install extra fd");
	check(kpac_req_fd_status(KPAC_OP_REMOVE, 0) == 0, "remove no fd");
	check(kpac_req_fd_status(KPAC_OP_LIST, 1) == 8, "list with fd");

	const char *plan = "PLAN admin\nJOB install hello\nFILES 0\n";
	check(parse_of(plan, &op, user, name, &pass, &pass_len, &job, &files) == 0,
		"plan");
	check(op == KPAC_OP_PLAN && job == KPAC_REQ_JOB_INSTALL, "plan op");
	check(strcmp(user, "admin") == 0 && strcmp(name, "hello") == 0,
		"plan fields");
	check(files == 0 && pass == nullptr, "plan has no password");
	const char *upd = "APPLY admin\nPASS secret\nJOB update *\nFILES 2\n";
	check(parse_of(upd, &op, user, name, &pass, &pass_len, &job, &files) == 0,
		"apply update");
	check(op == KPAC_OP_APPLY && job == KPAC_REQ_JOB_UPDATE, "apply op");
	check(strcmp(name, "*") == 0 && files == 2, "apply star");
	check(pass_len == 6 && memcmp(pass, "secret", 6) == 0, "apply pass");
	const char *rmj = "APPLY admin\nPASS secret\nJOB remove hello\nFILES 0\n";
	check(parse_of(rmj, &op, user, name, &pass, &pass_len, &job, &files) == 0,
		"apply remove");
	check(job == KPAC_REQ_JOB_REMOVE && files == 0 && strcmp(name, "hello") == 0,
		"remove job");
	const char *two = "PLAN admin\nJOB install btop hello\nFILES 0\n";
	check(parse_of(two, &op, user, name, &pass, &pass_len, &job, &files) == 0,
		"two names");
	check(strcmp(name, "btop hello") == 0 && job == KPAC_REQ_JOB_INSTALL,
		"two name text");
	expect_parse("PLAN admin\nJOB install btop  hello\nFILES 0\n", 8,
		"double space");
	expect_parse("APPLY admin\nPASS secret\nJOB update a b\nFILES 0\n", 8,
		"update two names");
	expect_parse("APPLY admin\nPASS secret\nJOB install *\nFILES 0\n", 8,
		"install star");
	expect_parse("APPLY admin\nPASS secret\nJOB install hello\nFILES 65\n", 8,
		"files 65");
	expect_parse("APPLY admin\nPASS secret\nJOB install hello\nFILES 2x\n", 8,
		"files text");
	expect_parse("APPLY admin\nPASS secret\nNOTE install hello\nFILES 0\n", 8,
		"missing job");
	expect_parse("PLAN admin\nPASS secret\nJOB install hello\nFILES 0\n", 8,
		"plan password");
	expect_parse("PLAN admin\nJOB install hello\nFILES 0\nX", 8, "plan trailer");
	expect_parse("APPLY admin\nPASS secret\nJOB install hello\nFILES 0\nX", 8,
		"apply trailer");
	check(kpac_req_fd_status(KPAC_OP_PLAN, 4) == 0, "plan ignores fd count");
	check(kpac_req_fd_status(KPAC_OP_APPLY, 0) == 0, "apply ignores fd count");
	check(kpac_req_apply_fds(0, 0) == 0, "zero files");
	check(kpac_req_apply_fds(2, 2) == 0, "matching files");
	check(kpac_req_apply_fds(65, 65) == 8, "declared 65");
	check(kpac_req_apply_fds(2, 1) == 8, "fd count mismatch");

	char reply[160];
	check(kpac_reply_text(reply, sizeof(reply), 0) > 0, "reply 0");
	check(strcmp(reply, "kpac-activate: ok\n\x1eSTATUS 0\n") == 0, "ok text");
	check(kpac_reply_text(reply, sizeof(reply), 3) > 0, "reply 3");
	check(strcmp(reply, "kpac-activate: activate failed\n\x1eSTATUS 3\n") == 0,
		"format text");
	check(kpac_reply_text(reply, sizeof(reply), 11) > 0, "reply 11");
	check(strstr(reply, "signature required") != nullptr, "status 11 text");
	check(strstr(reply, "STATUS 11\n") != nullptr, "status 11 number");
	check(kpac_reply_text(reply, sizeof(reply), 12) > 0, "reply 12");
	check(strcmp(reply,
		"kpac-activate: requires only kanso_base\n\x1eSTATUS 12\n") == 0,
		"requires text");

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
	check(kpac_helper_signature_status(pkg, pub) == 11, "key id is empty");
	const char *trust = nullptr;
	check(kpac_sig_gate(1, 1, kpac_signature_verify(pkg, pub), &trust) == 0,
		"named key would accept");
	check(strcmp(trust, "verified") == 0, "named key trust");
	check(kpac_sig_gate(1, 1, kpac_signature_verify(pkg, bad), &trust) == 11,
		"named key rejects");
	kpac_close(pkg);
}

static int
pass_from(char *buf, int size, int rwflag, void *userdata)
{
	(void)rwflag;
	const char *pw = static_cast<const char *>(userdata);
	int n = (int)strlen(pw);
	if (n >= size)
		return -1;
	memcpy(buf, pw, (size_t)n);
	return n;
}

static void
write_pkg(const std::string &leaf, const std::string &meta_body)
{
	std::string stage = g_dir + "/stage-" + leaf;
	mkdir1(stage);
	mkdir1(stage + "/usr");
	mkdir1(stage + "/usr/bin");
	std::string bin = stage + "/usr/bin/" + leaf;
	write_text(bin, "tool\n");
	if (chmod(bin.c_str(), 0755) != 0)
		die("chmod");
	std::string meta = g_dir + "/" + leaf + ".meta";
	write_text(meta, meta_body);
	std::string out = g_dir + "/" + leaf + ".kpac";
	kpac_status st = kpac_create(stage.c_str(), meta.c_str(), out.c_str());
	if (st != KPAC_OK) {
		fprintf(stderr, "FAIL create %s: %d\n", leaf.c_str(), (int)st);
		exit(1);
	}
}

static void
test_sign_and_requires(void)
{
	std::string body =
		"name tool\n"
		"version 1\n"
		"architecture x86_64\n"
		"summary Tool\n"
		"provides tool = 1\n"
		"requires kanso_base >= 2026.4\n";
	write_pkg("signed", body);
	std::string out = g_dir + "/signed.kpac";

	EVP_PKEY_CTX *kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
	check(kctx != nullptr && EVP_PKEY_keygen_init(kctx) == 1, "keygen init");
	EVP_PKEY *pkey = nullptr;
	check(EVP_PKEY_keygen(kctx, &pkey) == 1, "keygen");
	EVP_PKEY_CTX_free(kctx);
	uint8_t seed[32];
	size_t seed_len = 32;
	check(EVP_PKEY_get_raw_private_key(pkey, seed, &seed_len) == 1
		&& seed_len == 32, "seed");
	check(kpac_sign(out.c_str(), seed) == KPAC_OK, "kpac_sign");
	check(kpac_sign(out.c_str(), seed) == KPAC_ERR_META, "second sign");

	std::vector<uint8_t> raw = read_bin(out);
	const char *key_id = "kanso-packages-2026";
	const size_t key_len = strlen(key_id);
	const size_t trailer = 12 + key_len + 64;
	check(raw.size() > trailer, "trailer fits");
	const uint8_t *sig = raw.data() + raw.size() - trailer;
	check(memcmp(sig, "KSIG", 4) == 0, "ksig");
	check(sig[8] == key_len && sig[9] == 0, "key id length");
	check(memcmp(sig + 12, key_id, key_len) == 0, "key id");

	kpac *pkg = nullptr;
	check(kpac_open(out.c_str(), &pkg) == KPAC_OK, "open signed lib");
	check(kpac_helper_requires_status(pkg) == 0, "base only");
	int fd = open(out.c_str(), O_RDONLY | O_CLOEXEC);
	check(fd >= 0, "open fd path");
	kpac *from_fd = nullptr;
	check(kpac_open_fd(fd, &from_fd) == KPAC_OK, "open fd");
	check(kpac_signature_present(from_fd) == 1, "fd signed");
	close(fd);
	kpac_close(from_fd);
	kpac_close(pkg);

	uint8_t pub[32];
	size_t pub_len = 32;
	check(EVP_PKEY_get_raw_public_key(pkey, pub, &pub_len) == 1, "pub");
	check(kpac_open(out.c_str(), &pkg) == KPAC_OK, "reopen named");
	check(kpac_helper_signature_status(pkg, pub) == 0, "named key id");
	kpac_close(pkg);
	std::string pem = g_dir + "/kanso-packages-2026.key";
	BIO *bio = BIO_new_file(pem.c_str(), "w");
	char pass[] = "test-pass";
	check(bio != nullptr && PEM_write_bio_PKCS8PrivateKey(bio, pkey,
		EVP_aes_256_cbc(), pass, (int)strlen(pass), nullptr, nullptr) == 1,
		"write pem");
	BIO_free(bio);
	uint8_t loaded[32];
	memset(loaded, 0, sizeof(loaded));
	check(kpac_load_ed25519_seed(pem.c_str(), pass_from, pass, loaded)
		== KPAC_OK, "load pem");
	check(memcmp(loaded, seed, 32) == 0, "pem seed");
	memset(loaded, 0x5a, sizeof(loaded));
	char badpass[] = "nope";
	check(kpac_load_ed25519_seed(pem.c_str(), pass_from, badpass, loaded)
		!= KPAC_OK, "wrong passphrase");
	check(loaded[0] == 0x5a, "seed unchanged");

	std::string plain = g_dir + "/plain.key";
	BIO *plain_bio = BIO_new_file(plain.c_str(), "w");
	check(plain_bio != nullptr && PEM_write_bio_PrivateKey(plain_bio, pkey,
		nullptr, nullptr, 0, nullptr, nullptr) == 1, "plain pem");
	BIO_free(plain_bio);
	check(kpac_load_ed25519_seed(plain.c_str(), nullptr, nullptr, loaded)
		== KPAC_OK, "plain load");
	check(memcmp(loaded, seed, 32) == 0, "plain seed");
	EVP_PKEY_free(pkey);
	explicit_bzero(seed, sizeof(seed));
	explicit_bzero(loaded, sizeof(loaded));

	std::string extra = body + "requires openssl = 3\n";
	write_pkg("extra", extra);
	check(kpac_open((g_dir + "/extra.kpac").c_str(), &pkg) == KPAC_OK,
		"open extra");
	check(kpac_helper_requires_status(pkg) == 12, "extra requires");
	kpac_close(pkg);

	std::string key_path = g_dir + "/thirty-two.pub";
	uint8_t key_bytes[32];
	memset(key_bytes, 0xab, sizeof(key_bytes));
	write_text(key_path, std::string(reinterpret_cast<char *>(key_bytes), 32));
	uint8_t got[32];
	memset(got, 0, sizeof(got));
	check(kpac_helper_read_key(key_path.c_str(), got) == 1, "32 byte key");
	check(memcmp(got, key_bytes, 32) == 0, "key bytes");
	check(kpac_helper_key_file(key_path.c_str(), got) == 1, "32 byte file");
	write_text(key_path, std::string(31, 'x'));
	memset(got, 0x11, sizeof(got));
	check(kpac_helper_read_key(key_path.c_str(), got) == 0, "31 byte key");
	check(got[0] == 0x11, "short key leaves out");
	check(kpac_helper_key_file(key_path.c_str(), got) == 11, "31 byte file");
	check(got[0] == 0x11, "bad file leaves out");
	write_text(key_path, std::string(33, 'y'));
	check(kpac_helper_read_key(key_path.c_str(), got) == 0, "33 byte key");
	check(kpac_helper_key_file(key_path.c_str(), got) == 11, "33 byte file");
	check(kpac_helper_key_file((g_dir + "/missing.pub").c_str(), got) == 11,
		"missing key file");
	check(kpac_helper_key_status() == 11, "image key absent");
}

static void
send_text_fd(int sock, const std::string &text, int file_fd)
{
	struct iovec iov;
	iov.iov_base = const_cast<char *>(text.data());
	iov.iov_len = text.size();
	union {
		char raw[CMSG_SPACE(sizeof(int))];
		struct cmsghdr align;
	} control;
	memset(&control, 0, sizeof(control));
	struct msghdr msg;
	memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	if (file_fd >= 0) {
		msg.msg_control = control.raw;
		msg.msg_controllen = sizeof(control.raw);
		struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
		cmsg->cmsg_level = SOL_SOCKET;
		cmsg->cmsg_type = SCM_RIGHTS;
		cmsg->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(cmsg), &file_fd, sizeof(file_fd));
	}
	ssize_t n = sendmsg(sock, &msg, 0);
	if (n != (ssize_t)text.size())
		die("sendmsg");
}

static void
send_many_fds(int sock, const std::string &text, const int *fds, int nfd)
{
	struct iovec iov;
	iov.iov_base = const_cast<char *>(text.data());
	iov.iov_len = text.size();
	size_t space = CMSG_SPACE(sizeof(int) * (size_t)nfd);
	std::vector<char> control(space);
	memset(control.data(), 0, control.size());
	struct msghdr msg;
	memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control.data();
	msg.msg_controllen = control.size();
	struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
	cmsg->cmsg_level = SOL_SOCKET;
	cmsg->cmsg_type = SCM_RIGHTS;
	cmsg->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)nfd);
	memcpy(CMSG_DATA(cmsg), fds, sizeof(int) * (size_t)nfd);
	ssize_t n = sendmsg(sock, &msg, 0);
	if (n != (ssize_t)text.size())
		die("sendmsg many");
}

static void
test_recv_fd(void)
{
	std::string path = g_dir + "/signed.kpac";
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
		die("socketpair");
	int file = open(path.c_str(), O_RDONLY | O_CLOEXEC);
	check(file >= 0, "package fd");
	send_text_fd(sv[1], "INSTALL admin\nPASS secret\n", file);
	close(file);
	char buf[256];
	size_t n = 0;
	int pkg_fds[KPAC_HELPER_MAX_FILES];
	for (int i = 0; i < KPAC_HELPER_MAX_FILES; i++)
		pkg_fds[i] = -1;
	int count = 0;
	check(kpac_req_recv(sv[0], buf, sizeof(buf), &n, pkg_fds,
		KPAC_HELPER_MAX_FILES, &count) == 0, "recv install");
	check(count == 1 && pkg_fds[0] >= 0, "one received fd");
	kpac *pkg = nullptr;
	check(kpac_open_fd(pkg_fds[0], &pkg) == KPAC_OK, "helper open fd");
	check(kpac_signature_present(pkg) == 1, "received file is signed");
	kpac_close(pkg);
	close(pkg_fds[0]);
	close(sv[0]);
	close(sv[1]);

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
		die("socketpair");
	send_text_fd(sv[1], "LIST\n", -1);
	n = 0;
	for (int i = 0; i < KPAC_HELPER_MAX_FILES; i++)
		pkg_fds[i] = -1;
	count = 0;
	check(kpac_req_recv(sv[0], buf, sizeof(buf), &n, pkg_fds,
		KPAC_HELPER_MAX_FILES, &count) == 0, "recv list");
	check(count == 0 && pkg_fds[0] < 0, "list brought no fd");
	check(n == 5 && memcmp(buf, "LIST\n", 5) == 0, "list bytes");
	close(sv[0]);
	close(sv[1]);

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
		die("socketpair");
	int many[65];
	for (int i = 0; i < 65; i++)
		many[i] = -1;
	for (int i = 0; i < 65; i++) {
		int p[2];
		if (pipe2(p, O_CLOEXEC) != 0)
			die("pipe2");
		many[i] = p[0];
		close(p[1]);
	}
	send_many_fds(sv[1], "LIST\n", many, 65);
	for (int i = 0; i < 65; i++)
		close(many[i]);
	close(sv[1]);
	n = 0;
	for (int i = 0; i < KPAC_HELPER_MAX_FILES; i++)
		pkg_fds[i] = -1;
	count = 0;
	check(kpac_req_recv(sv[0], buf, sizeof(buf), &n, pkg_fds,
		KPAC_HELPER_MAX_FILES, &count) == 8, "65 fds refused");
	close(sv[0]);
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
	test_sign_and_requires();
	test_recv_fd();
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
