#include "kpac_fetch.h"
#include "kpac_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/stat.h>

#include <string>
#include <vector>

static int g_gets;

static void
fail(const char *msg)
{
	fprintf(stderr, "FAIL %s\n", msg);
	exit(1);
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

struct Script {
	int code;
	std::vector<uint8_t> bytes;
	int calls;
};

static int
script_get(void *ctx, const char *url, uint64_t size, std::vector<uint8_t> *out)
{
	(void)url;
	(void)size;
	Script *script = static_cast<Script *>(ctx);
	script->calls++;
	g_gets++;
	if (script->code != KPAC_FETCH_GET_OK)
		return script->code;
	*out = script->bytes;
	return KPAC_FETCH_GET_OK;
}

static void
write_text(const std::string &path, const std::string &text)
{
	FILE *f = fopen(path.c_str(), "wb");
	if (f == nullptr)
		fail(path.c_str());
	if (fwrite(text.data(), 1, text.size(), f) != text.size())
		fail("fwrite");
	fclose(f);
}

static std::string
hex_of(const uint8_t *p, size_t n)
{
	static const char *kHex = "0123456789abcdef";
	std::string out;
	for (size_t i = 0; i < n; i++) {
		out.push_back(kHex[p[i] >> 4]);
		out.push_back(kHex[p[i] & 0xf]);
	}
	return out;
}

static kpac *
open_fetch(const std::string &dir, const std::string &body, std::string *pin_out)
{
	uint8_t dig[32];
	if (!kpac_sha256(reinterpret_cast<const uint8_t *>(body.data()),
			body.size(), dig))
		fail("sha");
	std::string pin = hex_of(dig, 32);
	if (pin_out != nullptr)
		*pin_out = pin;
	std::string stage = dir + "/stage";
	if (mkdir(stage.c_str(), 0755) != 0 && errno != EEXIST)
		fail("mkdir");
	std::string meta;
	meta += "name fetchcli\nversion 1.0.0\narchitecture x86_64\n";
	meta += "summary Fetched\nprovides fetchcli = 1.0.0\n";
	meta += "requires kanso_base >= 2026.4\nkind cli\nnet yes\n";
	meta += "fetch\tusr/libexec/kanso-cli/fetchcli/fetchcli\t0755\t";
	meta += pin;
	meta += "\t";
	meta += std::to_string(body.size());
	meta += "\thttps://example.com/fetchcli\n";
	meta += "cli\tfetchcli\t/usr/libexec/kanso-cli/fetchcli/fetchcli\t.grok\n";
	write_text(dir + "/meta", meta);
	std::string out = dir + "/pkg.kpac";
	expect_st(kpac_create(stage.c_str(), (dir + "/meta").c_str(), out.c_str()),
		KPAC_OK, "create");
	kpac *pkg = nullptr;
	expect_st(kpac_open(out.c_str(), &pkg), KPAC_OK, "open");
	return pkg;
}

static KpacMember *
fetch_member(kpac *pkg)
{
	for (size_t i = 0; i < pkg->members.size(); i++) {
		if (pkg->members[i].kind == 4)
			return &pkg->members[i];
	}
	return nullptr;
}

int
main(void)
{
	char tmpl[] = "/tmp/kpac-fill-XXXXXX";
	if (mkdtemp(tmpl) == nullptr)
		fail("mkdtemp");
	std::string dir = tmpl;
	const std::string body = "vendor-elf\n";
	kpac *pkg = open_fetch(dir, body, nullptr);
	KpacMember *member = fetch_member(pkg);
	check(member != nullptr, "member");
	check(member->raw.empty(), "raw starts empty");

	member->link_target = "http://example.com/fetchcli";
	Script idle;
	idle.code = KPAC_FETCH_GET_OK;
	idle.calls = 0;
	g_gets = 0;
	expect_st(kpac_fetch_fill(pkg, script_get, &idle), KPAC_ERR_META, "http");
	check(idle.calls == 0, "http did not download");
	check(member->raw.empty(), "http left no bytes");
	member->link_target = "https://example.com/fetchcli";

	idle.code = KPAC_FETCH_GET_OFFLINE;
	expect_st(kpac_fetch_fill(pkg, script_get, &idle), KPAC_ERR_IO, "offline");
	check(member->raw.empty(), "offline left no bytes");

	idle.code = KPAC_FETCH_GET_REDIRECT;
	expect_st(kpac_fetch_fill(pkg, script_get, &idle), KPAC_ERR_META,
		"redirect");
	check(member->raw.empty(), "redirect left no bytes");

	idle.code = KPAC_FETCH_GET_OK;
	idle.bytes.assign(body.begin(), body.end());
	idle.bytes.push_back('x');
	expect_st(kpac_fetch_fill(pkg, script_get, &idle), KPAC_ERR_CHECKSUM,
		"size");
	check(member->raw.empty(), "size left no bytes");

	idle.bytes.assign(body.size(), 'z');
	expect_st(kpac_fetch_fill(pkg, script_get, &idle), KPAC_ERR_CHECKSUM,
		"hash");
	check(member->raw.empty(), "hash left no bytes");

	idle.bytes.assign(body.begin(), body.end());
	expect_st(kpac_fetch_fill(pkg, script_get, &idle), KPAC_OK, "good");
	check(member->raw.size() == body.size(), "filled size");
	check(memcmp(member->raw.data(), body.data(), body.size()) == 0,
		"filled bytes");
	kpac_close(pkg);
	printf("kpac fetch fill tests ok\n");
	return 0;
}
