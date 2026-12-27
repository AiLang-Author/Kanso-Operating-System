#include "kpac_solv.h"

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wc++20-compat"
#endif
#include <solv/evr.h>
#include <solv/pool.h>
#include <solv/poolid.h>
#include <solv/problems.h>
#include <solv/queue.h>
#include <solv/repo.h>
#include <solv/solver.h>
#include <solv/transaction.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <libpq-fe.h>

#include <errno.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <utility>
#include <vector>

struct kpac_solv_pool {
	Pool *pool;
	Repo *installed;
	Repo *available;
	Id base;
	int whatprovides;
	/* Installed solvable id and why it is installed. */
	std::vector<std::pair<Id, std::string>> reasons;
};

namespace {

const char kBasePath[] = "/usr/share/kanso/base-provides";
const char kBaseName[] = "kanso_base";
const char kBaseVersion[] = "2026.4";
const char kReasonUser[] = "user";
const char kReasonDep[] = "dependency";
const char kReasonOrphan[] = "nothing else uses it";

struct BaseProvide {
	std::string name;
	std::string op;
	std::string version;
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

const char *
reason_for_name(const kpac_solv_pool *kp, const char *name)
{
	Pool *pool = kp->pool;
	for (size_t i = 0; i < kp->reasons.size(); i++) {
		Solvable *s = pool_id2solvable(pool, kp->reasons[i].first);
		if (s != nullptr && strcmp(pool_id2str(pool, s->name), name) == 0)
			return kp->reasons[i].second.c_str();
	}
	return nullptr;
}

bool
have_installed_name(const kpac_solv_pool *kp, const char *name)
{
	return reason_for_name(kp, name) != nullptr;
}

bool
have_available(const kpac_solv_pool *kp, const char *name, const char *version)
{
	Pool *pool = kp->pool;
	Id nid = pool_str2id(pool, name, 0);
	Id evid = pool_str2id(pool, version, 0);
	if (nid == 0 || evid == 0)
		return false;
	for (Id p = kp->available->start; p < kp->available->end; p++) {
		Solvable *s = pool_id2solvable(pool, p);
		if (s->repo == kp->available && s->name == nid && s->evr == evid)
			return true;
	}
	return false;
}

int
deps_ok(const kpac_solv_dep *deps, size_t n)
{
	if (n > 0 && deps == nullptr)
		return 0;
	for (size_t i = 0; i < n; i++) {
		if (!field_ok(deps[i].kind) || !field_ok(deps[i].name)
			|| !field_ok(deps[i].op) || !field_ok(deps[i].version))
			return 0;
		if (rel_flags(deps[i].op) == 0 || kind_key(deps[i].kind) == 0)
			return 0;
	}
	return 1;
}

Id
add_solvable(kpac_solv_pool *kp, Repo *repo, const char *name,
	const char *version, const kpac_solv_dep *deps, size_t ndeps)
{
	Pool *pool = kp->pool;
	Id id = repo_add_solvable(repo);
	if (id == 0)
		return 0;
	Solvable *s = pool_id2solvable(pool, id);
	s->name = pool_str2id(pool, name, 1);
	s->evr = pool_str2id(pool, version, 1);
	s->arch = pool_str2id(pool, "x86_64", 1);
	/* libsolv only indexes a solvable that has a provides offset.
	   The package name at this version is that provide. */
	repo_add_idarray(repo, id, SOLVABLE_PROVIDES,
		pool_rel2id(pool, s->name, s->evr, REL_EQ, 1));
	for (size_t i = 0; i < ndeps; i++) {
		Id depname = pool_str2id(pool, deps[i].name, 1);
		Id depver = pool_str2id(pool, deps[i].version, 1);
		Id rel = pool_rel2id(pool, depname, depver, rel_flags(deps[i].op), 1);
		repo_add_idarray(repo, id, kind_key(deps[i].kind), rel);
	}
	return id;
}

int
add_fallback_base(kpac_solv_pool *kp)
{
	if (kp->base != 0)
		return 0;
	Id id = add_solvable(kp, kp->installed, kBaseName, kBaseVersion,
		nullptr, 0);
	if (id == 0)
		return -1;
	Pool *pool = kp->pool;
	Solvable *s = pool_id2solvable(pool, id);
	Id rel = pool_rel2id(pool, s->name, s->evr, REL_EQ, 1);
	repo_add_idarray(kp->installed, id, SOLVABLE_PROVIDES, rel);
	kp->base = id;
	return 0;
}

void
trim_line(char *s)
{
	size_t n = strlen(s);
	while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' '
		|| s[n - 1] == '\t')) {
		s[--n] = '\0';
	}
	char *start = s;
	while (*start == ' ' || *start == '\t')
		start++;
	if (start != s)
		memmove(s, start, strlen(start) + 1);
}

/* A base-provides line is "kanso_base = <version>" or a bare "so:<soname>".
   A bare soname is the same provide the packages record as "= 0". */
int
parse_base_line(char *line, std::vector<BaseProvide> *out, std::string *base_ver)
{
	trim_line(line);
	if (line[0] == '\0')
		return 0;
	char *fields[4];
	int n = 0;
	char *tok = strtok(line, " \t");
	while (tok != nullptr) {
		if (n == 4)
			return -1;
		fields[n++] = tok;
		tok = strtok(nullptr, " \t");
	}
	BaseProvide prov;
	if (n == 1) {
		prov.name = fields[0];
		prov.op = "=";
		prov.version = "0";
	} else if (n == 3) {
		if (rel_flags(fields[1]) == 0 || fields[2][0] == '\0')
			return -1;
		prov.name = fields[0];
		prov.op = fields[1];
		prov.version = fields[2];
		if (prov.name == kBaseName && prov.op == "=")
			*base_ver = prov.version;
	} else {
		return -1;
	}
	if (prov.name.empty())
		return -1;
	out->push_back(prov);
	return 0;
}

int
read_base_file(FILE *fp, std::vector<BaseProvide> *out, std::string *base_ver)
{
	char buf[1024];
	while (fgets(buf, sizeof(buf), fp) != nullptr) {
		if (strchr(buf, '\n') == nullptr && !feof(fp))
			return -1;
		if (parse_base_line(buf, out, base_ver) != 0)
			return -1;
	}
	if (ferror(fp))
		return -1;
	if (out->empty())
		return -1;
	return 0;
}

int
apply_base(kpac_solv_pool *kp, const std::vector<BaseProvide> &provs,
	const std::string &base_ver)
{
	const char *ver = base_ver.empty() ? kBaseVersion : base_ver.c_str();
	Id id = add_solvable(kp, kp->installed, kBaseName, ver, nullptr, 0);
	if (id == 0)
		return -1;
	Pool *pool = kp->pool;
	bool saw_self = false;
	for (size_t i = 0; i < provs.size(); i++) {
		Id name = pool_str2id(pool, provs[i].name.c_str(), 1);
		Id version = pool_str2id(pool, provs[i].version.c_str(), 1);
		Id rel = pool_rel2id(pool, name, version, rel_flags(provs[i].op.c_str()), 1);
		repo_add_idarray(kp->installed, id, SOLVABLE_PROVIDES, rel);
		if (provs[i].name == kBaseName)
			saw_self = true;
	}
	if (!saw_self) {
		Solvable *s = pool_id2solvable(pool, id);
		Id rel = pool_rel2id(pool, s->name, s->evr, REL_EQ, 1);
		repo_add_idarray(kp->installed, id, SOLVABLE_PROVIDES, rel);
	}
	kp->base = id;
	return 0;
}

int
add_packages(kpac_solv_pool *kp, Repo *repo, const kpac_solv_pkg *pkgs,
	size_t n, int installed)
{
	if (kp == nullptr || kp->pool == nullptr)
		return -1;
	if (n > 0 && pkgs == nullptr)
		return -1;
	for (size_t i = 0; i < n; i++) {
		if (!field_ok(pkgs[i].name) || !field_ok(pkgs[i].version))
			return -1;
		if (!deps_ok(pkgs[i].deps, pkgs[i].ndeps))
			return -1;
		if (strcmp(pkgs[i].name, kBaseName) == 0)
			return -1;
		if (installed && have_installed_name(kp, pkgs[i].name))
			return -1;
		if (!installed && have_available(kp, pkgs[i].name, pkgs[i].version))
			return -1;
		for (size_t j = 0; j < i; j++) {
			if (strcmp(pkgs[j].name, pkgs[i].name) != 0)
				continue;
			if (installed || strcmp(pkgs[j].version, pkgs[i].version) == 0)
				return -1;
		}
	}
	for (size_t i = 0; i < n; i++) {
		Id id = add_solvable(kp, repo, pkgs[i].name, pkgs[i].version,
			pkgs[i].deps, pkgs[i].ndeps);
		if (id == 0)
			return -1;
		if (installed) {
			const char *why = kReasonUser;
			if (pkgs[i].install_reason != nullptr
				&& strcmp(pkgs[i].install_reason, kReasonDep) == 0)
				why = kReasonDep;
			kp->reasons.push_back(std::make_pair(id, std::string(why)));
		}
	}
	return 0;
}

void
prepare_pool(kpac_solv_pool *kp)
{
	repo_internalize(kp->installed);
	repo_internalize(kp->available);
	if (kp->whatprovides) {
		pool_freewhatprovides(kp->pool);
		kp->whatprovides = 0;
	}
	pool_createwhatprovides(kp->pool);
	kp->whatprovides = 1;
}

int
job_how(const kpac_solv_job *job, int *how, int *all)
{
	*all = 0;
	if (job->op == KPAC_SOLV_JOB_INSTALL) {
		if (!field_ok(job->name) || strcmp(job->name, "*") == 0)
			return -1;
		*how = SOLVER_INSTALL | SOLVER_SOLVABLE_NAME | SOLVER_FORCEBEST;
		return 0;
	}
	if (job->op == KPAC_SOLV_JOB_REMOVE) {
		if (!field_ok(job->name) || strcmp(job->name, "*") == 0)
			return -1;
		*how = SOLVER_ERASE | SOLVER_SOLVABLE_NAME | SOLVER_CLEANDEPS;
		return 0;
	}
	if (job->op == KPAC_SOLV_JOB_UPDATE) {
		*how = SOLVER_UPDATE | SOLVER_SOLVABLE_NAME | SOLVER_CLEANDEPS
			| SOLVER_FORCEBEST;
		if (job->name == nullptr || strcmp(job->name, "*") == 0) {
			*all = 1;
			*how = SOLVER_UPDATE | SOLVER_SOLVABLE_ALL | SOLVER_CLEANDEPS
				| SOLVER_FORCEBEST;
		} else if (job->name[0] == '\0') {
			return -1;
		}
		return 0;
	}
	return -1;
}

int
action_for(Id type)
{
	if (type == SOLVER_TRANSACTION_INSTALL
		|| type == SOLVER_TRANSACTION_MULTIINSTALL)
		return KPAC_SOLV_ACT_INSTALL;
	if (type == SOLVER_TRANSACTION_UPGRADE
		|| type == SOLVER_TRANSACTION_DOWNGRADE)
		return KPAC_SOLV_ACT_UPGRADE;
	if (type == SOLVER_TRANSACTION_ERASE)
		return KPAC_SOLV_ACT_REMOVE;
	return 0;
}

int
job_names(const kpac_solv_job *jobs, size_t njobs, int op, const char *name)
{
	for (size_t i = 0; i < njobs; i++) {
		if (jobs[i].op != op || jobs[i].name == nullptr)
			continue;
		if (strcmp(jobs[i].name, name) == 0)
			return 1;
	}
	return 0;
}

const char *
step_reason(const kpac_solv_pool *kp, const kpac_solv_job *jobs, size_t njobs,
	int action, const char *name)
{
	if (action == KPAC_SOLV_ACT_REMOVE) {
		if (job_names(jobs, njobs, KPAC_SOLV_JOB_REMOVE, name))
			return kReasonUser;
		return kReasonOrphan;
	}
	if (action == KPAC_SOLV_ACT_INSTALL
		&& job_names(jobs, njobs, KPAC_SOLV_JOB_INSTALL, name))
		return kReasonUser;
	const char *prior = reason_for_name(kp, name);
	if (prior != nullptr)
		return prior;
	return kReasonDep;
}

std::string
problem_text(Solver *solv)
{
	std::string text;
	unsigned n = solver_problem_count(solv);
	for (unsigned i = 1; i <= n; i++) {
		const char *line = solver_problem2str(solv, (Id)i);
		if (line == nullptr || line[0] == '\0')
			continue;
		if (!text.empty())
			text.push_back('\n');
		text += line;
	}
	return text;
}

int
fill_plan(kpac_solv_result *plan, const std::vector<kpac_solv_step> &src,
	const std::string &problems)
{
	memset(plan, 0, sizeof(*plan));
	plan->problems = dup_text(problems);
	if (plan->problems == nullptr)
		return -1;
	if (src.empty())
		return 0;
	plan->steps = static_cast<kpac_solv_step *>(
		calloc(src.size(), sizeof(kpac_solv_step)));
	if (plan->steps == nullptr) {
		kpac_solv_plan_free(plan);
		return -1;
	}
	plan->nsteps = src.size();
	for (size_t i = 0; i < src.size(); i++) {
		plan->steps[i].action = src[i].action;
		plan->steps[i].name = dup_text(src[i].name);
		plan->steps[i].version = dup_text(src[i].version);
		plan->steps[i].reason = dup_text(src[i].reason);
		if (plan->steps[i].name == nullptr || plan->steps[i].version == nullptr
			|| plan->steps[i].reason == nullptr) {
			kpac_solv_plan_free(plan);
			return -1;
		}
	}
	return 0;
}

} // namespace

extern "C" kpac_solv_pool *
kpac_solv_pool_create(void)
{
	kpac_solv_pool *kp = new (std::nothrow) kpac_solv_pool();
	if (kp == nullptr)
		return nullptr;
	kp->pool = nullptr;
	kp->installed = nullptr;
	kp->available = nullptr;
	kp->base = 0;
	kp->whatprovides = 0;
	kp->pool = pool_create();
	if (kp->pool == nullptr) {
		delete kp;
		return nullptr;
	}
	kp->installed = repo_create(kp->pool, "installed");
	kp->available = repo_create(kp->pool, "available");
	if (kp->installed == nullptr || kp->available == nullptr) {
		pool_free(kp->pool);
		delete kp;
		return nullptr;
	}
	pool_set_installed(kp->pool, kp->installed);
	return kp;
}

extern "C" void
kpac_solv_pool_free(kpac_solv_pool *pool)
{
	if (pool == nullptr)
		return;
	if (pool->pool != nullptr) {
		if (pool->whatprovides)
			pool_freewhatprovides(pool->pool);
		pool_free(pool->pool);
	}
	delete pool;
}

extern "C" int
kpac_solv_pool_load_base(kpac_solv_pool *pool, const char *path)
{
	if (pool == nullptr || pool->pool == nullptr)
		return -1;
	if (pool->base != 0)
		return -1;
	if (path != nullptr && path[0] == '\0')
		return -1;
	const char *use = path != nullptr ? path : kBasePath;
	FILE *fp = fopen(use, "r");
	if (fp == nullptr) {
		if (errno == ENOENT)
			return add_fallback_base(pool);
		return -1;
	}
	std::vector<BaseProvide> provs;
	std::string base_ver;
	int rc = read_base_file(fp, &provs, &base_ver);
	fclose(fp);
	if (rc != 0)
		return -1;
	return apply_base(pool, provs, base_ver);
}

extern "C" int
kpac_solv_pool_add_installed(kpac_solv_pool *pool, const kpac_solv_pkg *pkgs,
	size_t n)
{
	if (pool == nullptr)
		return -1;
	return add_packages(pool, pool->installed, pkgs, n, 1);
}

extern "C" int
kpac_solv_pool_add_available(kpac_solv_pool *pool, const kpac_solv_pkg *pkgs,
	size_t n)
{
	if (pool == nullptr)
		return -1;
	return add_packages(pool, pool->available, pkgs, n, 0);
}

extern "C" int
kpac_solv_pool_load_installed(kpac_solv_pool *pool, PGconn *conn)
{
	if (pool == nullptr || conn == nullptr)
		return -1;
	PGresult *pkgs = PQexec(conn,
		"SELECT name, COALESCE(version, '0'), "
		"COALESCE(install_reason, 'user') "
		"FROM packages "
		"WHERE installed IS TRUE AND name <> 'kanso_base' "
		"ORDER BY name");
	if (pkgs == nullptr || PQresultStatus(pkgs) != PGRES_TUPLES_OK) {
		if (pkgs != nullptr)
			PQclear(pkgs);
		return -1;
	}
	PGresult *deps = PQexec(conn,
		"SELECT r.package_name, r.kind, r.name, r.op, r.version "
		"FROM package_resolvables r "
		"JOIN packages p ON p.name = r.package_name "
		"WHERE p.installed IS TRUE AND p.name <> 'kanso_base' "
		"AND r.scope = 'system' "
		"ORDER BY r.package_name, r.kind, r.name, r.op, r.version");
	if (deps == nullptr || PQresultStatus(deps) != PGRES_TUPLES_OK) {
		if (deps != nullptr)
			PQclear(deps);
		PQclear(pkgs);
		return -1;
	}

	int np = PQntuples(pkgs);
	int nd = PQntuples(deps);
	std::vector<kpac_solv_pkg> rows((size_t)np);
	std::vector<std::vector<kpac_solv_dep>> dep_rows((size_t)np);
	for (int i = 0; i < np; i++) {
		rows[(size_t)i].name = PQgetvalue(pkgs, i, 0);
		rows[(size_t)i].version = PQgetvalue(pkgs, i, 1);
		rows[(size_t)i].install_reason = PQgetvalue(pkgs, i, 2);
		rows[(size_t)i].deps = nullptr;
		rows[(size_t)i].ndeps = 0;
	}
	for (int i = 0; i < np; i++) {
		const char *name = rows[(size_t)i].name;
		for (int j = 0; j < nd; j++) {
			if (strcmp(PQgetvalue(deps, j, 0), name) != 0)
				continue;
			kpac_solv_dep dep;
			dep.package = name;
			dep.kind = PQgetvalue(deps, j, 1);
			dep.name = PQgetvalue(deps, j, 2);
			dep.op = PQgetvalue(deps, j, 3);
			dep.version = PQgetvalue(deps, j, 4);
			dep_rows[(size_t)i].push_back(dep);
		}
		if (!dep_rows[(size_t)i].empty()) {
			rows[(size_t)i].deps = dep_rows[(size_t)i].data();
			rows[(size_t)i].ndeps = dep_rows[(size_t)i].size();
		}
	}
	int rc = add_packages(pool, pool->installed,
		rows.empty() ? nullptr : rows.data(), (size_t)np, 1);
	PQclear(deps);
	PQclear(pkgs);
	return rc;
}

extern "C" int
kpac_solv_plan_jobs(kpac_solv_pool *pool, const kpac_solv_job *jobs,
	size_t njobs, kpac_solv_result *plan)
{
	if (plan == nullptr)
		return -1;
	memset(plan, 0, sizeof(*plan));
	if (pool == nullptr || pool->pool == nullptr || jobs == nullptr
		|| njobs < 1)
		return -1;
	if (pool->base == 0 && add_fallback_base(pool) != 0)
		return -1;

	int how = 0;
	int all = 0;
	int op = jobs[0].op;
	for (size_t i = 0; i < njobs; i++) {
		if (jobs[i].op != op)
			return -1;
		int one_how = 0;
		int one_all = 0;
		if (job_how(&jobs[i], &one_how, &one_all) != 0)
			return -1;
		if (i == 0) {
			how = one_how;
			all = one_all;
		} else if (one_how != how || one_all != 0 || all != 0)
			return -1;
	}
	if (op == KPAC_SOLV_JOB_UPDATE && njobs != 1)
		return -1;

	prepare_pool(pool);
	Solver *solv = solver_create(pool->pool);
	if (solv == nullptr)
		return -1;
	/* A dependency nothing needs any more stays put unless this job
	   asked to clean dependencies. User packages are never orphans. */
	solver_set_flag(solv, SOLVER_FLAG_KEEP_ORPHANS, 1);
	solver_set_flag(solv, SOLVER_FLAG_ALLOW_UNINSTALL, 0);

	Queue work;
	queue_init(&work);
	queue_push2(&work, SOLVER_LOCK | SOLVER_SOLVABLE, pool->base);
	for (size_t i = 0; i < pool->reasons.size(); i++) {
		if (pool->reasons[i].second == kReasonUser) {
			queue_push2(&work, SOLVER_USERINSTALLED | SOLVER_SOLVABLE,
				pool->reasons[i].first);
		}
	}
	if (all)
		queue_push2(&work, how, 0);
	else {
		for (size_t i = 0; i < njobs; i++) {
			queue_push2(&work, how,
				pool_str2id(pool->pool, jobs[i].name, 1));
		}
	}

	int solved = solver_solve(solv, &work);
	if (solved != 0) {
		std::string text = problem_text(solv);
		queue_free(&work);
		solver_free(solv);
		if (text.empty())
			text = "the packages cannot be installed together";
		return fill_plan(plan, std::vector<kpac_solv_step>(), text);
	}

	Transaction *trans = solver_create_transaction(solv);
	if (trans == nullptr) {
		queue_free(&work);
		solver_free(solv);
		return -1;
	}
	transaction_order(trans, 0);

	std::vector<kpac_solv_step> steps;
	for (int i = 0; i < trans->steps.count; i++) {
		Id p = trans->steps.elements[i];
		if (p <= 0)
			continue;
		Id type = transaction_type(trans, p, SOLVER_TRANSACTION_SHOW_ACTIVE);
		int action = action_for(type);
		if (action == 0)
			continue;
		Solvable *s = pool_id2solvable(pool->pool, p);
		if (s->name == 0)
			continue;
		const char *name = pool_id2str(pool->pool, s->name);
		const char *version = pool_id2str(pool->pool, s->evr);
		if (strcmp(name, kBaseName) == 0)
			continue;
		kpac_solv_step step;
		step.action = action;
		step.name = dup_text(name);
		step.version = dup_text(version != nullptr ? version : "");
		step.reason = dup_text(step_reason(pool, jobs, njobs, action, name));
		if (step.name == nullptr || step.version == nullptr
			|| step.reason == nullptr) {
			free(step.name);
			free(step.version);
			free(step.reason);
			for (size_t k = 0; k < steps.size(); k++) {
				free(steps[k].name);
				free(steps[k].version);
				free(steps[k].reason);
			}
			transaction_free(trans);
			queue_free(&work);
			solver_free(solv);
			return -1;
		}
		steps.push_back(step);
	}
	transaction_free(trans);
	queue_free(&work);
	solver_free(solv);
	int rc = fill_plan(plan, steps, "");
	for (size_t i = 0; i < steps.size(); i++) {
		free(steps[i].name);
		free(steps[i].version);
		free(steps[i].reason);
	}
	return rc;
}

extern "C" int
kpac_solv_plan(kpac_solv_pool *pool, const kpac_solv_job *job,
	kpac_solv_result *plan)
{
	if (job == nullptr)
		return kpac_solv_plan_jobs(pool, nullptr, 0, plan);
	return kpac_solv_plan_jobs(pool, job, 1, plan);
}

extern "C" void
kpac_solv_plan_free(kpac_solv_result *plan)
{
	if (plan == nullptr)
		return;
	if (plan->steps != nullptr) {
		for (size_t i = 0; i < plan->nsteps; i++) {
			free(plan->steps[i].name);
			free(plan->steps[i].version);
			free(plan->steps[i].reason);
		}
		free(plan->steps);
	}
	free(plan->problems);
	plan->steps = nullptr;
	plan->problems = nullptr;
	plan->nsteps = 0;
}

extern "C" int
kpac_solv_version_newer(const char *installed, const char *candidate)
{
	if (installed == nullptr || candidate == nullptr || installed[0] == '\0'
		|| candidate[0] == '\0')
		return 0;
	Pool *pool = pool_create();
	if (pool == nullptr)
		return 0;
	int cmp = pool_evrcmp_str(pool, installed, candidate, EVRCMP_COMPARE);
	pool_free(pool);
	return cmp < 0 ? 1 : 0;
}
