#include "kpac_solv.h"

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wc++20-compat"
#endif
#include <solv/pool.h>
#include <solv/problems.h>
#include <solv/repo.h>
#include <solv/solver.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <libpq-fe.h>

#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

namespace {

struct Pkg {
	std::string name;
	std::string evr;
	std::vector<const kpac_solv_dep *> deps;
};

int
rel_flags(const char *op)
{
	if (strcmp(op, "=") == 0)
		return REL_EQ;
	if (strcmp(op, ">=") == 0)
		return REL_EQ | REL_GT;
	if (strcmp(op, ">") == 0)
		return REL_GT;
	if (strcmp(op, "<=") == 0)
		return REL_EQ | REL_LT;
	if (strcmp(op, "<") == 0)
		return REL_LT;
	if (strcmp(op, "!=") == 0)
		return REL_GT | REL_LT;
	return 0;
}

Id
kind_key(const char *kind)
{
	if (strcmp(kind, "provides") == 0)
		return SOLVABLE_PROVIDES;
	if (strcmp(kind, "requires") == 0)
		return SOLVABLE_REQUIRES;
	if (strcmp(kind, "conflicts") == 0)
		return SOLVABLE_CONFLICTS;
	if (strcmp(kind, "replaces") == 0)
		return SOLVABLE_OBSOLETES;
	if (strcmp(kind, "supplements") == 0)
		return SOLVABLE_SUPPLEMENTS;
	return 0;
}

bool
field_ok(const char *s)
{
	return s != nullptr && s[0] != '\0';
}

bool
is_base_provide(const kpac_solv_dep *d)
{
	return strcmp(d->kind, "provides") == 0
		&& strcmp(d->name, "kanso_base") == 0
		&& strcmp(d->op, "=") == 0
		&& strcmp(d->version, "2026.4") == 0;
}

Pkg *
find_pkg(std::vector<Pkg> &pkgs, const char *name)
{
	for (size_t i = 0; i < pkgs.size(); i++) {
		if (pkgs[i].name == name)
			return &pkgs[i];
	}
	return nullptr;
}

char *
dup_text(const std::string &s)
{
	char *p = static_cast<char *>(malloc(s.size() + 1));
	if (p == nullptr)
		return nullptr;
	memcpy(p, s.data(), s.size());
	p[s.size()] = '\0';
	return p;
}

} // namespace

extern "C" int
kpac_solv_missing(const kpac_solv_dep *rows, size_t nrow, char **missing)
{
	if (missing == nullptr)
		return -1;
	*missing = nullptr;
	if (nrow > 0 && rows == nullptr)
		return -1;

	std::vector<Pkg> pkgs;
	/* A second solvable named kanso_base makes VERIFY fail, so the
	   virtual row is skipped when the table already provides it or
	   already has that package. */
	bool have_base = false;
	for (size_t i = 0; i < nrow; i++) {
		const kpac_solv_dep *d = &rows[i];
		if (!field_ok(d->package) || !field_ok(d->kind) || !field_ok(d->name)
			|| !field_ok(d->op) || !field_ok(d->version))
			return -1;
		if (rel_flags(d->op) == 0 || kind_key(d->kind) == 0)
			return -1;
		if (strcmp(d->package, "kanso_base") == 0 || is_base_provide(d))
			have_base = true;
		Pkg *pkg = find_pkg(pkgs, d->package);
		if (pkg == nullptr) {
			pkgs.push_back(Pkg());
			pkg = &pkgs.back();
			pkg->name = d->package;
			pkg->evr = "0";
		}
		pkg->deps.push_back(d);
		if (strcmp(d->kind, "provides") == 0 && strcmp(d->op, "=") == 0
			&& strcmp(d->name, d->package) == 0)
			pkg->evr = d->version;
	}

	Pool *pool = pool_create();
	if (pool == nullptr)
		return -1;
	Repo *repo = repo_create(pool, "installed");
	if (repo == nullptr) {
		pool_free(pool);
		return -1;
	}

	if (!have_base) {
		Id id = repo_add_solvable(repo);
		Solvable *s = pool_id2solvable(pool, id);
		s->name = pool_str2id(pool, "kanso_base", 1);
		s->evr = pool_str2id(pool, "2026.4", 1);
		s->arch = pool_str2id(pool, "x86_64", 1);
		repo_add_idarray(repo, id, SOLVABLE_PROVIDES,
			pool_rel2id(pool, s->name, s->evr, REL_EQ, 1));
	}

	for (size_t i = 0; i < pkgs.size(); i++) {
		Id id = repo_add_solvable(repo);
		Solvable *s = pool_id2solvable(pool, id);
		s->name = pool_str2id(pool, pkgs[i].name.c_str(), 1);
		s->evr = pool_str2id(pool, pkgs[i].evr.c_str(), 1);
		s->arch = pool_str2id(pool, "x86_64", 1);
		for (size_t d = 0; d < pkgs[i].deps.size(); d++) {
			const kpac_solv_dep *dep = pkgs[i].deps[d];
			Id name = pool_str2id(pool, dep->name, 1);
			Id ver = pool_str2id(pool, dep->version, 1);
			Id rel = pool_rel2id(pool, name, ver, rel_flags(dep->op), 1);
			repo_add_idarray(repo, id, kind_key(dep->kind), rel);
		}
	}

	repo_internalize(repo);
	pool_set_installed(pool, repo);
	pool_createwhatprovides(pool);
	Solver *solv = solver_create(pool);
	if (solv == nullptr) {
		pool_free(pool);
		return -1;
	}
	Queue job;
	queue_init(&job);
	queue_push2(&job, SOLVER_VERIFY | SOLVER_SOLVABLE_ALL, 0);
	solver_solve(solv, &job);

	std::string text;
	unsigned n = solver_problem_count(solv);
	for (unsigned i = 1; i <= n; i++) {
		const char *line = solver_problem2str(solv, (Id)i);
		if (line == nullptr)
			continue;
		if (!text.empty())
			text.push_back('\n');
		text += line;
	}
	queue_free(&job);
	solver_free(solv);
	pool_free(pool);

	*missing = dup_text(text);
	if (*missing == nullptr)
		return -1;
	return 0;
}

extern "C" int
kpac_solv_ensure_base(PGconn *conn)
{
	if (conn == nullptr)
		return -1;
	static const char *kSql[] = {
		"INSERT INTO packages (name, display_name, version, installed, installed_by, has_binary) "
		"VALUES ('kanso_base', 'Kanso base', '2026.4', true, 'system', false) "
		"ON CONFLICT (name) DO NOTHING",
		"INSERT INTO package_resolvables (package_name, scope, kind, name, op, version) "
		"VALUES ('kanso_base', 'system', 'provides', 'kanso_base', '=', '2026.4') "
		"ON CONFLICT DO NOTHING"
	};
	for (size_t i = 0; i < 2; i++) {
		PGresult *r = PQexec(conn, kSql[i]);
		if (r == nullptr || PQresultStatus(r) != PGRES_COMMAND_OK) {
			if (r != nullptr)
				PQclear(r);
			return -1;
		}
		PQclear(r);
	}
	return 0;
}

extern "C" int
kpac_solv_report(PGconn *conn, char **missing)
{
	if (missing == nullptr)
		return -1;
	*missing = nullptr;
	if (kpac_solv_ensure_base(conn) != 0)
		return -1;
	PGresult *r = PQexec(conn,
		"SELECT package_name, kind, name, op, version "
		"FROM package_resolvables WHERE scope = 'system' "
		"ORDER BY package_name, kind, name, op, version");
	if (r == nullptr || PQresultStatus(r) != PGRES_TUPLES_OK) {
		if (r != nullptr)
			PQclear(r);
		return -1;
	}
	int n = PQntuples(r);
	std::vector<kpac_solv_dep> rows((size_t)n);
	for (int i = 0; i < n; i++) {
		rows[(size_t)i].package = PQgetvalue(r, i, 0);
		rows[(size_t)i].kind = PQgetvalue(r, i, 1);
		rows[(size_t)i].name = PQgetvalue(r, i, 2);
		rows[(size_t)i].op = PQgetvalue(r, i, 3);
		rows[(size_t)i].version = PQgetvalue(r, i, 4);
	}
	int rc = kpac_solv_missing(rows.empty() ? nullptr : rows.data(),
		(size_t)n, missing);
	PQclear(r);
	return rc;
}
