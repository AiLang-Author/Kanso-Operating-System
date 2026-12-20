#include "kpac_solv.h"

#include <libpq-fe.h>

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

struct kpac_solv_result;
static void dump_plan(const kpac_solv_result *plan);
static int step_at(const kpac_solv_result *plan, size_t i, int action,
	const char *name, const char *version, const char *reason);

static void
expect_missing(const kpac_solv_dep *rows, size_t n, const char *part,
	const char *msg)
{
	char *text = nullptr;
	int rc = kpac_solv_missing(rows, n, &text);
	if (rc != 0 || text == nullptr) {
		fprintf(stderr, "FAIL %s: rc %d\n", msg, rc);
		free(text);
		exit(1);
	}
	if (part == nullptr) {
		if (text[0] != '\0') {
			fprintf(stderr, "FAIL %s: unexpected %s\n", msg, text);
			free(text);
			exit(1);
		}
	} else if (strstr(text, part) == nullptr) {
		fprintf(stderr, "FAIL %s: missing '%s' in %s\n", msg, part, text);
		free(text);
		exit(1);
	}
	free(text);
}

static void
test_pool(void)
{
	kpac_solv_dep ok[] = {
		{ "stylededit", "provides", "stylededit", "=", "1.0.0" },
		{ "stylededit", "requires", "kanso_base", ">=", "2026.4" },
		{ "stylededit", "supplements", "extra", "=", "1" }
	};
	expect_missing(ok, 3, nullptr, "base satisfies stylededit");

	kpac_solv_dep bad[] = {
		{ "stylededit", "provides", "stylededit", "=", "1.0.0" },
		{ "stylededit", "requires", "kanso_base", ">=", "2026.4" },
		{ "lonely", "requires", "missing", "=", "1" }
	};
	expect_missing(bad, 3, "nothing provides missing = 1", "lonely");

	kpac_solv_dep with_base[] = {
		{ "kanso_base", "provides", "kanso_base", "=", "2026.4" },
		{ "stylededit", "provides", "stylededit", "=", "1.0.0" },
		{ "stylededit", "requires", "kanso_base", ">=", "2026.4" }
	};
	expect_missing(with_base, 3, nullptr, "no second kanso_base");

	kpac_solv_dep clash[] = {
		{ "alpha", "provides", "alpha", "=", "1" },
		{ "alpha", "conflicts", "beta", "=", "1" },
		{ "beta", "provides", "beta", "=", "1" }
	};
	expect_missing(clash, 3, "conflict", "installed conflict");

	kpac_solv_dep replaced[] = {
		{ "newpkg", "provides", "newpkg", "=", "2" },
		{ "newpkg", "replaces", "oldpkg", "=", "1" },
		{ "oldpkg", "provides", "oldpkg", "=", "1" }
	};
	char *rep = nullptr;
	check(kpac_solv_missing(replaced, 3, &rep) == 0 && rep != nullptr,
		"replaces builds a pool");
	free(rep);

	kpac_solv_dep bad_op[] = {
		{ "stylededit", "requires", "kanso_base", "~", "1" }
	};
	char *none = reinterpret_cast<char *>(1);
	check(kpac_solv_missing(bad_op, 1, &none) == -1, "bad op");
	check(none == nullptr, "bad op leaves missing null");

	check(kpac_solv_missing(nullptr, 0, &none) == 0, "empty pool");
	check(none != nullptr && none[0] == '\0', "base alone is consistent");
	free(none);
	check(kpac_solv_missing(nullptr, 1, &none) == -1, "null rows");
	check(kpac_solv_ensure_base(nullptr) == -1, "null conn");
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
	PGresult *r = PQexec(conn, "DROP SCHEMA IF EXISTS kpac_solv_test CASCADE");
	if (r == nullptr || PQresultStatus(r) != PGRES_COMMAND_OK) {
		fprintf(stderr, "FAIL drop: %s\n", PQerrorMessage(conn));
		if (r != nullptr)
			PQclear(r);
		PQfinish(conn);
		return 1;
	}
	PQclear(r);
	const char *setup =
		"CREATE SCHEMA kpac_solv_test;"
		"SET search_path TO kpac_solv_test;"
		"CREATE TABLE packages ("
		" name TEXT PRIMARY KEY, display_name TEXT, version TEXT,"
		" installed BOOLEAN, installed_by TEXT, has_binary BOOLEAN);"
		"CREATE TABLE package_resolvables ("
		" package_name TEXT NOT NULL REFERENCES packages(name),"
		" scope TEXT NOT NULL, kind TEXT NOT NULL, name TEXT NOT NULL,"
		" op TEXT NOT NULL, version TEXT NOT NULL,"
		" PRIMARY KEY (package_name, scope, kind, name, op, version));";
	r = PQexec(conn, setup);
	if (r == nullptr || PQresultStatus(r) != PGRES_COMMAND_OK) {
		fprintf(stderr, "FAIL setup: %s\n", PQerrorMessage(conn));
		if (r != nullptr)
			PQclear(r);
		PQfinish(conn);
		return 1;
	}
	PQclear(r);

	char *text = nullptr;
	if (kpac_solv_report(conn, &text) != 0 || text == nullptr || text[0] != '\0') {
		fprintf(stderr, "FAIL base report: %s\n", text != nullptr ? text : "");
		free(text);
		PQfinish(conn);
		return 1;
	}
	free(text);
	if (kpac_solv_ensure_base(conn) != 0)
		fail("second ensure");
	r = PQexec(conn,
		"SELECT count(*)::text FROM packages WHERE name='kanso_base' "
		"AND version='2026.4'");
	if (r == nullptr || PQresultStatus(r) != PGRES_TUPLES_OK
		|| PQntuples(r) != 1 || strcmp(PQgetvalue(r, 0, 0), "1") != 0) {
		fprintf(stderr, "FAIL base row\n");
		if (r != nullptr)
			PQclear(r);
		PQfinish(conn);
		return 1;
	}
	PQclear(r);
	r = PQexec(conn,
		"INSERT INTO packages (name, version, installed, installed_by, has_binary) "
		"VALUES ('lonely', '1', true, 'admin', false);"
		"INSERT INTO package_resolvables "
		"(package_name, scope, kind, name, op, version) "
		"VALUES ('lonely', 'system', 'requires', 'missing', '=', '1')");
	if (r == nullptr || PQresultStatus(r) != PGRES_COMMAND_OK) {
		fprintf(stderr, "FAIL insert lonely: %s\n", PQerrorMessage(conn));
		if (r != nullptr)
			PQclear(r);
		PQfinish(conn);
		return 1;
	}
	PQclear(r);
	text = nullptr;
	if (kpac_solv_report(conn, &text) != 0 || text == nullptr
		|| strstr(text, "nothing provides missing = 1") == nullptr) {
		fprintf(stderr, "FAIL loaded report: %s\n", text != nullptr ? text : "");
		free(text);
		PQfinish(conn);
		return 1;
	}
	free(text);
	PQexec(conn, "DROP SCHEMA IF EXISTS kpac_solv_test CASCADE");
	PQfinish(conn);
	printf("pg ok\n");
	return 0;
}

static int
run_pg_load(const char *conninfo)
{
	PGconn *conn = PQconnectdb(conninfo);
	if (PQstatus(conn) != CONNECTION_OK) {
		fprintf(stderr, "FAIL load connect: %s\n", PQerrorMessage(conn));
		PQfinish(conn);
		return 1;
	}
	PGresult *r = PQexec(conn, "DROP SCHEMA IF EXISTS kpac_solv_load CASCADE");
	if (r == nullptr || PQresultStatus(r) != PGRES_COMMAND_OK) {
		fprintf(stderr, "FAIL load drop: %s\n", PQerrorMessage(conn));
		if (r != nullptr)
			PQclear(r);
		PQfinish(conn);
		return 1;
	}
	PQclear(r);
	const char *setup =
		"CREATE SCHEMA kpac_solv_load;"
		"SET search_path TO kpac_solv_load;"
		"CREATE TABLE packages ("
		" name TEXT PRIMARY KEY, version TEXT, installed BOOLEAN,"
		" install_reason TEXT NOT NULL DEFAULT 'user');"
		"CREATE TABLE package_resolvables ("
		" package_name TEXT NOT NULL REFERENCES packages(name),"
		" scope TEXT NOT NULL, kind TEXT NOT NULL, name TEXT NOT NULL,"
		" op TEXT NOT NULL, version TEXT NOT NULL);"
		"INSERT INTO packages (name, version, installed, install_reason) VALUES"
		" ('kanso_base', '2026.4', true, 'user'),"
		" ('hello', '1.0.0', true, 'user'),"
		" ('libhello', '1.0.0', true, 'dependency'),"
		" ('gone', '1', false, 'user');"
		"INSERT INTO package_resolvables "
		"(package_name, scope, kind, name, op, version) VALUES"
		" ('hello', 'system', 'requires', 'so:libkhello.so.1', '=', '0'),"
		" ('libhello', 'system', 'provides', 'so:libkhello.so.1', '=', '0'),"
		" ('gone', 'system', 'requires', 'missing', '=', '1');";
	r = PQexec(conn, setup);
	if (r == nullptr || PQresultStatus(r) != PGRES_COMMAND_OK) {
		fprintf(stderr, "FAIL load setup: %s\n", PQerrorMessage(conn));
		if (r != nullptr)
			PQclear(r);
		PQfinish(conn);
		return 1;
	}
	PQclear(r);

	kpac_solv_pool *pool = kpac_solv_pool_create();
	if (pool == nullptr || kpac_solv_pool_load_base(pool,
		"/no/such/kanso-base-provides") != 0
		|| kpac_solv_pool_load_installed(pool, conn) != 0) {
		fprintf(stderr, "FAIL load installed\n");
		kpac_solv_pool_free(pool);
		PQfinish(conn);
		return 1;
	}
	kpac_solv_result plan;
	memset(&plan, 0, sizeof(plan));
	kpac_solv_job job;
	job.op = KPAC_SOLV_JOB_REMOVE;
	job.name = "hello";
	if (kpac_solv_plan(pool, &job, &plan) != 0 || plan.problems == nullptr
		|| plan.problems[0] != '\0' || plan.nsteps != 2
		|| !step_at(&plan, 0, KPAC_SOLV_ACT_REMOVE, "hello", "1.0.0", "user")
		|| !step_at(&plan, 1, KPAC_SOLV_ACT_REMOVE, "libhello", "1.0.0",
			"nothing else uses it")) {
		fprintf(stderr, "FAIL loaded remove\n");
		dump_plan(&plan);
		kpac_solv_plan_free(&plan);
		kpac_solv_pool_free(pool);
		PQfinish(conn);
		return 1;
	}
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);
	PQexec(conn, "DROP SCHEMA IF EXISTS kpac_solv_load CASCADE");
	PQfinish(conn);
	printf("pg load ok\n");
	return 0;
}

static void
dump_plan(const kpac_solv_result *plan)
{
	fprintf(stderr, "problems: [%s]\n",
		plan->problems != nullptr ? plan->problems : "(null)");
	for (size_t i = 0; i < plan->nsteps; i++) {
		fprintf(stderr, "  step %d %s %s reason %s\n",
			plan->steps[i].action, plan->steps[i].name,
			plan->steps[i].version, plan->steps[i].reason);
	}
}

static kpac_solv_pool *
open_pool(void)
{
	kpac_solv_pool *pool = kpac_solv_pool_create();
	check(pool != nullptr, "pool create");
	check(kpac_solv_pool_load_base(pool, "/no/such/kanso-base-provides") == 0,
		"fallback base");
	return pool;
}

static void
plan_ok(kpac_solv_pool *pool, int op, const char *name, kpac_solv_result *plan,
	const char *msg)
{
	kpac_solv_job job;
	job.op = op;
	job.name = name;
	memset(plan, 0, sizeof(*plan));
	int rc = kpac_solv_plan(pool, &job, plan);
	if (rc != 0 || plan->problems == nullptr) {
		fprintf(stderr, "FAIL %s: rc %d\n", msg, rc);
		dump_plan(plan);
		exit(1);
	}
	if (plan->problems[0] != '\0') {
		fprintf(stderr, "FAIL %s: problem\n", msg);
		dump_plan(plan);
		exit(1);
	}
}

static int
step_at(const kpac_solv_result *plan, size_t i, int action, const char *name,
	const char *version, const char *reason)
{
	if (i >= plan->nsteps)
		return 0;
	const kpac_solv_step *s = &plan->steps[i];
	return s->action == action && strcmp(s->name, name) == 0
		&& strcmp(s->version, version) == 0
		&& strcmp(s->reason, reason) == 0;
}

static void
expect_steps(const kpac_solv_result *plan, size_t n, const char *msg)
{
	if (plan->nsteps != n) {
		fprintf(stderr, "FAIL %s: %zu steps\n", msg, plan->nsteps);
		dump_plan(plan);
		exit(1);
	}
}

static kpac_solv_dep
dep(const char *kind, const char *name, const char *op, const char *version)
{
	kpac_solv_dep d;
	d.package = nullptr;
	d.kind = kind;
	d.name = name;
	d.op = op;
	d.version = version;
	return d;
}

static void
test_plan(void)
{
	kpac_solv_result plan;
	memset(&plan, 0, sizeof(plan));

	kpac_solv_pool *pool = open_pool();
	kpac_solv_dep need_base = dep("requires", "kanso_base", ">=", "2026.4");
	kpac_solv_pkg styled = { "stylededit", "1.0.0", nullptr, &need_base, 1 };
	check(kpac_solv_pool_add_available(pool, &styled, 1) == 0, "add stylededit");
	plan_ok(pool, KPAC_SOLV_JOB_INSTALL, "stylededit", &plan, "install stylededit");
	expect_steps(&plan, 1, "install stylededit");
	check(step_at(&plan, 0, KPAC_SOLV_ACT_INSTALL, "stylededit", "1.0.0", "user"),
		"stylededit is the package the user named");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);

	/* A bare so: line in the base file provides that library at = 0.
	   The fallback solvable does not. */
	char base_path[] = "/tmp/kpac-solv-base-XXXXXX";
	int bfd = mkstemp(base_path);
	check(bfd >= 0, "base temp");
	FILE *bf = fdopen(bfd, "w");
	check(bf != nullptr, "base fdopen");
	fputs("kanso_base = 2026.4\nso:libc.so.6\n", bf);
	fclose(bf);
	pool = kpac_solv_pool_create();
	check(kpac_solv_pool_load_base(pool, base_path) == 0, "load base file");
	check(kpac_solv_pool_load_base(pool, base_path) == -1, "one base");
	kpac_solv_dep need_libc = dep("requires", "so:libc.so.6", "=", "0");
	kpac_solv_pkg libc_user = { "needs-libc", "1", nullptr, &need_libc, 1 };
	check(kpac_solv_pool_add_available(pool, &libc_user, 1) == 0, "add needs-libc");
	plan_ok(pool, KPAC_SOLV_JOB_INSTALL, "needs-libc", &plan, "base provides libc");
	expect_steps(&plan, 1, "needs-libc");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);

	pool = open_pool();
	check(kpac_solv_pool_add_available(pool, &libc_user, 1) == 0, "add needs-libc fallback");
	kpac_solv_job job;
	job.op = KPAC_SOLV_JOB_INSTALL;
	job.name = "needs-libc";
	check(kpac_solv_plan(pool, &job, &plan) == 0, "missing libc solves");
	check(plan.problems != nullptr && plan.nsteps == 0, "missing libc installs nothing");
	check(strstr(plan.problems, "libc") != nullptr, "missing libc names it");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);
	unlink(base_path);

	char bad_path[] = "/tmp/kpac-solv-bad-XXXXXX";
	int xfd = mkstemp(bad_path);
	check(xfd >= 0, "bad temp");
	FILE *xf = fdopen(xfd, "w");
	check(xf != nullptr, "bad fdopen");
	fputs("this line is not a provide\n", xf);
	fclose(xf);
	pool = kpac_solv_pool_create();
	check(kpac_solv_pool_load_base(pool, bad_path) == -1, "bad base file");
	kpac_solv_pool_free(pool);
	unlink(bad_path);

	/* hello needs libhello. libhello is installed first. */
	kpac_solv_dep lib_prov = dep("provides", "so:libkhello.so.1", "=", "0");
	kpac_solv_dep hello_deps[2];
	hello_deps[0] = dep("requires", "so:libkhello.so.1", "=", "0");
	hello_deps[1] = need_base;
	kpac_solv_pkg libhello = { "libhello", "1.0.0", nullptr, &lib_prov, 1 };
	kpac_solv_pkg hello = { "hello", "1.0.0", nullptr, hello_deps, 2 };
	kpac_solv_pkg hello_old = { "hello", "1.0.0", "user", hello_deps, 2 };
	kpac_solv_pkg lib_dep = { "libhello", "1.0.0", "dependency", &lib_prov, 1 };
	kpac_solv_pkg lib_user = { "libhello", "1.0.0", "user", &lib_prov, 1 };

	pool = open_pool();
	check(kpac_solv_pool_add_available(pool, &libhello, 1) == 0, "add lib");
	check(kpac_solv_pool_add_available(pool, &hello, 1) == 0, "add hello");
	plan_ok(pool, KPAC_SOLV_JOB_INSTALL, "hello", &plan, "install hello");
	expect_steps(&plan, 2, "hello order");
	check(step_at(&plan, 0, KPAC_SOLV_ACT_INSTALL, "libhello", "1.0.0", "dependency"),
		"library before the program");
	check(step_at(&plan, 1, KPAC_SOLV_ACT_INSTALL, "hello", "1.0.0", "user"),
		"hello is user");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);

	/* Two names are one solve. Each is the user's package. */
	kpac_solv_pkg other = { "other", "1.0.0", nullptr, &need_base, 1 };
	pool = open_pool();
	check(kpac_solv_pool_add_available(pool, &libhello, 1) == 0, "pair lib");
	check(kpac_solv_pool_add_available(pool, &hello, 1) == 0, "pair hello");
	check(kpac_solv_pool_add_available(pool, &other, 1) == 0, "pair other");
	kpac_solv_job pair[2];
	pair[0].op = KPAC_SOLV_JOB_INSTALL;
	pair[0].name = "hello";
	pair[1].op = KPAC_SOLV_JOB_INSTALL;
	pair[1].name = "other";
	check(kpac_solv_plan_jobs(pool, pair, 2, &plan) == 0, "pair solve");
	check(plan.problems == nullptr || plan.problems[0] == '\0', "pair clean");
	check(plan.nsteps == 3, "pair steps");
	int saw_hello = 0;
	int saw_other = 0;
	int saw_lib = 0;
	for (size_t i = 0; i < plan.nsteps; i++) {
		if (strcmp(plan.steps[i].name, "hello") == 0
			&& strcmp(plan.steps[i].reason, "user") == 0)
			saw_hello = 1;
		if (strcmp(plan.steps[i].name, "other") == 0
			&& strcmp(plan.steps[i].reason, "user") == 0)
			saw_other = 1;
		if (strcmp(plan.steps[i].name, "libhello") == 0
			&& strcmp(plan.steps[i].reason, "dependency") == 0)
			saw_lib = 1;
	}
	check(saw_hello && saw_other && saw_lib, "pair reasons");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);

	/* Two versions: the newer one is chosen. */
	kpac_solv_pkg foo1 = { "foo", "1.0.0", nullptr, &need_base, 1 };
	kpac_solv_pkg foo2 = { "foo", "2.0.0", nullptr, &need_base, 1 };
	pool = open_pool();
	check(kpac_solv_pool_add_available(pool, &foo1, 1) == 0, "foo 1");
	check(kpac_solv_pool_add_available(pool, &foo2, 1) == 0, "foo 2");
	plan_ok(pool, KPAC_SOLV_JOB_INSTALL, "foo", &plan, "best foo");
	expect_steps(&plan, 1, "best foo");
	check(step_at(&plan, 0, KPAC_SOLV_ACT_INSTALL, "foo", "2.0.0", "user"),
		"newer foo");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);

	/* Remove drops the dependency nothing else needs, after the program. */
	pool = open_pool();
	check(kpac_solv_pool_add_installed(pool, &hello_old, 1) == 0, "installed hello");
	check(kpac_solv_pool_add_installed(pool, &lib_dep, 1) == 0, "installed lib");
	plan_ok(pool, KPAC_SOLV_JOB_REMOVE, "hello", &plan, "remove hello");
	expect_steps(&plan, 2, "orphan remove");
	check(step_at(&plan, 0, KPAC_SOLV_ACT_REMOVE, "hello", "1.0.0", "user"),
		"remove hello first");
	check(step_at(&plan, 1, KPAC_SOLV_ACT_REMOVE, "libhello", "1.0.0",
		"nothing else uses it"), "then the library");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);

	/* A second program still needs the library, so it stays. */
	kpac_solv_pkg hello2 = { "hello2", "1.0.0", "user", hello_deps, 2 };
	pool = open_pool();
	check(kpac_solv_pool_add_installed(pool, &hello_old, 1) == 0, "share hello");
	check(kpac_solv_pool_add_installed(pool, &hello2, 1) == 0, "share hello2");
	check(kpac_solv_pool_add_installed(pool, &lib_dep, 1) == 0, "share lib");
	plan_ok(pool, KPAC_SOLV_JOB_REMOVE, "hello", &plan, "remove one user");
	expect_steps(&plan, 1, "library stays");
	check(step_at(&plan, 0, KPAC_SOLV_ACT_REMOVE, "hello", "1.0.0", "user"),
		"only hello leaves");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);

	/* A library the user installed by name is not an orphan. */
	pool = open_pool();
	check(kpac_solv_pool_add_installed(pool, &hello_old, 1) == 0, "user lib hello");
	check(kpac_solv_pool_add_installed(pool, &lib_user, 1) == 0, "user lib");
	plan_ok(pool, KPAC_SOLV_JOB_REMOVE, "hello", &plan, "keep user lib");
	expect_steps(&plan, 1, "user lib stays");
	check(step_at(&plan, 0, KPAC_SOLV_ACT_REMOVE, "hello", "1.0.0", "user"),
		"user library is not removed");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);

	/* An install does not sweep up an unrelated dependency. */
	kpac_solv_pkg extra = { "extra", "1", nullptr, &need_base, 1 };
	kpac_solv_pkg lone = { "lone", "1", "dependency", nullptr, 0 };
	pool = open_pool();
	check(kpac_solv_pool_add_installed(pool, &lone, 1) == 0, "unrelated dep");
	check(kpac_solv_pool_add_available(pool, &extra, 1) == 0, "extra");
	plan_ok(pool, KPAC_SOLV_JOB_INSTALL, "extra", &plan, "install leaves orphans");
	expect_steps(&plan, 1, "no sweep");
	check(step_at(&plan, 0, KPAC_SOLV_ACT_INSTALL, "extra", "1", "user"),
		"only extra");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);

	kpac_solv_pkg foo_old = { "foo", "1.0.0", "user", &need_base, 1 };
	pool = open_pool();
	check(kpac_solv_pool_add_installed(pool, &foo_old, 1) == 0, "foo installed");
	check(kpac_solv_pool_add_available(pool, &foo2, 1) == 0, "foo available");
	plan_ok(pool, KPAC_SOLV_JOB_UPDATE, "foo", &plan, "update foo");
	expect_steps(&plan, 1, "update foo");
	check(step_at(&plan, 0, KPAC_SOLV_ACT_UPGRADE, "foo", "2.0.0", "user"),
		"foo upgrades");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);

	/* A package revision sorts after the bare version: 7.1.3-1 after 7.1.3. */
	kpac_solv_pkg tel_old = { "telegram-desktop", "7.1.3", "user", &need_base, 1 };
	kpac_solv_pkg tel_rev = { "telegram-desktop", "7.1.3-1", nullptr, &need_base, 1 };
	pool = open_pool();
	check(kpac_solv_pool_add_installed(pool, &tel_old, 1) == 0, "telegram installed");
	check(kpac_solv_pool_add_available(pool, &tel_rev, 1) == 0, "telegram revision");
	plan_ok(pool, KPAC_SOLV_JOB_UPDATE, "telegram-desktop", &plan,
		"update telegram revision");
	expect_steps(&plan, 1, "telegram revision");
	check(step_at(&plan, 0, KPAC_SOLV_ACT_UPGRADE, "telegram-desktop",
		"7.1.3-1", "user"), "7.1.3-1 is newer");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);
	pool = open_pool();
	check(kpac_solv_pool_add_available(pool, &tel_old, 1) == 0, "both bare");
	check(kpac_solv_pool_add_available(pool, &tel_rev, 1) == 0, "both revision");
	plan_ok(pool, KPAC_SOLV_JOB_INSTALL, "telegram-desktop", &plan,
		"install newer telegram");
	expect_steps(&plan, 1, "install revision");
	check(step_at(&plan, 0, KPAC_SOLV_ACT_INSTALL, "telegram-desktop",
		"7.1.3-1", "user"), "install picks 7.1.3-1");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);

	/* The new foo needs a library the old one did not. */
	kpac_solv_dep foo3_deps[2];
	foo3_deps[0] = need_base;
	foo3_deps[1] = dep("requires", "libhello", "=", "1.0.0");
	kpac_solv_pkg foo3 = { "foo", "3.0.0", nullptr, foo3_deps, 2 };
	kpac_solv_pkg lib_plain = { "libhello", "1.0.0", nullptr, nullptr, 0 };
	pool = open_pool();
	check(kpac_solv_pool_add_installed(pool, &foo_old, 1) == 0, "foo for dep");
	check(kpac_solv_pool_add_available(pool, &foo3, 1) == 0, "foo 3");
	check(kpac_solv_pool_add_available(pool, &lib_plain, 1) == 0, "lib for foo");
	plan_ok(pool, KPAC_SOLV_JOB_UPDATE, "foo", &plan, "update pulls lib");
	expect_steps(&plan, 2, "update order");
	check(step_at(&plan, 0, KPAC_SOLV_ACT_INSTALL, "libhello", "1.0.0", "dependency"),
		"new dependency first");
	check(step_at(&plan, 1, KPAC_SOLV_ACT_UPGRADE, "foo", "3.0.0", "user"),
		"then foo");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);

	kpac_solv_pkg bar = { "bar", "1.0.0", "user", &need_base, 1 };
	pool = open_pool();
	check(kpac_solv_pool_add_installed(pool, &foo_old, 1) == 0, "all foo");
	check(kpac_solv_pool_add_installed(pool, &bar, 1) == 0, "all bar");
	check(kpac_solv_pool_add_available(pool, &foo2, 1) == 0, "all foo 2");
	check(kpac_solv_pool_add_available(pool, &bar, 1) == 0, "all bar same");
	plan_ok(pool, KPAC_SOLV_JOB_UPDATE, "*", &plan, "update all");
	expect_steps(&plan, 1, "update all");
	check(step_at(&plan, 0, KPAC_SOLV_ACT_UPGRADE, "foo", "2.0.0", "user"),
		"only foo is older");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);

	kpac_solv_dep clash = dep("conflicts", "beta", "=", "1");
	kpac_solv_pkg alpha = { "alpha", "1", nullptr, &clash, 1 };
	kpac_solv_pkg beta = { "beta", "1", "user", nullptr, 0 };
	pool = open_pool();
	check(kpac_solv_pool_add_installed(pool, &beta, 1) == 0, "beta");
	check(kpac_solv_pool_add_available(pool, &alpha, 1) == 0, "alpha");
	job.op = KPAC_SOLV_JOB_INSTALL;
	job.name = "alpha";
	check(kpac_solv_plan(pool, &job, &plan) == 0, "conflict solves");
	check(plan.nsteps == 0, "conflict changes nothing");
	check(plan.problems != nullptr && strstr(plan.problems, "conflict") != nullptr,
		"conflict sentence");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);

	kpac_solv_dep missing = dep("requires", "missing", "=", "1");
	kpac_solv_pkg lonely = { "lonely", "1", nullptr, &missing, 1 };
	pool = open_pool();
	check(kpac_solv_pool_add_available(pool, &lonely, 1) == 0, "lonely");
	job.op = KPAC_SOLV_JOB_INSTALL;
	job.name = "lonely";
	check(kpac_solv_plan(pool, &job, &plan) == 0, "missing solves");
	check(plan.nsteps == 0, "missing changes nothing");
	check(plan.problems != nullptr && plan.problems[0] != '\0', "missing sentence");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);

	/* Each requires the other. Both are installed; the plan does not fail. */
	kpac_solv_dep need_b = dep("requires", "b", "=", "1");
	kpac_solv_dep need_a = dep("requires", "a", "=", "1");
	kpac_solv_pkg pa = { "a", "1", nullptr, &need_b, 1 };
	kpac_solv_pkg pb = { "b", "1", nullptr, &need_a, 1 };
	pool = open_pool();
	check(kpac_solv_pool_add_available(pool, &pa, 1) == 0, "cycle a");
	check(kpac_solv_pool_add_available(pool, &pb, 1) == 0, "cycle b");
	plan_ok(pool, KPAC_SOLV_JOB_INSTALL, "a", &plan, "cycle");
	expect_steps(&plan, 2, "cycle steps");
	int saw_a = 0;
	int saw_b = 0;
	for (size_t i = 0; i < plan.nsteps; i++) {
		if (strcmp(plan.steps[i].name, "a") == 0)
			saw_a = 1;
		if (strcmp(plan.steps[i].name, "b") == 0)
			saw_b = 1;
	}
	check(saw_a && saw_b, "cycle installs both");
	kpac_solv_plan_free(&plan);
	kpac_solv_pool_free(pool);

	pool = open_pool();
	job.op = KPAC_SOLV_JOB_INSTALL;
	job.name = nullptr;
	check(kpac_solv_plan(pool, &job, &plan) == -1, "install needs a name");
	check(plan.steps == nullptr && plan.problems == nullptr, "bad job is empty");
	kpac_solv_dep bad_op = dep("requires", "kanso_base", "~", "1");
	kpac_solv_pkg bad = { "bad", "1", nullptr, &bad_op, 1 };
	check(kpac_solv_pool_add_available(pool, &bad, 1) == -1, "bad op");
	kpac_solv_pool_free(pool);
}

int
main(void)
{
	test_pool();
	test_plan();
	const char *pg = getenv("KANSO_TEST_PG");
	if (pg == nullptr || pg[0] == '\0') {
		printf("SKIP postgres\n");
		printf("ok\n");
		return 0;
	}
	if (run_pg(pg) != 0)
		return 1;
	if (run_pg_load(pg) != 0)
		return 1;
	printf("ok\n");
	return 0;
}
