#include "kpac.h"

#include <openssl/evp.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/stat.h>
#include <sys/xattr.h>

#include <string>
#include <vector>

static std::string g_dir;

static const char *kSig = "application/x-vnd.Kanso-StyledEdit";
static const char *kSigHex =
	"6170706c69636174696f6e2f782d766e642e4b616e736f2d5374796c656445646974";
static const char *kEmptySha =
	"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
static const char *kZeroSha =
	"0000000000000000000000000000000000000000000000000000000000000000";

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
		if (!g_dir.empty())
			fprintf(stderr, "dir %s\n", g_dir.c_str());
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
write_bytes(const std::string &path, const uint8_t *data, size_t n)
{
	FILE *f = fopen(path.c_str(), "wb");
	if (f == nullptr)
		die(path.c_str());
	if (n > 0 && fwrite(data, 1, n, f) != n)
		die("fwrite");
	if (fclose(f) != 0)
		die("fclose");
}

static void
write_text(const std::string &path, const std::string &text)
{
	write_bytes(path, reinterpret_cast<const uint8_t *>(text.data()),
		text.size());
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

static std::string
read_text(const std::string &path)
{
	std::vector<uint8_t> b = read_bin(path);
	return std::string(b.begin(), b.end());
}

static uint16_t
load_u16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t
load_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
		| ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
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
store_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xff);
	p[1] = (uint8_t)((v >> 8) & 0xff);
}

static void
store_u32(uint8_t *p, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		p[i] = (uint8_t)((v >> (8 * i)) & 0xff);
}

static void
store_u64(uint8_t *p, uint64_t v)
{
	for (int i = 0; i < 8; i++)
		p[i] = (uint8_t)((v >> (8 * i)) & 0xff);
}

static void
sha256(const uint8_t *data, size_t n, uint8_t out[32])
{
	if (data == nullptr)
		data = reinterpret_cast<const uint8_t *>("");
	EVP_MD_CTX *ctx = EVP_MD_CTX_new();
	if (ctx == nullptr)
		die("evp");
	if (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1
		|| EVP_DigestUpdate(ctx, data, n) != 1
		|| EVP_DigestFinal_ex(ctx, out, nullptr) != 1)
		die("digest");
	EVP_MD_CTX_free(ctx);
}

static std::string
hex_of(const uint8_t *p, size_t n)
{
	static const char *kHex = "0123456789abcdef";
	std::string s(n * 2, '0');
	for (size_t i = 0; i < n; i++) {
		s[i * 2] = kHex[p[i] >> 4];
		s[i * 2 + 1] = kHex[p[i] & 0xf];
	}
	return s;
}

static void
fix_hashes(std::vector<uint8_t> &f)
{
	if (f.size() < 176)
		die("header");
	uint32_t flags = load_u32(f.data() + 8);
	uint64_t sig = load_u64(f.data() + 88);
	uint64_t end = (flags & 1u) ? sig : (uint64_t)f.size();
	if (end < 176 || end > f.size())
		die("body range");
	uint8_t body[32];
	sha256(f.data() + 176, (size_t)(end - 176), body);
	memcpy(f.data() + 144, body, 32);
	uint8_t header[176];
	memcpy(header, f.data(), 176);
	memset(header + 112, 0, 64);
	uint8_t dig[32];
	sha256(header, 176, dig);
	memcpy(f.data() + 112, dig, 32);
}

static kpac_status
open_named(const char *name, const std::vector<uint8_t> &b, kpac **out)
{
	std::string path = g_dir + "/" + name;
	write_bytes(path, b.data(), b.size());
	return kpac_open(path.c_str(), out);
}

static void
expect_open(const char *name, const std::vector<uint8_t> &b, kpac_status want,
	const char *msg)
{
	kpac *pkg = nullptr;
	kpac_status st = open_named(name, b, &pkg);
	expect_st(st, want, msg);
	kpac_close(pkg);
}

static void
expect_verify(const char *name, std::vector<uint8_t> b, kpac_status want,
	const char *kind, const char *msg)
{
	kpac *pkg = nullptr;
	kpac_status st = open_named(name, b, &pkg);
	if (st != KPAC_OK) {
		fprintf(stderr, "FAIL %s: open %d\n", msg, (int)st);
		exit(1);
	}
	st = kpac_verify(pkg);
	if (st != want) {
		fprintf(stderr, "FAIL %s: verify %d want %d\n", msg, (int)st,
			(int)want);
		exit(1);
	}
	if (want == KPAC_ERR_CHECKSUM) {
		const char *got_kind = nullptr;
		const char *got_path = nullptr;
		expect_st(kpac_checksum_failure(pkg, &got_kind, &got_path), KPAC_OK,
			"checksum record");
		if (kind != nullptr && strcmp(got_kind, kind) != 0) {
			fprintf(stderr, "FAIL %s: kind %s want %s\n", msg, got_kind,
				kind);
			exit(1);
		}
	}
	kpac_close(pkg);
}

static std::string
capture_call(void (*fn)(const kpac *, FILE *), const kpac *pkg)
{
	std::string path = g_dir + "/capture.txt";
	FILE *f = fopen(path.c_str(), "wb");
	if (f == nullptr)
		die(path.c_str());
	fn(pkg, f);
	if (fclose(f) != 0)
		die("fclose");
	return read_text(path);
}

static std::string
mode4(unsigned mode)
{
	char buf[8];
	snprintf(buf, sizeof(buf), "%04o", mode & 0777u);
	return buf;
}

static unsigned
mode_of(const std::string &path)
{
	struct stat st;
	if (lstat(path.c_str(), &st) != 0)
		die(path.c_str());
	return (unsigned)(st.st_mode & 0777);
}

static void
must_chmod(const std::string &path, mode_t mode)
{
	if (chmod(path.c_str(), mode) != 0)
		die(path.c_str());
}

static std::string
styledit_meta(void)
{
	std::string s;
	s += "name stylededit\n";
	s += "version 1.0.0\n";
	s += "architecture x86_64\n";
	s += "summary StyledEdit\n";
	s += "provides stylededit = 1.0.0\n";
	s += "requires kanso_base >= 2026.4\n";
	s += "applet\tProductivity\tStyledEdit\t/usr/bin/StyledEdit\n";
	s += "attr\tusr/bin/StyledEdit\tBEOS:APP_SIG\t4d494d53\t";
	s += kSigHex;
	s += "\n";
	return s;
}

static void
test_styledit(void)
{
	uint8_t empty_dig[32];
	sha256(reinterpret_cast<const uint8_t *>(""), 0, empty_dig);
	check(hex_of(empty_dig, 32) == kEmptySha, "empty sha");
	check(hex_of(reinterpret_cast<const uint8_t *>(kSig), strlen(kSig)) == kSigHex,
		"sig hex");

	std::string stage = g_dir + "/stage";
	mkdir1(stage);
	const char *dirs[] = {
		"usr",
		"usr/bin",
		"usr/lib",
		"usr/lib/kanso",
		"usr/lib/kanso/apps",
		"usr/share",
		"usr/share/kanso",
		"usr/share/kanso/apps"
	};
	for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
		std::string p = stage + "/" + dirs[i];
		mkdir1(p);
		must_chmod(p, 0755);
	}
	std::string bin = stage + "/usr/bin/StyledEdit";
	write_text(bin, "stylededit\n");
	must_chmod(bin, 0755);
	std::string so = stage + "/usr/lib/kanso/apps/StyledEdit.so";
	write_text(so, "");
	must_chmod(so, 0644);
	std::string link = stage + "/usr/share/kanso/apps/StyledEdit";
	if (symlink("../../../bin/StyledEdit", link.c_str()) != 0)
		die("symlink");

	char xbuf[8];
	check(getxattr(bin.c_str(), "user.kanso.BEOS:APP_SIG", xbuf, sizeof(xbuf)) < 0,
		"stage xattr");

	unsigned dir_mode = mode_of(stage + "/usr");
	unsigned bin_mode = mode_of(bin);
	unsigned so_mode = mode_of(so);
	unsigned link_mode = mode_of(link);
	check(dir_mode == 0755, "dir mode");
	check(bin_mode == 0755, "bin mode");
	check(so_mode == 0644, "so mode");
	check(link_mode == 0777, "link mode");

	std::string meta = g_dir + "/styledit.meta";
	write_text(meta, styledit_meta());
	std::string out = g_dir + "/styledit.kpac";
	expect_st(kpac_create(stage.c_str(), meta.c_str(), out.c_str()), KPAC_OK,
		"create styledit");

	std::vector<uint8_t> bytes = read_bin(out);
	check(bytes.size() > 176, "archive size");
	check(memcmp(bytes.data(), "KPAC", 4) == 0, "magic");
	check(load_u16(bytes.data() + 4) == 1, "version");
	check(load_u16(bytes.data() + 6) == 176, "header size");
	check(load_u32(bytes.data() + 8) == 0, "flags");
	check(load_u16(bytes.data() + 104) == 1, "compression");
	check(load_u64(bytes.data() + 72) == 176, "identity offset");

	int sigs = 0;
	for (size_t i = 12; i + 12 <= bytes.size(); i++) {
		if (memcmp(bytes.data() + i, "BEOS:APP_SIG", 12) != 0)
			continue;
		sigs++;
		const uint8_t *pre = bytes.data() + i - 12;
		check(load_u16(pre) == 12, "attr name_len");
		check(load_u16(pre + 2) == 0, "attr reserved");
		check(pre[4] == 0x53 && pre[5] == 0x4d && pre[6] == 0x49
			&& pre[7] == 0x4d, "MIMS le");
		check(load_u32(pre + 8) == (uint32_t)strlen(kSig), "attr value_len");
	}
	check(sigs == 1, "one APP_SIG");

	uint8_t file_dig[32];
	const char *body = "stylededit\n";
	sha256(reinterpret_cast<const uint8_t *>(body), strlen(body), file_dig);
	std::string file_hex = hex_of(file_dig, 32);

	std::string members;
	const char *dir_paths[] = {
		"usr",
		"usr/bin",
		nullptr,
		"usr/lib",
		"usr/lib/kanso",
		"usr/lib/kanso/apps",
		nullptr,
		"usr/share",
		"usr/share/kanso",
		"usr/share/kanso/apps"
	};
	for (int i = 0; i < 10; i++) {
		if (i == 2) {
			members += "member\tfile\t" + mode4(bin_mode) + "\t11\t" + file_hex
				+ "\tusr/bin/StyledEdit\n";
		} else if (i == 6) {
			members += "member\tfile\t" + mode4(so_mode) + "\t0\t"
				+ std::string(kEmptySha)
				+ "\tusr/lib/kanso/apps/StyledEdit.so\n";
		} else {
			members += "member\tdir\t" + mode4(dir_mode) + "\t0\t"
				+ std::string(kZeroSha) + "\t" + dir_paths[i] + "\n";
		}
	}
	members += "member\tsymlink\t" + mode4(link_mode)
		+ "\t0\t-\tusr/share/kanso/apps/StyledEdit\t../../../bin/StyledEdit\n";

	std::string info;
	info += "kpac\t1\tstylededit\t1.0.0\tx86_64\tStyledEdit\n";
	info += "provides\tstylededit\t=\t1.0.0\n";
	info += "requires\tkanso_base\t>=\t2026.4\n";
	info += members;
	info += "attr\tusr/bin/StyledEdit\tBEOS:APP_SIG\t4d494d53\t";
	info += kSig;
	info += "\n";
	info += "applet\tProductivity\tStyledEdit\t/usr/bin/StyledEdit\n";
	info += "signature\tabsent\n";

	kpac *pkg = nullptr;
	expect_st(kpac_open(out.c_str(), &pkg), KPAC_OK, "open styledit");
	expect_st(kpac_verify(pkg), KPAC_OK, "verify styledit");
	check(kpac_signature_present(pkg) == 0, "no signature");
	std::string got = capture_call(kpac_write_info, pkg);
	if (got != info) {
		fprintf(stderr, "INFO GOT:\n%s\nINFO WANT:\n%s\n", got.c_str(),
			info.c_str());
		exit(1);
	}
	std::string list = capture_call(kpac_write_list, pkg);
	check(list == members, "list");
	std::string human = capture_call(kpac_write_info_human, pkg);
	check(human.find("stylededit") != std::string::npos, "human");
	std::string human_list = capture_call(kpac_write_list_human, pkg);
	check(human_list.find("usr/bin/StyledEdit") != std::string::npos,
		"human list");

	const kpac_identity *id = kpac_get_identity(pkg);
	check(id != nullptr, "identity");
	check(strcmp(id->name, "stylededit") == 0, "name");
	check(strcmp(id->version, "1.0.0") == 0, "version");
	check(strcmp(id->architecture, "x86_64") == 0, "arch");
	check(strcmp(id->summary, "StyledEdit") == 0, "summary");
	check(id->kind != nullptr && strcmp(id->kind, "app") == 0, "kind app");
	check(kpac_get_identity(nullptr) == nullptr, "null identity");

	check(kpac_member_count(pkg) == 11, "toc count");
	check(kpac_resolvable_count(pkg) == 2, "resolvables");
	check(kpac_applet_count(pkg) == 1, "applets");

	const char *paths[] = {
		"usr",
		"usr/bin",
		"usr/bin/StyledEdit",
		"usr/lib",
		"usr/lib/kanso",
		"usr/lib/kanso/apps",
		"usr/lib/kanso/apps/StyledEdit.so",
		"usr/share",
		"usr/share/kanso",
		"usr/share/kanso/apps",
		"usr/share/kanso/apps/StyledEdit"
	};
	uint8_t kinds[] = {1, 1, 2, 1, 1, 1, 2, 1, 1, 1, 3};
	for (uint32_t i = 0; i < 11; i++) {
		kpac_member m;
		expect_st(kpac_member_at(pkg, i, &m), KPAC_OK, "member");
		check(strcmp(m.path, paths[i]) == 0, "member path");
		check(m.kind == kinds[i], "member kind");
		if (m.kind == 2) {
			check(m.sha256 != nullptr, "file sha");
			if (i == 6)
				check(memcmp(m.sha256, empty_dig, 32) == 0, "empty dig");
			check(m.link_target == nullptr, "file link");
		} else {
			check(m.sha256 == nullptr, "nonfile sha");
		}
		if (m.kind == 3) {
			check(m.link_target != nullptr, "link text");
			check(strcmp(m.link_target, "../../../bin/StyledEdit") == 0,
				"link target");
			check(m.raw_size == 0, "link size");
		}
	}
	kpac_member sentinel;
	sentinel.path = "sentinel";
	expect_st(kpac_member_at(pkg, 11, &sentinel), KPAC_ERR_NOT_FOUND,
		"member range");
	check(strcmp(sentinel.path, "sentinel") == 0, "sentinel");
	expect_st(kpac_member_at(pkg, 0, nullptr), KPAC_ERR_USAGE, "null member");

	kpac_attr attr;
	expect_st(kpac_member_attr_at(pkg, 2, 0, &attr), KPAC_OK, "attr");
	check(strcmp(attr.name, "BEOS:APP_SIG") == 0, "attr name");
	check(attr.type_code == 0x4d494d53u, "attr type");
	check(attr.value_len == (uint32_t)strlen(kSig), "attr len");
	check(memcmp(attr.value, kSig, attr.value_len) == 0, "attr value");
	expect_st(kpac_member_attr_at(pkg, 2, 1, &attr), KPAC_ERR_NOT_FOUND,
		"attr range");

	kpac_resolvable r;
	expect_st(kpac_resolvable_at(pkg, 0, &r), KPAC_OK, "provides");
	check(r.kind == 1 && r.op == 1, "provides fields");
	check(strcmp(r.name, "stylededit") == 0, "provides name");
	check(strcmp(r.version, "1.0.0") == 0, "provides ver");
	expect_st(kpac_resolvable_at(pkg, 1, &r), KPAC_OK, "requires");
	check(r.kind == 2 && r.op == 2, "requires fields");
	check(strcmp(r.name, "kanso_base") == 0 && strcmp(r.version, "2026.4") == 0,
		"requires text");

	kpac_applet a;
	expect_st(kpac_applet_at(pkg, 0, &a), KPAC_OK, "applet");
	check(strcmp(a.section, "Productivity") == 0, "section");
	check(strcmp(a.menu_name, "StyledEdit") == 0, "menu");
	check(strcmp(a.exec_path, "/usr/bin/StyledEdit") == 0, "exec");

	std::string dest = g_dir + "/dest";
	mkdir1(dest);
	expect_st(kpac_extract_tree(pkg, dest.c_str()), KPAC_OK, "extract tree");
	std::string extracted = dest + "/usr/bin/StyledEdit";
	check(read_text(extracted) == "stylededit\n", "extracted bytes");
	check(mode_of(extracted) == 0755, "extracted mode");
	check(read_text(dest + "/usr/lib/kanso/apps/StyledEdit.so").empty(),
		"empty member");
	char lbuf[64];
	ssize_t ln = readlink((dest + "/usr/share/kanso/apps/StyledEdit").c_str(),
		lbuf, sizeof(lbuf));
	check(ln == (ssize_t)strlen("../../../bin/StyledEdit"), "readlink len");
	check(memcmp(lbuf, "../../../bin/StyledEdit", (size_t)ln) == 0, "readlink");
	char xout[80];
	ssize_t xn = getxattr(extracted.c_str(), "user.kanso.BEOS:APP_SIG", xout,
		sizeof(xout));
	check(xn == (ssize_t)(4 + strlen(kSig)), "xattr len");
	check(memcmp(xout, "\x53\x4d\x49\x4d", 4) == 0, "xattr type");
	check(memcmp(xout + 4, kSig, strlen(kSig)) == 0, "xattr value");

	std::string one = g_dir + "/one";
	expect_st(kpac_extract(pkg, "usr/bin/StyledEdit", one.c_str()), KPAC_OK,
		"extract member");
	check(read_text(one) == "stylededit\n", "member bytes");
	check(getxattr(one.c_str(), "user.kanso.BEOS:APP_SIG", xbuf, sizeof(xbuf)) < 0,
		"member has no xattr");
	write_text(one, "XXX");
	expect_st(kpac_extract(pkg, "usr/bin/StyledEdit", one.c_str()), KPAC_OK,
		"replace member");
	check(read_text(one) == "stylededit\n", "replaced");
	expect_st(kpac_extract(pkg, "usr", one.c_str()), KPAC_ERR_USAGE,
		"extract dir");
	expect_st(kpac_extract(pkg, "no/such", one.c_str()), KPAC_ERR_NOT_FOUND,
		"extract missing");
	std::string sl = g_dir + "/one-link";
	expect_st(kpac_extract(pkg, "usr/share/kanso/apps/StyledEdit", sl.c_str()),
		KPAC_OK, "extract symlink");
	ln = readlink(sl.c_str(), lbuf, sizeof(lbuf));
	check(ln == (ssize_t)strlen("../../../bin/StyledEdit"), "member link len");
	check(memcmp(lbuf, "../../../bin/StyledEdit", (size_t)ln) == 0,
		"member link");

	expect_st(kpac_extract_tree(pkg, (g_dir + "/missing-dest").c_str()),
		KPAC_ERR_IO, "missing dest");
	std::string notdir = g_dir + "/not-a-dir";
	write_text(notdir, "x");
	expect_st(kpac_extract_tree(pkg, notdir.c_str()), KPAC_ERR_IO, "dest file");

	std::string outside = g_dir + "/outside";
	mkdir1(outside);
	std::string dest2 = g_dir + "/dest-link";
	mkdir1(dest2);
	if (symlink(outside.c_str(), (dest2 + "/usr").c_str()) != 0)
		die("usr symlink");
	expect_st(kpac_extract_tree(pkg, dest2.c_str()), KPAC_ERR_IO, "nofollow");
	check(access((outside + "/bin").c_str(), F_OK) != 0, "did not follow");

	kpac_close(pkg);

	std::string renamed = g_dir + "/stylededit-1.0.0-x86_64.kpac";
	if (rename(out.c_str(), renamed.c_str()) != 0)
		die("rename");
	expect_st(kpac_open(renamed.c_str(), &pkg), KPAC_OK, "reopen");
	std::string again = capture_call(kpac_write_info, pkg);
	check(again == info, "info after rename");
	check(again.compare(0, strlen("kpac\t1\tstylededit\t1.0.0\tx86_64\tStyledEdit\n"),
		"kpac\t1\tstylededit\t1.0.0\tx86_64\tStyledEdit\n") == 0,
		"identity line");
	kpac_close(pkg);

	write_bytes("/tmp/kpac-pr2-styledit.kpac", bytes.data(), bytes.size());

	std::vector<uint8_t> bad = bytes;
	bad[144] ^= 0x01;
	kpac *bad_pkg = nullptr;
	expect_st(open_named("bad-body.kpac", bad, &bad_pkg), KPAC_OK, "open bad body");
	std::string bad_info = capture_call(kpac_write_info, bad_pkg);
	check(bad_info.compare(0, 42, "kpac\t1\tstylededit\t1.0.0\tx86_64\tStyledEdit\n")
		== 0, "info ignores body digest");
	expect_st(kpac_verify(bad_pkg), KPAC_ERR_CHECKSUM, "bad body");
	const char *kind = nullptr;
	const char *which = nullptr;
	expect_st(kpac_checksum_failure(bad_pkg, &kind, &which), KPAC_OK, "body kind");
	check(strcmp(kind, "body") == 0 && strcmp(which, "body") == 0, "body names");
	std::string no_out = g_dir + "/no-write";
	expect_st(kpac_extract(bad_pkg, "usr/bin/StyledEdit", no_out.c_str()),
		KPAC_ERR_CHECKSUM, "extract checksum");
	check(access(no_out.c_str(), F_OK) != 0, "checksum wrote nothing");
	expect_st(kpac_extract(bad_pkg, "missing", no_out.c_str()), KPAC_ERR_NOT_FOUND,
		"missing before checksum");
	expect_st(kpac_extract(bad_pkg, "usr", no_out.c_str()), KPAC_ERR_USAGE,
		"dir before checksum");
	kpac_close(bad_pkg);

	bad = bytes;
	bad[112] ^= 0x01;
	expect_verify("bad-header.kpac", bad, KPAC_ERR_CHECKSUM, "header",
		"bad header");
}

static std::string
simple_meta(void)
{
	std::string s;
	s += "name aa\n";
	s += "version 1.0.0\n";
	s += "architecture x86_64\n";
	s += "summary Aa\n";
	s += "provides aa = 1.0.0\n";
	s += "requires kanso_base >= 2026.4\n";
	return s;
}

static std::vector<uint8_t>
make_simple(void)
{
	std::string stage = g_dir + "/simple-stage";
	mkdir1(stage);
	write_text(stage + "/aa", "hi\n");
	must_chmod(stage + "/aa", 0644);
	if (symlink("/aa", (stage + "/link").c_str()) != 0)
		die("simple symlink");
	std::string meta = g_dir + "/simple.meta";
	write_text(meta, simple_meta());
	std::string out = g_dir + "/simple.kpac";
	expect_st(kpac_create(stage.c_str(), meta.c_str(), out.c_str()), KPAC_OK,
		"create simple");
	kpac *pkg = nullptr;
	expect_st(kpac_open(out.c_str(), &pkg), KPAC_OK, "open simple");
	expect_st(kpac_verify(pkg), KPAC_OK, "verify simple");
	check(kpac_member_count(pkg) == 2, "simple count");
	kpac_member m;
	expect_st(kpac_member_at(pkg, 0, &m), KPAC_OK, "aa");
	check(m.kind == 2 && strcmp(m.path, "aa") == 0, "aa path");
	expect_st(kpac_member_at(pkg, 1, &m), KPAC_OK, "link");
	check(m.kind == 3 && strcmp(m.path, "link") == 0, "link path");
	check(strcmp(m.link_target, "/aa") == 0, "stored absolute target");
	std::string dest = g_dir + "/simple-dest";
	mkdir1(dest);
	expect_st(kpac_extract_tree(pkg, dest.c_str()), KPAC_OK, "simple extract");
	kpac_close(pkg);
	return read_bin(out);
}

static void
test_symlink_attr(void)
{
	std::string stage = g_dir + "/sattr-stage";
	mkdir1(stage);
	write_text(stage + "/aa", "hi\n");
	if (symlink("aa", (stage + "/link").c_str()) != 0)
		die("sattr symlink");
	std::string meta = g_dir + "/sattr.meta";
	std::string text;
	text += "name aa\nversion 1.0.0\narchitecture x86_64\nsummary Aa\n";
	text += "provides aa = 1.0.0\nrequires kanso_base >= 2026.4\n";
	text += "attr\tlink\tBEOS:APP_FLAGS\t00000001\t01\n";
	write_text(meta, text);
	std::string out = g_dir + "/sattr.kpac";
	expect_st(kpac_create(stage.c_str(), meta.c_str(), out.c_str()), KPAC_OK,
		"create symlink attr");
	kpac *pkg = nullptr;
	expect_st(kpac_open(out.c_str(), &pkg), KPAC_OK, "open symlink attr");
	std::string dest = g_dir + "/sattr-dest";
	mkdir1(dest);
	/* user.* xattrs on symlinks are EPERM. Do not skip the attribute. */
	expect_st(kpac_extract_tree(pkg, dest.c_str()), KPAC_ERR_IO,
		"symlink xattr rejected");
	check(read_text(dest + "/aa") == "hi\n", "file kept");
	kpac_close(pkg);
}

static uint64_t
entry0(const std::vector<uint8_t> &b)
{
	uint64_t off = load_u64(b.data() + 16);
	check(off + 72 <= b.size(), "toc");
	check(load_u16(b.data() + off) == 2, "path len");
	check(b[off + 70] == 'a' && b[off + 71] == 'a', "path aa");
	return off;
}

static void
test_mutations(const std::vector<uint8_t> &orig)
{
	std::vector<uint8_t> b = orig;
	uint64_t off = entry0(b);
	b[off + 70] = '.';
	b[off + 71] = '.';
	fix_hashes(b);
	expect_open("dotdot.kpac", b, KPAC_ERR_FORMAT, ".. path");

	b = orig;
	off = entry0(b);
	uint32_t mode = load_u32(b.data() + off + 4);
	store_u32(b.data() + off + 4, mode | 04000u);
	fix_hashes(b);
	expect_open("setuid.kpac", b, KPAC_ERR_FORMAT, "setuid mode");

	b = orig;
	uint64_t res = load_u64(b.data() + 40);
	check(res + 8 <= b.size(), "resolvable");
	check(b[res] == 1, "provides kind");
	check(load_u16(b.data() + res + 6) == 0, "reserved was 0");
	store_u16(b.data() + res + 6, 1);
	fix_hashes(b);
	expect_open("reserved.kpac", b, KPAC_ERR_FORMAT, "reserved u16");

	b = orig;
	off = entry0(b);
	uint64_t raw = load_u64(b.data() + off + 8);
	check(raw > 1, "raw");
	store_u64(b.data() + off + 8, raw - 1);
	fix_hashes(b);
	expect_verify("raw-size.kpac", b, KPAC_ERR_FORMAT, nullptr,
		"zstd content size");

	b = orig;
	off = entry0(b);
	uint64_t psz = load_u64(b.data() + off + 24);
	store_u64(b.data() + off + 24, psz + 1);
	uint64_t total = load_u64(b.data() + 96);
	store_u64(b.data() + 96, total + 1);
	b.push_back(0x5a);
	fix_hashes(b);
	expect_verify("trail.kpac", b, KPAC_ERR_FORMAT, nullptr, "trailing byte");

	b = orig;
	b[0] = 'X';
	expect_open("magic.kpac", b, KPAC_ERR_FORMAT, "bad magic");

	b = orig;
	store_u16(b.data() + 4, 2);
	expect_open("ver.kpac", b, KPAC_ERR_FORMAT, "version 2");

	b = orig;
	store_u32(b.data() + 8, 2);
	expect_open("flag.kpac", b, KPAC_ERR_FORMAT, "unknown flag");

	b = orig;
	off = entry0(b);
	uint64_t po = load_u64(b.data() + off + 16);
	psz = load_u64(b.data() + off + 24);
	check(psz > 0 && po + psz <= b.size(), "payload span");
	b[(size_t)(po + psz - 1)] ^= 0xff;
	fix_hashes(b);
	expect_verify("zsum.kpac", b, KPAC_ERR_CHECKSUM, "zstd", "zstd checksum");

	b = orig;
	uint64_t old = b.size();
	store_u32(b.data() + 8, 1);
	store_u64(b.data() + 88, old);
	const char ksig[4] = {'K', 'S', 'I', 'G'};
	b.insert(b.end(), ksig, ksig + 4);
	size_t at = b.size();
	b.resize(b.size() + 8 + 64, 0);
	store_u16(b.data() + at, 1);
	store_u16(b.data() + at + 2, 1);
	store_u16(b.data() + at + 4, 0);
	store_u16(b.data() + at + 6, 64);
	fix_hashes(b);
	kpac *pkg = nullptr;
	expect_st(open_named("signed.kpac", b, &pkg), KPAC_OK, "open signed");
	check(kpac_signature_present(pkg) == 1, "signature present");
	expect_st(kpac_verify(pkg), KPAC_OK, "verify ignores ed25519");
	std::string info = capture_call(kpac_write_info, pkg);
	check(info.find("signature\tpresent\n") != std::string::npos, "present line");
	kpac_close(pkg);

	std::vector<uint8_t> tiny(4, 'K');
	memcpy(tiny.data(), "KPAC", 4);
	expect_open("short.kpac", tiny, KPAC_ERR_IO, "short");
	std::vector<uint8_t> trunc(20, 0);
	memcpy(trunc.data(), "KPAC", 4);
	store_u16(trunc.data() + 4, 1);
	expect_open("trunc.kpac", trunc, KPAC_ERR_IO, "truncated header");
	std::vector<uint8_t> junk(16, 'Z');
	expect_open("junk.kpac", junk, KPAC_ERR_FORMAT, "junk magic");
}

static void
test_create_rejects(void)
{
	std::string stage = g_dir + "/rej-stage";
	mkdir1(stage);
	write_text(stage + "/aa", "hi\n");
	must_chmod(stage + "/aa", 04755);
	std::string meta = g_dir + "/rej.meta";
	std::string text;
	text += "name aa\nversion 1.0.0\narchitecture x86_64\nsummary Aa\n";
	text += "provides aa = 1.0.0\nrequires kanso_base >= 2026.4\n";
	write_text(meta, text);
	std::string out = g_dir + "/rej.kpac";
	expect_st(kpac_create(stage.c_str(), meta.c_str(), out.c_str()),
		KPAC_ERR_FORMAT, "create setuid");
	check(access(out.c_str(), F_OK) != 0, "setuid wrote nothing");

	std::string estage = g_dir + "/esc-stage";
	mkdir1(estage);
	if (symlink("/etc/passwd", (estage + "/escape").c_str()) != 0)
		die("escape");
	std::string emeta = g_dir + "/esc.meta";
	std::string et;
	et += "name escape\nversion 1.0.0\narchitecture x86_64\nsummary E\n";
	et += "provides escape = 1.0.0\nrequires kanso_base >= 2026.4\n";
	write_text(emeta, et);
	expect_st(kpac_create(estage.c_str(), emeta.c_str(), out.c_str()),
		KPAC_ERR_FORMAT, "escaping symlink");

	std::string empty = g_dir + "/empty-stage";
	mkdir1(empty);
	std::string em = g_dir + "/empty.meta";
	write_text(em, text);
	std::string eout = g_dir + "/empty.kpac";
	must_chmod(stage + "/aa", 0644);
	expect_st(kpac_create(empty.c_str(), em.c_str(), eout.c_str()), KPAC_OK,
		"empty stage");
	kpac *pkg = nullptr;
	expect_st(kpac_open(eout.c_str(), &pkg), KPAC_OK, "open empty");
	check(kpac_member_count(pkg) == 0, "no members");
	expect_st(kpac_verify(pkg), KPAC_OK, "verify empty");
	kpac_close(pkg);

	std::string dir_out = g_dir + "/out-dir";
	mkdir1(dir_out);
	expect_st(kpac_create(empty.c_str(), em.c_str(), dir_out.c_str()),
		KPAC_ERR_IO, "output is directory");
	expect_st(kpac_create(nullptr, em.c_str(), eout.c_str()), KPAC_ERR_USAGE,
		"null create");
}

static void
test_meta(void)
{
	std::string stage = g_dir + "/meta-stage";
	mkdir1(stage);
	std::string meta = g_dir + "/bad.meta";
	std::string out = g_dir + "/bad.kpac";

	write_text(meta,
		"name system\nversion 1.0.0\narchitecture x86_64\nsummary S\n"
		"provides system = 1.0.0\nrequires kanso_base >= 2026.4\n");
	expect_st(kpac_create(stage.c_str(), meta.c_str(), out.c_str()),
		KPAC_ERR_META, "name system");

	write_text(meta,
		"name kanso_base\nversion 1.0.0\narchitecture x86_64\nsummary S\n"
		"provides kanso_base = 1.0.0\nrequires kanso_base >= 2026.4\n");
	expect_st(kpac_create(stage.c_str(), meta.c_str(), out.c_str()),
		KPAC_ERR_META, "name kanso_base");

	write_text(meta,
		"name aa\nversion 1.0.0\narchitecture x86_64\nsummary S\n"
		"provides aa = 1.0.0\nprovides kanso_base = 1.0.0\n"
		"requires kanso_base >= 2026.4\n");
	expect_st(kpac_create(stage.c_str(), meta.c_str(), out.c_str()),
		KPAC_ERR_META, "provides kanso_base");

	write_text(meta,
		"name aa\nversion 1.0.0\narchitecture x86_64\nsummary S\n"
		"provides aa = 1.0.0\n");
	expect_st(kpac_create(stage.c_str(), meta.c_str(), out.c_str()),
		KPAC_ERR_META, "missing requires");

	write_text(meta,
		"name aa\nversion 1.0.0\narchitecture x86_64\nsummary S\n"
		"provides aa = 1.0.0\nrequires kanso_base >= 2026.4");
	expect_st(kpac_create(stage.c_str(), meta.c_str(), out.c_str()),
		KPAC_ERR_META, "no trailing newline");

	write_text(meta,
		" name aa\nversion 1.0.0\narchitecture x86_64\nsummary S\n"
		"provides aa = 1.0.0\nrequires kanso_base >= 2026.4\n");
	expect_st(kpac_create(stage.c_str(), meta.c_str(), out.c_str()),
		KPAC_ERR_META, "leading space");

	write_text(meta,
		"name aa\nversion 1.0.0\narchitecture x86_64\nsummary S\n"
		"provides aa = 1.0.0\nrequires kanso_base >= 2026.4\n"
		"attr\tno/such\tBEOS:APP_SIG\t4d494d53\t61\n");
	expect_st(kpac_create(stage.c_str(), meta.c_str(), out.c_str()),
		KPAC_ERR_META, "attr path");

	write_text(meta,
		"name aa\nversion 1.0.0\narchitecture x86_64\nsummary S\n"
		"provides aa = 1.0.0\nrequires kanso_base >= 2026.4\n"
		"applet\tNotASection\tX\t/usr/bin/aa\n");
	expect_st(kpac_create(stage.c_str(), meta.c_str(), out.c_str()),
		KPAC_ERR_META, "bad section");

	std::string big = g_dir + "/big.meta";
	int fd = open(big.c_str(), O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		die(big.c_str());
	if (ftruncate(fd, 17 * 1024 * 1024) != 0)
		die("ftruncate");
	if (close(fd) != 0)
		die("close");
	expect_st(kpac_create(stage.c_str(), big.c_str(), out.c_str()),
		KPAC_ERR_META, "meta above 16MiB");

	fd = open(big.c_str(), O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		die(big.c_str());
	if (ftruncate(fd, (off_t)1280 * 1024 * 1024 + 1) != 0)
		die("ftruncate cap");
	if (close(fd) != 0)
		die("close");
	expect_st(kpac_create(stage.c_str(), big.c_str(), out.c_str()),
		KPAC_ERR_META, "meta above container");

	std::string cli_stage = g_dir + "/cli-stage";
	mkdir1(cli_stage);
	mkdir1(cli_stage + "/usr");
	mkdir1(cli_stage + "/usr/bin");
	write_text(cli_stage + "/usr/bin/clitool", "#!/bin/sh\necho hi\n");
	must_chmod(cli_stage + "/usr/bin/clitool", 0755);
	std::string cli_meta = g_dir + "/cli.meta";
	std::string cli_text;
	cli_text += "name clitool\nversion 1.0.0\narchitecture x86_64\n";
	cli_text += "summary A command\nprovides clitool = 1.0.0\n";
	cli_text += "requires kanso_base >= 2026.4\nkind cli\nnet no\n";
	write_text(cli_meta, cli_text);
	std::string cli_out = g_dir + "/cli.kpac";
	expect_st(kpac_create(cli_stage.c_str(), cli_meta.c_str(), cli_out.c_str()),
		KPAC_OK, "create cli");
	kpac *cli = nullptr;
	expect_st(kpac_open(cli_out.c_str(), &cli), KPAC_OK, "open cli");
	const kpac_identity *cid = kpac_get_identity(cli);
	check(cid != nullptr && cid->kind != nullptr && strcmp(cid->kind, "cli") == 0,
		"identity cli");
	std::string cinfo = capture_call(kpac_write_info, cli);
	check(cinfo.find("kind\tcli\n") != std::string::npos, "info kind");
	check(cinfo.find("applet\t") == std::string::npos, "cli has no applet");
	check(cinfo.find("signature\tabsent\n") != std::string::npos, "cli unsigned");
	std::string chuman = capture_call(kpac_write_info_human, cli);
	check(chuman.find("Kind: cli\n") != std::string::npos, "human kind");
	check(chuman.find("Network: no\n") != std::string::npos, "human net");
	kpac_close(cli);

	write_text(cli_meta,
		"name clitool\nversion 1.0.0\narchitecture x86_64\nsummary A command\n"
		"provides clitool = 1.0.0\nrequires kanso_base >= 2026.4\n"
		"kind cli\napplet\tProductivity\tclitool\t/usr/bin/clitool\n");
	expect_st(kpac_create(cli_stage.c_str(), cli_meta.c_str(), cli_out.c_str()),
		KPAC_ERR_META, "cli applet");

	write_text(cli_meta,
		"name clitool\nversion 1.0.0\narchitecture x86_64\nsummary A command\n"
		"provides clitool = 1.0.0\nrequires kanso_base >= 2026.4\n"
		"kind gadget\n");
	expect_st(kpac_create(cli_stage.c_str(), cli_meta.c_str(), cli_out.c_str()),
		KPAC_ERR_META, "kind gadget");

	std::string bare = g_dir + "/cli-bare";
	mkdir1(bare);
	write_text(cli_meta,
		"name clitool\nversion 1.0.0\narchitecture x86_64\nsummary A command\n"
		"provides clitool = 1.0.0\nrequires kanso_base >= 2026.4\n"
		"kind cli\n");
	expect_st(kpac_create(bare.c_str(), cli_meta.c_str(), cli_out.c_str()),
		KPAC_ERR_META, "cli without a command");

	write_text(cli_meta,
		"name a/b\nversion 1.0.0\narchitecture x86_64\nsummary A command\n"
		"provides a/b = 1.0.0\nrequires kanso_base >= 2026.4\nkind cli\n");
	expect_st(kpac_create(cli_stage.c_str(), cli_meta.c_str(), cli_out.c_str()),
		KPAC_ERR_META, "cli name slash");
}

static void
test_lib(void)
{
	std::string stage = g_dir + "/lib-stage";
	mkdir1(stage);
	mkdir1(stage + "/usr");
	mkdir1(stage + "/usr/lib");
	mkdir1(stage + "/usr/lib/kanso");
	mkdir1(stage + "/usr/lib/kanso/lib");
	mkdir1(stage + "/usr/lib/kanso/lib/qt6-base");
	mkdir1(stage + "/usr/lib/kanso/lib/qt6-base/lib");
	write_text(stage + "/usr/lib/kanso/lib/qt6-base/lib/libQt6Core.so.6", "qt\n");
	must_chmod(stage + "/usr/lib/kanso/lib/qt6-base/lib/libQt6Core.so.6", 0755);
	std::string meta = g_dir + "/lib.meta";
	std::string text;
	text += "name qt6-base\nversion 6.8.0\narchitecture x86_64\n";
	text += "summary Qt 6 base\nprovides qt6-base = 6.8.0\n";
	text += "requires kanso_base >= 2026.4\nkind lib\n";
	write_text(meta, text);
	std::string out = g_dir + "/lib.kpac";
	expect_st(kpac_create(stage.c_str(), meta.c_str(), out.c_str()), KPAC_OK,
		"create lib");
	kpac *pkg = nullptr;
	expect_st(kpac_open(out.c_str(), &pkg), KPAC_OK, "open lib");
	const kpac_identity *id = kpac_get_identity(pkg);
	check(id != nullptr && id->kind != nullptr && strcmp(id->kind, "lib") == 0,
		"identity lib");
	std::string info = capture_call(kpac_write_info, pkg);
	check(info.find("kind\tlib\n") != std::string::npos, "info kind lib");
	std::string human = capture_call(kpac_write_info_human, pkg);
	check(human.find("Kind: lib\n") != std::string::npos, "human kind lib");
	kpac_close(pkg);

	write_text(meta,
		"name qt6-base\nversion 6.8.0\narchitecture x86_64\nsummary Qt 6 base\n"
		"provides qt6-base = 6.8.0\nrequires kanso_base >= 2026.4\n"
		"kind lib\napplet\tProductivity\tQt\t/usr/bin/qt\n");
	expect_st(kpac_create(stage.c_str(), meta.c_str(), out.c_str()),
		KPAC_ERR_META, "lib applet");

	std::string stray = g_dir + "/lib-stray";
	mkdir1(stray);
	mkdir1(stray + "/usr");
	mkdir1(stray + "/usr/bin");
	write_text(stray + "/usr/bin/qt6-base", "no\n");
	must_chmod(stray + "/usr/bin/qt6-base", 0755);
	write_text(meta,
		"name qt6-base\nversion 6.8.0\narchitecture x86_64\nsummary Qt 6 base\n"
		"provides qt6-base = 6.8.0\nrequires kanso_base >= 2026.4\nkind lib\n");
	expect_st(kpac_create(stray.c_str(), meta.c_str(), out.c_str()),
		KPAC_ERR_META, "lib outside its folder");

	std::string app = g_dir + "/lib-app";
	mkdir1(app);
	mkdir1(app + "/usr");
	mkdir1(app + "/usr/lib");
	mkdir1(app + "/usr/lib/kanso");
	mkdir1(app + "/usr/lib/kanso/lib");
	mkdir1(app + "/usr/lib/kanso/lib/qt6-base");
	write_text(app + "/usr/lib/kanso/lib/qt6-base/stolen.so", "no\n");
	must_chmod(app + "/usr/lib/kanso/lib/qt6-base/stolen.so", 0644);
	write_text(meta,
		"name stolen\nversion 1.0.0\narchitecture x86_64\nsummary Stolen\n"
		"provides stolen = 1.0.0\nrequires kanso_base >= 2026.4\n");
	expect_st(kpac_create(app.c_str(), meta.c_str(), out.c_str()),
		KPAC_ERR_META, "app in the lib folder");

	write_text(meta,
		"name a/b\nversion 6.8.0\narchitecture x86_64\nsummary Qt 6 base\n"
		"provides a/b = 6.8.0\nrequires kanso_base >= 2026.4\nkind lib\n");
	expect_st(kpac_create(stage.c_str(), meta.c_str(), out.c_str()),
		KPAC_ERR_META, "lib name slash");
}

static void
append_u16(std::vector<uint8_t> &o, uint16_t v)
{
	o.push_back((uint8_t)(v & 0xff));
	o.push_back((uint8_t)(v >> 8));
}

static void
append_u32(std::vector<uint8_t> &o, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		o.push_back((uint8_t)((v >> (8 * i)) & 0xff));
}

static uint32_t
rsrc_checksum(const uint8_t *data, size_t size)
{
	uint32_t sum = 0;
	size_t i = 0;
	while (i < size) {
		uint32_t word = 0;
		size_t n = size - i;
		if (n > 4)
			n = 4;
		for (size_t b = 0; b < n; b++)
			word = (word << 8) | data[i + b];
		sum += word;
		i += n;
	}
	return sum;
}

static void
append_block(std::vector<uint8_t> &o, uint32_t type, int32_t id, int32_t index,
	const char *name)
{
	append_u32(o, type);
	append_u32(o, (uint32_t)id);
	append_u32(o, (uint32_t)index);
	size_t n = strlen(name) + 1;
	append_u16(o, (uint16_t)n);
	o.insert(o.end(), name, name + n);
	append_u32(o, 0xffffffffu);
	append_u32(o, 0xffffffffu);
}

static std::vector<uint8_t>
build_rsrc(bool prefix)
{
	const uint32_t count = 3;
	uint32_t index_size = ((132u + 12u * count + 0x5ffu) / 0x600u) * 0x600u;
	uint32_t admin = 0x44u + index_size;
	std::vector<uint8_t> sig(kSig, kSig + strlen(kSig));
	sig.push_back(0);
	std::vector<uint8_t> icon;
	icon.push_back(0x01);
	icon.push_back(0x00);
	std::vector<uint8_t> type;
	type.push_back('f');
	type.push_back('o');
	type.push_back('o');

	std::vector<uint8_t> info;
	append_block(info, 0x4d494d53u, 1, 1, "BEOS:APP_SIG");
	append_block(info, 0x5649434eu, 2, 2, "BEOS:ICON");
	append_block(info, 0x45505954u, 3, 3, "BEOS:TYPE");
	uint32_t sum = rsrc_checksum(info.data(), info.size());
	append_u32(info, sum);
	append_u32(info, 0);

	uint32_t data0 = admin;
	uint32_t data1 = data0 + (uint32_t)sig.size();
	uint32_t data2 = data1 + (uint32_t)icon.size();
	uint32_t info_off = data2 + (uint32_t)type.size();

	std::vector<uint8_t> c(admin, 0);
	c.insert(c.end(), sig.begin(), sig.end());
	c.insert(c.end(), icon.begin(), icon.end());
	c.insert(c.end(), type.begin(), type.end());
	c.insert(c.end(), info.begin(), info.end());

	store_u32(c.data() + 0, 0x444f1000u);
	store_u32(c.data() + 4, count);
	store_u32(c.data() + 8, 0x44u);
	store_u32(c.data() + 12, admin);
	store_u32(c.data() + 0x44, 0x44u);
	store_u32(c.data() + 0x48, index_size);
	store_u32(c.data() + 0x50, admin);
	store_u32(c.data() + 0x54, 0x168u);
	store_u32(c.data() + 0x44 + 120, info_off);
	store_u32(c.data() + 0x44 + 124, (uint32_t)info.size());
	store_u32(c.data() + 200, data0);
	store_u32(c.data() + 204, (uint32_t)sig.size());
	store_u32(c.data() + 212, data1);
	store_u32(c.data() + 216, (uint32_t)icon.size());
	store_u32(c.data() + 224, data2);
	store_u32(c.data() + 228, (uint32_t)type.size());

	if (!prefix)
		return c;
	std::vector<uint8_t> file;
	file.push_back(0x52);
	file.push_back(0x53);
	file.push_back(0);
	file.push_back(0);
	file.insert(file.end(), c.begin(), c.end());
	return file;
}

static std::string
run_rsrc(const std::vector<uint8_t> &file, const char *member, kpac_status *st)
{
	std::string path = g_dir + "/t.rsrc";
	write_bytes(path, file.data(), file.size());
	std::string out = g_dir + "/rsrc.out";
	FILE *f = fopen(out.c_str(), "wb");
	if (f == nullptr)
		die(out.c_str());
	*st = kpac_rsrc_attrs(path.c_str(), member, f);
	if (fclose(f) != 0)
		die("fclose");
	return read_text(out);
}

static void
test_rsrc(void)
{
	std::string want;
	want += "attr\tusr/bin/StyledEdit\tBEOS:APP_SIG\t4d494d53\t";
	want += kSigHex;
	want += "\n";
	want += "attr\tusr/bin/StyledEdit\tBEOS:ICON\t5649434e\t0100\n";

	kpac_status st = KPAC_OK;
	std::string got = run_rsrc(build_rsrc(true), "usr/bin/StyledEdit", &st);
	expect_st(st, KPAC_OK, "rsrc");
	check(got == want, "rsrc lines");
	check(got.find("BEOS:TYPE") == std::string::npos, "type omitted");

	got = run_rsrc(build_rsrc(false), "usr/bin/StyledEdit", &st);
	expect_st(st, KPAC_OK, "bare container");
	check(got == want, "bare lines");

	FILE *devnull = fopen("/dev/null", "wb");
	check(devnull != nullptr, "devnull");
	expect_st(kpac_rsrc_attrs("/no/such", "..", devnull), KPAC_ERR_USAGE,
		"rsrc member");
	expect_st(kpac_rsrc_attrs(nullptr, "aa", devnull), KPAC_ERR_USAGE,
		"rsrc null");
	fclose(devnull);

	std::vector<uint8_t> swapped;
	swapped.push_back(0x44);
	swapped.push_back(0x4f);
	swapped.push_back(0x10);
	swapped.push_back(0x00);
	got = run_rsrc(swapped, "usr/bin/StyledEdit", &st);
	expect_st(st, KPAC_ERR_FORMAT, "swapped magic");

	std::vector<uint8_t> tiny(3, 0);
	got = run_rsrc(tiny, "a", &st);
	expect_st(st, KPAC_ERR_FORMAT, "short rsrc");
}

int
main(void)
{
	umask(022);
	char tmpl[] = "/tmp/kpac-test-XXXXXX";
	if (mkdtemp(tmpl) == nullptr)
		die("mkdtemp");
	g_dir = tmpl;

	check(kpac_open(nullptr, nullptr) == KPAC_ERR_USAGE, "open usage");
	kpac *pkg = nullptr;
	check(kpac_open((g_dir + "/missing").c_str(), &pkg) == KPAC_ERR_IO,
		"missing open");
	check(pkg == nullptr, "out cleared");

	test_styledit();
	std::vector<uint8_t> simple = make_simple();
	test_mutations(simple);
	test_symlink_attr();
	test_create_rejects();
	test_meta();
	test_lib();
	test_rsrc();

	std::string cmd = "rm -rf " + g_dir;
	int rc = system(cmd.c_str());
	if (rc != 0)
		fprintf(stderr, "cleanup %s failed\n", g_dir.c_str());
	printf("kpac_tests ok\n");
	return 0;
}
