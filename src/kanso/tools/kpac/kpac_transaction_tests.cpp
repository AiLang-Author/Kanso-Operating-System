#include "transaction.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void
fail(const char *msg)
{
	fprintf(stderr, "FAIL %s\n", msg);
	exit(1);
}

static void
check(int cond, const char *msg)
{
	if (!cond)
		fail(msg);
}

static const char kCatalog[] =
	"{\"packages\":["
	"{\"name\":\"btop\",\"version\":\"1.4.8\","
	"\"filename\":\"btop-1.4.8-x86_64.kpac\","
	"\"sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
	"\"size_bytes\":737970,"
	"\"provides\":[{\"name\":\"btop\",\"op\":\"=\",\"version\":\"1.4.8\"}],"
	"\"requires\":[{\"name\":\"kanso_base\",\"op\":\">=\",\"version\":\"2026.4\"}]},"
	"{\"name\":\"hello\",\"version\":\"1.0.0\","
	"\"filename\":\"hello-1.0.0-x86_64.kpac\","
	"\"sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\","
	"\"size_bytes\":10,"
	"\"provides\":[{\"name\":\"hello\",\"op\":\"=\",\"version\":\"1.0.0\"}],"
	"\"requires\":[{\"name\":\"kanso_base\",\"op\":\">=\",\"version\":\"2026.4\"}]}"
	"]}";

static const char kLocal[] =
	"{\"name\":\"hello\",\"version\":\"2.0.0\","
	"\"filename\":\"hello-2.0.0-x86_64.kpac\","
	"\"sha256\":\"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc\","
	"\"size_bytes\":20,"
	"\"provides\":[{\"name\":\"hello\",\"op\":\"=\",\"version\":\"2.0.0\"}],"
	"\"requires\":[{\"name\":\"kanso_base\",\"op\":\">=\",\"version\":\"2026.4\"}]}";

static char *
write_base(void)
{
	char path[] = "/tmp/kpac-cli-base-XXXXXX";
	int fd = mkstemp(path);
	check(fd >= 0, "base temp");
	FILE *f = fdopen(fd, "w");
	check(f != nullptr, "base file");
	fputs("kanso_base = 2026.4\n", f);
	fclose(f);
	return strdup(path);
}

static void
test_catalog(void)
{
	check(kpac_cli_catalog_has(kCatalog, strlen(kCatalog), "btop", "1.4.8") == 1,
		"btop present");
	check(kpac_cli_catalog_has(kCatalog, strlen(kCatalog), "depot", "1.0") == 0,
		"depot absent");
	check(kpac_cli_catalog_has(kCatalog, strlen(kCatalog), "btop", "9") == 0,
		"btop version");
}

static void
test_sentence(const char *base)
{
	char sentence[1024];
	int rc = kpac_cli_plan_sentence(base, kCatalog, strlen(kCatalog), nullptr, 0,
		KPAC_SOLV_JOB_INSTALL, "btop", sentence, sizeof(sentence));
	check(rc == 0, "plan btop");
	check(strcmp(sentence, "Installing btop. Total 738 KB.") == 0, sentence);

	kpac_install_installed installed;
	installed.name = "btop";
	installed.version = "1.4.8";
	installed.install_reason = "user";
	rc = kpac_cli_plan_sentence(base, kCatalog, strlen(kCatalog), &installed, 1,
		KPAC_SOLV_JOB_REMOVE, "btop", sentence, sizeof(sentence));
	check(rc == 0, "plan remove");
	check(strcmp(sentence, "Removing btop.") == 0, sentence);
}

static void
test_several(const char *base)
{
	kpac_solv_job jobs[2];
	jobs[0].op = KPAC_SOLV_JOB_INSTALL;
	jobs[0].name = "btop";
	jobs[1].op = KPAC_SOLV_JOB_INSTALL;
	jobs[1].name = "hello";
	kpac_install_view view;
	memset(&view, 0, sizeof(view));
	int rc = kpac_install_plan_catalog_jobs(base, kCatalog, strlen(kCatalog),
		nullptr, 0, jobs, 2, &view);
	check(rc == 0 && view.sentence != nullptr, "plan two");
	check(strcmp(view.sentence, "Installing btop, hello. Total 738 KB.") == 0,
		view.sentence);
	check(view.ndownloads == 2, "two downloads");
	kpac_install_view_free(&view);

	kpac_install_installed installed[2];
	installed[0].name = "btop";
	installed[0].version = "1.4.8";
	installed[0].install_reason = "user";
	installed[1].name = "hello";
	installed[1].version = "1.0.0";
	installed[1].install_reason = "user";
	jobs[0].op = KPAC_SOLV_JOB_REMOVE;
	jobs[1].op = KPAC_SOLV_JOB_REMOVE;
	memset(&view, 0, sizeof(view));
	rc = kpac_install_plan_catalog_jobs(base, kCatalog, strlen(kCatalog),
		installed, 2, jobs, 2, &view);
	check(rc == 0 && view.sentence != nullptr, "remove two");
	check(strcmp(view.sentence, "Removing btop, hello.") == 0, view.sentence);
	kpac_install_view_free(&view);
}

static void
test_absent(const char *base)
{
	char sentence[1024];
	int rc = kpac_cli_plan_sentence(base, kCatalog, strlen(kCatalog), nullptr, 0,
		KPAC_SOLV_JOB_REMOVE, "btop", sentence, sizeof(sentence));
	check(rc == 1, "absent remove");
	check(strcmp(sentence, "btop is not installed") == 0, sentence);

	kpac_solv_job jobs[2];
	jobs[0].op = KPAC_SOLV_JOB_REMOVE;
	jobs[0].name = "btop";
	jobs[1].op = KPAC_SOLV_JOB_REMOVE;
	jobs[1].name = "hello";
	kpac_install_view view;
	memset(&view, 0, sizeof(view));
	rc = kpac_install_plan_catalog_jobs(base, kCatalog, strlen(kCatalog),
		nullptr, 0, jobs, 2, &view);
	check(rc == 0 && view.sentence != nullptr, "absent two");
	check(strcmp(view.sentence,
		"btop is not installed\nhello is not installed") == 0, view.sentence);
	check(view.plan.nsteps == 0, "absent removes nothing");
	kpac_install_view_free(&view);

	kpac_install_installed installed;
	installed.name = "btop";
	installed.version = "1.4.8";
	installed.install_reason = "user";
	memset(&view, 0, sizeof(view));
	rc = kpac_install_plan_catalog_jobs(base, kCatalog, strlen(kCatalog),
		&installed, 1, jobs, 2, &view);
	check(rc == 0 && view.sentence != nullptr, "mixed absent");
	check(strcmp(view.sentence, "hello is not installed") == 0, view.sentence);
	check(view.plan.nsteps == 0, "mixed removes nothing");
	kpac_install_view_free(&view);

	rc = kpac_cli_plan_sentence(base, kCatalog, strlen(kCatalog), &installed, 1,
		KPAC_SOLV_JOB_UPDATE, "btop", sentence, sizeof(sentence));
	check(rc == 0, "update same");
	check(strcmp(sentence, "Nothing to change.") == 0, sentence);
}

static void
test_replace(const char *base)
{
	char *out = nullptr;
	size_t n = 0;
	check(kpac_cli_replace_package(kCatalog, strlen(kCatalog), "hello", kLocal,
			&out, &n) == 0,
		"replace");
	check(kpac_cli_catalog_has(out, n, "hello", "1.0.0") == 0, "old hello gone");
	check(kpac_cli_catalog_has(out, n, "hello", "2.0.0") == 1, "new hello");
	check(kpac_cli_catalog_has(out, n, "btop", "1.4.8") == 1, "btop kept");
	char sentence[1024];
	int rc = kpac_cli_plan_sentence(base, out, n, nullptr, 0,
		KPAC_SOLV_JOB_INSTALL, "hello", sentence, sizeof(sentence));
	check(rc == 0, "plan replaced hello");
	check(strcmp(sentence, "Installing hello. Total 20 bytes.") == 0, sentence);
	free(out);
}

static void
test_live_catalog(const char *base)
{
	const char *path = "/tmp/kanso-catalog.json";
	FILE *f = fopen(path, "r");
	if (f == nullptr)
		return;
	if (fseek(f, 0, SEEK_END) != 0)
		fail("catalog seek");
	long sz = ftell(f);
	if (sz < 0 || sz > 8 * 1024 * 1024)
		fail("catalog size");
	rewind(f);
	char *json = (char *)malloc((size_t)sz + 1);
	check(json != nullptr, "catalog alloc");
	size_t got = fread(json, 1, (size_t)sz, f);
	fclose(f);
	check(got == (size_t)sz, "catalog read");
	json[got] = '\0';
	check(kpac_cli_catalog_has(json, got, "btop", "1.4.8") == 1, "live btop");
	check(kpac_cli_catalog_has(json, got, "depot", "1.0") == 0, "live depot");
	check(kpac_cli_catalog_has(json, got, "terminal", "1.0.0") == 0,
		"live terminal");
	char sentence[1024];
	int rc = kpac_cli_plan_sentence(base, json, got, nullptr, 0,
		KPAC_SOLV_JOB_INSTALL, "btop", sentence, sizeof(sentence));
	check(rc == 0, "live plan");
	check(strcmp(sentence, "Installing btop. Total 738 KB.") == 0, sentence);
	free(json);
}

int
main(void)
{
	test_catalog();
	char *base = write_base();
	test_sentence(base);
	test_several(base);
	test_absent(base);
	test_replace(base);
	test_live_catalog(base);
	unlink(base);
	free(base);
	puts("ok");
	return 0;
}
