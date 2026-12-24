#include "kpac_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/stat.h>

#include <string>

static std::string g_dir;

static void
fail(const char *msg)
{
	fprintf(stderr, "FAIL %s\n", msg);
	if (!g_dir.empty())
		fprintf(stderr, "dir %s\n", g_dir.c_str());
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
		if (!g_dir.empty())
			fprintf(stderr, "dir %s\n", g_dir.c_str());
		exit(1);
	}
}

static void
write_text(const std::string &path, const std::string &text)
{
	FILE *f = fopen(path.c_str(), "wb");
	if (f == nullptr)
		fail(path.c_str());
	if (fwrite(text.data(), 1, text.size(), f) != text.size())
		fail("fwrite");
	if (fclose(f) != 0)
		fail("fclose");
}

static std::string
capture_info(kpac *pkg)
{
	char path[] = "/tmp/kpac-fetch-info-XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0)
		fail("mkstemp");
	FILE *out = fdopen(fd, "w");
	if (out == nullptr)
		fail("fdopen");
	kpac_write_info(pkg, out);
	fclose(out);
	FILE *in = fopen(path, "rb");
	if (in == nullptr)
		fail("fopen info");
	std::string text;
	char buf[512];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
		text.append(buf, n);
	fclose(in);
	unlink(path);
	return text;
}

static const char *kPin =
	"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";

static std::string
base_meta(const char *name)
{
	std::string t;
	t += "name ";
	t += name;
	t += "\nversion 2.0.25\narchitecture x86_64\n";
	t += "summary A fetched command\nprovides ";
	t += name;
	t += " = 2.0.25\nrequires kanso_base >= 2026.4\nkind cli\nnet yes\n";
	return t;
}

static std::string
good_fetch()
{
	std::string line = "fetch\tusr/libexec/kanso-cli/kanso-cli-grok/grok\t0755\t";
	line += kPin;
	line += "\t339821208\thttps://x.ai/cli/unified/agent-host-2.0.25-linux-x86_64\n";
	line += "cli\tgrok\t/usr/libexec/kanso-cli/kanso-cli-grok/grok\t.grok\n";
	line += "env\tGROK_DISABLE_AUTOUPDATER=1\n";
	return line;
}

static void
test_predicates(void)
{
	check(kpac_fetch_url_ok(
		"https://x.ai/cli/unified/agent-host-2.0.25-linux-x86_64"),
		"https url");
	check(!kpac_fetch_url_ok("http://x.ai/cli/agent"), "http url");
	check(!kpac_fetch_url_ok("https://user@x.ai/a"), "userinfo");
	check(!kpac_fetch_url_ok("https://x.ai/a b"), "space");
	check(kpac_fetch_redirect_ok("/cli/unified/agent"), "path redirect");
	check(kpac_fetch_redirect_ok("https://downloads.claude.ai/claude"),
		"https redirect");
	check(!kpac_fetch_redirect_ok("http://downloads.claude.ai/claude"),
		"http redirect");
	check(!kpac_fetch_redirect_ok("//downloads.claude.ai/claude"),
		"scheme-relative");
	check(kpac_state_folder_ok(".grok"), "state .grok");
	check(kpac_state_folder_ok(".claude"), "state .claude");
	check(!kpac_state_folder_ok("."), "state dot");
	check(!kpac_state_folder_ok(".."), "state dotdot");
	check(!kpac_state_folder_ok(".local/bin"), "state slash");
	check(kpac_env_line_ok("DISABLE_AUTOUPDATER=1"), "env");
	check(kpac_env_line_ok("GROK_DISABLE_AUTOUPDATER=1"), "grok env");
	check(!kpac_env_line_ok("=1"), "env empty name");
	check(!kpac_env_line_ok("A=bad\n"), "env newline");
	check(kpac_cpu_parse("x86-64-v2") == 2, "cpu v2");
	check(kpac_cpu_parse("x86-64-v3") == 3, "cpu v3");
	check(kpac_cpu_parse("x86-64") == 0, "cpu plain");
	check(kpac_cpu_supports(0), "cpu 0");
	check(!kpac_cpu_supports(1), "cpu 1");
	check(strcmp(kpac_cpu_label(2), "x86-64-v2") == 0, "label v2");
}

static void
test_roundtrip(void)
{
	std::string stage = g_dir + "/stage";
	if (mkdir(stage.c_str(), 0755) != 0)
		fail("mkdir stage");
	std::string meta_path = g_dir + "/meta";
	std::string out = g_dir + "/pkg.kpac";
	write_text(meta_path, base_meta("kanso-cli-grok") + good_fetch());
	expect_st(kpac_create(stage.c_str(), meta_path.c_str(), out.c_str()),
		KPAC_OK, "create fetch");

	kpac *pkg = nullptr;
	expect_st(kpac_open(out.c_str(), &pkg), KPAC_OK, "open v2");
	expect_st(kpac_verify(pkg), KPAC_OK, "verify v2");
	check(pkg->format_version == 2, "version 2");
	check(pkg->cpu_level == 0, "cpu level 0");
	check(pkg->launches.size() == 1, "one launch");
	check(pkg->launch_env.size() == 1, "one env");
	check(pkg->net == 0, "net yes");
	bool saw = false;
	for (size_t i = 0; i < pkg->members.size(); i++) {
		kpac_member m;
		expect_st(kpac_member_at(pkg, (uint32_t)i, &m), KPAC_OK, "member");
		if (m.kind != 4)
			continue;
		saw = true;
		check(m.raw_size == 339821208ull, "declared size");
		check(m.sha256 != nullptr, "pin pointer");
		check(m.link_target != nullptr, "url pointer");
		check(strcmp(m.link_target,
			"https://x.ai/cli/unified/agent-host-2.0.25-linux-x86_64") == 0,
			"url");
		check((m.mode & 0111) != 0, "exec bit");
		expect_st(kpac_extract(pkg, m.path, (g_dir + "/elf").c_str()),
			KPAC_ERR_USAGE, "extract fetch");
	}
	check(saw, "saw fetch");
	std::string info = capture_info(pkg);
	check(info.find("kpac\t2\tkanso-cli-grok\t") == 0, "info version");
	check(info.find("member\tfetch\t0755\t339821208\t") != std::string::npos,
		"info fetch");
	check(info.find("\thttps://x.ai/cli/unified/agent-host-2.0.25-linux-x86_64\n")
		!= std::string::npos, "info url");
	check(info.find("cli\tgrok\t/usr/libexec/kanso-cli/kanso-cli-grok/grok\t.grok\n")
		!= std::string::npos, "info cli");
	check(info.find("env\tGROK_DISABLE_AUTOUPDATER=1\n") != std::string::npos,
		"info env");
	kpac_close(pkg);

	kpac *v1 = nullptr;
	expect_st(kpac_open_max(out.c_str(), 1, &v1), KPAC_ERR_FORMAT,
		"v1 reader refuses v2");
	check(v1 == nullptr, "v1 out null");

	FILE *f = fopen(out.c_str(), "rb");
	if (f == nullptr)
		fail("fopen archive");
	unsigned char hdr[8];
	if (fread(hdr, 1, 8, f) != 8)
		fail("fread hdr");
	fclose(f);
	check(hdr[0] == 'K' && hdr[4] == 2 && hdr[5] == 0, "on-disk version 2");
}

static void
test_refused(void)
{
	std::string stage = g_dir + "/stage2";
	if (mkdir(stage.c_str(), 0755) != 0)
		fail("mkdir stage2");
	std::string meta_path = g_dir + "/bad.meta";
	std::string out = g_dir + "/bad.kpac";
	std::string base = base_meta("kanso-cli-grok");

	write_text(meta_path, base + 
		"fetch\tusr/bin/grok\t0755\t" + std::string(kPin)
		+ "\t12\thttp://x.ai/grok\n"
		"cli\tgrok\t/usr/bin/grok\t.grok\n");
	expect_st(kpac_create(stage.c_str(), meta_path.c_str(), out.c_str()),
		KPAC_ERR_META, "http url");

	write_text(meta_path, base +
		"cli\tgrok\t/usr/bin/grok\t.grok\n");
	expect_st(kpac_create(stage.c_str(), meta_path.c_str(), out.c_str()),
		KPAC_ERR_META, "cli without fetch");

	write_text(meta_path, base + "cpu x86-64-v2\n");
	expect_st(kpac_create(stage.c_str(), meta_path.c_str(), out.c_str()),
		KPAC_ERR_META, "cpu without fetch");

	std::string over = base + good_fetch();
	/* Replace the legal size with one past the fetch cap. */
	size_t at = over.find("339821208");
	check(at != std::string::npos, "size token");
	over.replace(at, 9, "536870913");
	write_text(meta_path, over);
	expect_st(kpac_create(stage.c_str(), meta_path.c_str(), out.c_str()),
		KPAC_ERR_META, "size past cap");

	write_text(meta_path, base_meta("kanso-cli-claude")
		+ "fetch\tusr/libexec/kanso-cli/kanso-cli-claude/claude\t0755\t"
		+ std::string(kPin)
		+ "\t326443696\thttps://downloads.claude.ai/claude-code-releases/2.1.357/linux-x64/claude\n"
		+ "cli\tclaude\t/usr/libexec/kanso-cli/kanso-cli-claude/claude\t.claude\n"
		+ "cpu x86-64-v2\n"
		+ "env\tDISABLE_AUTOUPDATER=1\n");
	expect_st(kpac_create(stage.c_str(), meta_path.c_str(), out.c_str()),
		KPAC_OK, "create claude");
	kpac *pkg = nullptr;
	expect_st(kpac_open(out.c_str(), &pkg), KPAC_OK, "open claude");
	check(pkg->cpu_level == 2, "claude cpu");
	std::string info = capture_info(pkg);
	check(info.find("cpu\tx86-64-v2\n") != std::string::npos, "info cpu");
	check(info.find("kpac\t2\t") == 0, "claude version");
	kpac_close(pkg);

	/* A v1 cli archive still opens under a v1 reader. */
	std::string v1stage = g_dir + "/v1stage";
	std::string bin = v1stage + "/usr/bin";
	if (mkdir(v1stage.c_str(), 0755) != 0)
		fail("mkdir v1");
	if (mkdir((v1stage + "/usr").c_str(), 0755) != 0)
		fail("mkdir usr");
	if (mkdir(bin.c_str(), 0755) != 0)
		fail("mkdir bin");
	write_text(bin + "/clitool", "#!/bin/sh\n");
	if (chmod((bin + "/clitool").c_str(), 0755) != 0)
		fail("chmod");
	write_text(meta_path,
		"name clitool\nversion 1.0.0\narchitecture x86_64\n"
		"summary A command\nprovides clitool = 1.0.0\n"
		"requires kanso_base >= 2026.4\nkind cli\nnet no\n");
	std::string v1out = g_dir + "/v1.kpac";
	expect_st(kpac_create(v1stage.c_str(), meta_path.c_str(), v1out.c_str()),
		KPAC_OK, "create v1 cli");
	kpac *old = nullptr;
	expect_st(kpac_open_max(v1out.c_str(), 1, &old), KPAC_OK, "v1 reader v1");
	check(old->format_version == 1, "stays 1");
	std::string old_info = capture_info(old);
	check(old_info.find("kpac\t1\tclitool\t") == 0, "v1 info");
	check(old_info.find("member\tfetch\t") == std::string::npos, "no fetch");
	kpac_close(old);
}

int
main(void)
{
	char tmpl[] = "/tmp/kpac-fetch-XXXXXX";
	char *made = mkdtemp(tmpl);
	if (made == nullptr)
		fail("mkdtemp");
	g_dir = made;
	test_predicates();
	test_roundtrip();
	test_refused();
	printf("kpac fetch tests ok\n");
	return 0;
}
