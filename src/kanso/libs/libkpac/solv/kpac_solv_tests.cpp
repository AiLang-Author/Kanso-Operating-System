#include "kpac_solv.h"

#include <libpq-fe.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

int
main(void)
{
	test_pool();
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
