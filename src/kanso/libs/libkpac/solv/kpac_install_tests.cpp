#include "kpac_install.h"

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

static const char kShaLib1[] =
	"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static const char kShaLib2[] =
	"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
static const char kShaHello[] =
	"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc";
static const char kShaFoo1[] =
	"dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd";
static const char kShaFoo2[] =
	"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee";
static const char kShaAlpha[] =
	"ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff";
static const char kShaBeta[] =
	"1111111111111111111111111111111111111111111111111111111111111111";
static const char kShaLonely[] =
	"2222222222222222222222222222222222222222222222222222222222222222";

static char *
write_base(void)
{
	char path[] = "/tmp/kpac-install-base-XXXXXX";
	int fd = mkstemp(path);
	check(fd >= 0, "base temp");
	FILE *f = fdopen(fd, "w");
	check(f != nullptr, "base fdopen");
	fputs("kanso_base = 2026.4\n", f);
	fclose(f);
	return strdup(path);
}

static void
plan_at(const char *base, const char *json,
	const kpac_install_installed *installed, size_t n, int op,
	const char *name, kpac_install_view *view, const char *msg)
{
	kpac_solv_job job;
	job.op = op;
	job.name = name;
	int rc = kpac_install_plan_catalog(base, json, strlen(json), installed, n,
		&job, view);
	if (rc != 0)
		fail(msg);
}

static void
expect_step(const kpac_install_view *view, size_t i, int action,
	const char *name, const char *version, const char *reason)
{
	if (i >= view->plan.nsteps) {
		fprintf(stderr, "FAIL step %zu missing (%s)\n", i, name);
		exit(1);
	}
	const kpac_solv_step *step = &view->plan.steps[i];
	if (step->action != action || strcmp(step->name, name) != 0
		|| strcmp(step->version, version) != 0
		|| strcmp(step->reason, reason) != 0) {
		fprintf(stderr, "FAIL step %zu: got %d %s %s %s\n", i, step->action,
			step->name, step->version, step->reason);
		exit(1);
	}
}

static void
expect_download(const kpac_install_view *view, size_t i, const char *name,
	const char *version, const char *filename, const char *sha, uint64_t size)
{
	if (i >= view->ndownloads) {
		fprintf(stderr, "FAIL download %zu missing (%s)\n", i, name);
		exit(1);
	}
	const kpac_install_download *row = &view->downloads[i];
	if (strcmp(row->name, name) != 0 || strcmp(row->version, version) != 0
		|| strcmp(row->filename, filename) != 0 || strcmp(row->sha256, sha) != 0
		|| row->size_bytes != size) {
		fprintf(stderr, "FAIL download %zu: %s %s %s %s %llu\n", i, row->name,
			row->version, row->filename, row->sha256,
			(unsigned long long)row->size_bytes);
		exit(1);
	}
}

static void
expect_sentence(const kpac_install_view *view, const char *want)
{
	if (view->sentence == nullptr || strcmp(view->sentence, want) != 0) {
		fprintf(stderr, "FAIL sentence:\n got: %s\nwant: %s\n",
			view->sentence != nullptr ? view->sentence : "(null)", want);
		exit(1);
	}
}

static const char kTwoDeps[] =
	"{"
	"\"catalog_etag\":\"fixture\","
	"\"packages\":["
	"{\"name\":\"libhello1\",\"version\":\"1.0.0\","
	"\"filename\":\"libhello1-1.0.0-x86_64.kpac\","
	"\"sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
	"\"size_bytes\":2000000,\"summary\":\"library\","
	"\"provides\":["
	"{\"name\":\"libhello1\",\"op\":\"=\",\"version\":\"1.0.0\",\"expr\":\"libhello1 = 1.0.0\"},"
	"{\"name\":\"so:libkhello.so.1\",\"op\":\"=\",\"version\":\"0\"}],"
	"\"requires\":[{\"name\":\"kanso_base\",\"op\":\">=\",\"version\":\"2026.4\"}],"
	"\"conflicts\":[]},"
	"{\"name\":\"libhello2\",\"version\":\"1.0.0\","
	"\"filename\":\"libhello2-1.0.0-x86_64.kpac\","
	"\"sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\","
	"\"size_bytes\":48000000,"
	"\"provides\":["
	"{\"name\":\"libhello2\",\"op\":\"=\",\"version\":\"1.0.0\"},"
	"{\"name\":\"so:libkhello2.so.1\",\"op\":\"=\",\"version\":\"0\"}],"
	"\"requires\":["
	"{\"name\":\"so:libkhello.so.1\",\"op\":\"=\",\"version\":\"0\"},"
	"{\"name\":\"kanso_base\",\"op\":\">=\",\"version\":\"2026.4\"}]},"
	"{\"name\":\"hello\",\"version\":\"1.0.0\","
	"\"filename\":\"hello-1.0.0-x86_64.kpac\","
	"\"sha256\":\"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc\","
	"\"size_bytes\":11000000,"
	"\"provides\":[{\"name\":\"hello\",\"op\":\"=\",\"version\":\"1.0.0\"}],"
	"\"requires\":["
	"{\"name\":\"so:libkhello2.so.1\",\"op\":\"=\",\"version\":\"0\"},"
	"{\"name\":\"kanso_base\",\"op\":\">=\",\"version\":\"2026.4\"}]}"
	"]}";

static void
test_install_two_deps(const char *base)
{
	kpac_install_view view;
	plan_at(base, kTwoDeps, nullptr, 0, KPAC_SOLV_JOB_INSTALL, "hello",
		&view, "install two deps");
	check(view.plan.nsteps == 3, "install steps");
	expect_step(&view, 0, KPAC_SOLV_ACT_INSTALL, "libhello1", "1.0.0",
		"dependency");
	expect_step(&view, 1, KPAC_SOLV_ACT_INSTALL, "libhello2", "1.0.0",
		"dependency");
	expect_step(&view, 2, KPAC_SOLV_ACT_INSTALL, "hello", "1.0.0", "user");
	check(view.ndownloads == 3, "install downloads");
	expect_download(&view, 0, "libhello1", "1.0.0",
		"libhello1-1.0.0-x86_64.kpac", kShaLib1, 2000000);
	expect_download(&view, 1, "libhello2", "1.0.0",
		"libhello2-1.0.0-x86_64.kpac", kShaLib2, 48000000);
	expect_download(&view, 2, "hello", "1.0.0",
		"hello-1.0.0-x86_64.kpac", kShaHello, 11000000);
	check(view.download_bytes == 61000000ull, "install bytes");
	expect_sentence(&view,
		"Installing hello also installs: libhello1 1.0.0 (2 MB), "
		"libhello2 1.0.0 (48 MB). Total 61 MB.");
	kpac_install_view_free(&view);
}

static const char kOrphan[] =
	"{\"packages\":["
	"{\"name\":\"libhello\",\"version\":\"1.0.0\","
	"\"filename\":\"libhello-1.0.0-x86_64.kpac\","
	"\"sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
	"\"size_bytes\":2000000,"
	"\"provides\":[{\"name\":\"so:libkhello.so.1\",\"op\":\"=\",\"version\":\"0\"}],"
	"\"requires\":[{\"name\":\"kanso_base\",\"op\":\">=\",\"version\":\"2026.4\"}]},"
	"{\"name\":\"hello\",\"version\":\"1.0.0\","
	"\"filename\":\"hello-1.0.0-x86_64.kpac\","
	"\"sha256\":\"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc\","
	"\"size_bytes\":11000000,"
	"\"provides\":[{\"name\":\"hello\",\"op\":\"=\",\"version\":\"1.0.0\"}],"
	"\"requires\":["
	"{\"name\":\"so:libkhello.so.1\",\"op\":\"=\",\"version\":\"0\"},"
	"{\"name\":\"kanso_base\",\"op\":\">=\",\"version\":\"2026.4\"}]}"
	"]}";

static void
test_remove_orphan(const char *base)
{
	kpac_install_installed installed[2];
	installed[0].name = "hello";
	installed[0].version = "1.0.0";
	installed[0].install_reason = "user";
	installed[1].name = "libhello";
	installed[1].version = "1.0.0";
	installed[1].install_reason = "dependency";
	kpac_install_view view;
	plan_at(base, kOrphan, installed, 2, KPAC_SOLV_JOB_REMOVE, "hello",
		&view, "remove orphan");
	check(view.plan.nsteps == 2, "remove steps");
	expect_step(&view, 0, KPAC_SOLV_ACT_REMOVE, "hello", "1.0.0", "user");
	expect_step(&view, 1, KPAC_SOLV_ACT_REMOVE, "libhello", "1.0.0",
		"nothing else uses it");
	check(view.ndownloads == 0 && view.download_bytes == 0, "remove downloads");
	expect_sentence(&view,
		"Removing hello. Also removes: libhello (nothing else uses it).");
	kpac_install_view_free(&view);
}

static const char kUpdate[] =
	"{\"packages\":["
	"{\"name\":\"foo\",\"version\":\"1.0.0\","
	"\"filename\":\"foo-1.0.0-x86_64.kpac\","
	"\"sha256\":\"dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd\","
	"\"size_bytes\":1000000,"
	"\"provides\":[{\"name\":\"foo\",\"op\":\"=\",\"version\":\"1.0.0\"}],"
	"\"requires\":[{\"name\":\"kanso_base\",\"op\":\">=\",\"version\":\"2026.4\"}]},"
	"{\"name\":\"foo\",\"version\":\"2.0.0\","
	"\"filename\":\"foo-2.0.0-x86_64.kpac\","
	"\"sha256\":\"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee\","
	"\"size_bytes\":2000000,"
	"\"provides\":[{\"name\":\"foo\",\"op\":\"=\",\"version\":\"2.0.0\"}],"
	"\"requires\":[{\"name\":\"kanso_base\",\"op\":\">=\",\"version\":\"2026.4\"}]}"
	"]}";

static void
test_update(const char *base)
{
	kpac_install_installed installed;
	installed.name = "foo";
	installed.version = "1.0.0";
	installed.install_reason = "user";
	kpac_install_view view;
	plan_at(base, kUpdate, &installed, 1, KPAC_SOLV_JOB_UPDATE, "foo",
		&view, "update");
	check(view.plan.nsteps == 1, "update steps");
	expect_step(&view, 0, KPAC_SOLV_ACT_UPGRADE, "foo", "2.0.0", "user");
	check(view.ndownloads == 1, "update downloads");
	expect_download(&view, 0, "foo", "2.0.0", "foo-2.0.0-x86_64.kpac",
		kShaFoo2, 2000000);
	check(view.download_bytes == 2000000ull, "update bytes");
	expect_sentence(&view, "Updating foo 1.0.0 to 2.0.0. Total 2 MB.");
	kpac_install_view_free(&view);
	(void)kShaFoo1;
}

/* The channel carries only the revision. The installed bare version is
   not in the catalog and is still upgraded, with the new library. */
static const char kRevision[] =
	"{\"packages\":["
	"{\"name\":\"foo\",\"version\":\"7.1.3-1\","
	"\"filename\":\"foo-7.1.3-1-x86_64.kpac\","
	"\"sha256\":\"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee\","
	"\"size_bytes\":2000000,"
	"\"provides\":[{\"name\":\"foo\",\"op\":\"=\",\"version\":\"7.1.3-1\"}],"
	"\"requires\":[{\"name\":\"kanso_base\",\"op\":\">=\",\"version\":\"2026.4\"},"
	"{\"name\":\"libhello\",\"op\":\">=\",\"version\":\"1.0.0\"}]},"
	"{\"name\":\"libhello\",\"version\":\"1.0.0\","
	"\"filename\":\"libhello-1.0.0-x86_64.kpac\","
	"\"sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
	"\"size_bytes\":1000000,"
	"\"provides\":[{\"name\":\"libhello\",\"op\":\"=\",\"version\":\"1.0.0\"}],"
	"\"requires\":[{\"name\":\"kanso_base\",\"op\":\">=\",\"version\":\"2026.4\"}]}"
	"]}";

static void
test_update_dropped_version(const char *base)
{
	kpac_install_installed installed;
	installed.name = "foo";
	installed.version = "7.1.3";
	installed.install_reason = "user";
	kpac_install_view view;
	plan_at(base, kRevision, &installed, 1, KPAC_SOLV_JOB_UPDATE, "*",
		&view, "update dropped version");
	check(view.plan.nsteps == 2, "dropped version steps");
	expect_step(&view, 0, KPAC_SOLV_ACT_INSTALL, "libhello", "1.0.0",
		"dependency");
	expect_step(&view, 1, KPAC_SOLV_ACT_UPGRADE, "foo", "7.1.3-1", "user");
	check(view.ndownloads == 2, "dropped version downloads");
	kpac_install_view_free(&view);
}

static const char kConflict[] =
	"{\"packages\":["
	"{\"name\":\"beta\",\"version\":\"1.0.0\","
	"\"filename\":\"beta-1.0.0-x86_64.kpac\","
	"\"sha256\":\"1111111111111111111111111111111111111111111111111111111111111111\","
	"\"size_bytes\":1000,"
	"\"provides\":[{\"name\":\"beta\",\"op\":\"=\",\"version\":\"1.0.0\"}],"
	"\"requires\":[{\"name\":\"kanso_base\",\"op\":\">=\",\"version\":\"2026.4\"}]},"
	"{\"name\":\"alpha\",\"version\":\"1.0.0\","
	"\"filename\":\"alpha-1.0.0-x86_64.kpac\","
	"\"sha256\":\"ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff\","
	"\"size_bytes\":1000,"
	"\"provides\":[{\"name\":\"alpha\",\"op\":\"=\",\"version\":\"1.0.0\"}],"
	"\"conflicts\":[{\"name\":\"beta\",\"op\":\"=\",\"version\":\"1.0.0\"}],"
	"\"requires\":[{\"name\":\"kanso_base\",\"op\":\">=\",\"version\":\"2026.4\"}]}"
	"]}";

static void
test_conflict(const char *base)
{
	kpac_install_installed installed;
	installed.name = "beta";
	installed.version = "1.0.0";
	installed.install_reason = "user";
	kpac_install_view view;
	plan_at(base, kConflict, &installed, 1, KPAC_SOLV_JOB_INSTALL, "alpha",
		&view, "conflict");
	check(view.plan.nsteps == 0, "conflict steps");
	check(view.ndownloads == 0 && view.download_bytes == 0, "conflict downloads");
	check(view.plan.problems != nullptr
		&& strstr(view.plan.problems, "conflict") != nullptr, "conflict text");
	check(view.sentence != nullptr
		&& strcmp(view.sentence, view.plan.problems) == 0, "conflict sentence");
	kpac_install_view_free(&view);
	(void)kShaAlpha;
	(void)kShaBeta;
}

static const char kMissing[] =
	"{\"packages\":["
	"{\"name\":\"lonely\",\"version\":\"1.0.0\","
	"\"filename\":\"lonely-1.0.0-x86_64.kpac\","
	"\"sha256\":\"2222222222222222222222222222222222222222222222222222222222222222\","
	"\"size_bytes\":1000,"
	"\"provides\":[{\"name\":\"lonely\",\"op\":\"=\",\"version\":\"1.0.0\"}],"
	"\"requires\":["
	"{\"name\":\"missing\",\"op\":\"=\",\"version\":\"1\"},"
	"{\"name\":\"kanso_base\",\"op\":\">=\",\"version\":\"2026.4\"}]}"
	"]}";

static void
test_missing(const char *base)
{
	kpac_install_view view;
	plan_at(base, kMissing, nullptr, 0, KPAC_SOLV_JOB_INSTALL, "lonely",
		&view, "missing");
	check(view.plan.nsteps == 0, "missing steps");
	check(view.ndownloads == 0 && view.download_bytes == 0, "missing downloads");
	check(view.plan.problems != nullptr && view.plan.problems[0] != '\0',
		"missing text");
	check(view.sentence != nullptr
		&& strcmp(view.sentence, view.plan.problems) == 0, "missing sentence");
	kpac_install_view_free(&view);
	(void)kShaLonely;
}

static void
test_bad_catalog(const char *base)
{
	kpac_solv_job job;
	job.op = KPAC_SOLV_JOB_INSTALL;
	job.name = "hello";
	kpac_install_view view;
	const char *bad = "{";
	check(kpac_install_plan_catalog(base, bad, strlen(bad), nullptr, 0, &job,
		&view) == -1, "truncated catalog");
	check(view.sentence == nullptr && view.downloads == nullptr
		&& view.plan.steps == nullptr, "bad catalog leaves the view empty");
	const char *short_sha =
		"{\"packages\":[{\"name\":\"hello\",\"version\":\"1\","
		"\"filename\":\"hello.kpac\",\"sha256\":\"abcd\",\"size_bytes\":1}]}";
	check(kpac_install_plan_catalog(base, short_sha, strlen(short_sha), nullptr,
		0, &job, &view) == -1, "short sha256");
}

int
main(void)
{
	char *base = write_base();
	test_install_two_deps(base);
	test_remove_orphan(base);
	test_update(base);
	test_update_dropped_version(base);
	test_conflict(base);
	test_missing(base);
	test_bad_catalog(base);
	unlink(base);
	free(base);
	printf("ok\n");
	return 0;
}
