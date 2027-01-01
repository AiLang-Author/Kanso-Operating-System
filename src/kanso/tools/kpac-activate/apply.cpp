/*
 * One PLAN or APPLY request. The catalog is not read. The pool is the
 * verified files, the installed rows, and the base list.
 * kpac_activate commits each package on its own, so a later failure
 * deactivates the packages this request installed and deletes rows
 * that did not exist before it.
 */

#include "activate_req.h"
#include "kpac_fetch.h"

#include "kpac_solv.h"
#include "kpac_vfs.h"

#include <libpq-fe.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/stat.h>

#include <string>
#include <vector>

static_assert(KPAC_REQ_JOB_INSTALL == KPAC_SOLV_JOB_INSTALL, "install job");
static_assert(KPAC_REQ_JOB_REMOVE == KPAC_SOLV_JOB_REMOVE, "remove job");
static_assert(KPAC_REQ_JOB_UPDATE == KPAC_SOLV_JOB_UPDATE, "update job");

static const char kBaseFile[] = "/usr/share/kanso/base-provides";

static int
unsigned_allowed(void)
{
#ifdef KPAC_TEST_UNSIGNED
	return 1;
#else
	return 0;
#endif
}

static void
set_error(char *reply, size_t cap, const char *sentence)
{
	if (reply == nullptr || cap == 0)
		return;
	if (sentence == nullptr || sentence[0] == '\0')
		sentence = "the install failed";
	snprintf(reply, cap, "ERROR %s\n", sentence);
}

static const char *
kind_word(uint8_t kind)
{
	switch (kind) {
	case 1:
		return "provides";
	case 2:
		return "requires";
	case 3:
		return "conflicts";
	case 4:
		return "replaces";
	case 5:
		return "supplements";
	default:
		return nullptr;
	}
}

static const char *
op_word(uint8_t op)
{
	switch (op) {
	case 1:
		return "=";
	case 2:
		return ">=";
	case 3:
		return ">";
	case 4:
		return "<=";
	case 5:
		return "<";
	case 6:
		return "!=";
	default:
		return nullptr;
	}
}

static const char *
act_word(int action)
{
	if (action == KPAC_SOLV_ACT_INSTALL)
		return "install";
	if (action == KPAC_SOLV_ACT_UPGRADE)
		return "upgrade";
	if (action == KPAC_SOLV_ACT_REMOVE)
		return "remove";
	return nullptr;
}

static int
cmp_seg(const char *a, size_t an, const char *b, size_t bn)
{
	int a_num = an > 0;
	int b_num = bn > 0;
	for (size_t i = 0; i < an; i++) {
		if (a[i] < '0' || a[i] > '9')
			a_num = 0;
	}
	for (size_t i = 0; i < bn; i++) {
		if (b[i] < '0' || b[i] > '9')
			b_num = 0;
	}
	if (a_num && b_num) {
		size_t as = 0;
		size_t bs = 0;
		while (as < an && a[as] == '0')
			as++;
		while (bs < bn && b[bs] == '0')
			bs++;
		size_t al = an - as;
		size_t bl = bn - bs;
		if (al != bl)
			return al < bl ? -1 : 1;
		if (al == 0)
			return 0;
		int c = memcmp(a + as, b + bs, al);
		if (c < 0)
			return -1;
		if (c > 0)
			return 1;
		return 0;
	}
	size_t n = an < bn ? an : bn;
	int c = memcmp(a, b, n);
	if (c < 0)
		return -1;
	if (c > 0)
		return 1;
	if (an == bn)
		return 0;
	return an < bn ? -1 : 1;
}

static int
cmp_ver(const char *a, const char *b)
{
	if (a == nullptr)
		a = "";
	if (b == nullptr)
		b = "";
	while (*a != '\0' || *b != '\0') {
		const char *ae = a;
		const char *be = b;
		while (*ae != '\0' && *ae != '.')
			ae++;
		while (*be != '\0' && *be != '.')
			be++;
		int c = cmp_seg(a, (size_t)(ae - a), b, (size_t)(be - b));
		if (c != 0)
			return c;
		a = *ae == '.' ? ae + 1 : ae;
		b = *be == '.' ? be + 1 : be;
	}
	return 0;
}

static int
op_holds(const char *op, int cmp)
{
	if (strcmp(op, "=") == 0)
		return cmp == 0;
	if (strcmp(op, ">=") == 0)
		return cmp >= 0;
	if (strcmp(op, ">") == 0)
		return cmp > 0;
	if (strcmp(op, "<=") == 0)
		return cmp <= 0;
	if (strcmp(op, "<") == 0)
		return cmp < 0;
	if (strcmp(op, "!=") == 0)
		return cmp != 0;
	return 0;
}

struct Prov {
	std::string name;
	std::string op;
	std::string version;
};

static int
prov_satisfies(const Prov &p, const char *op, const char *version)
{
	if (p.op == "=")
		return op_holds(op, cmp_ver(p.version.c_str(), version));
	return p.op == op && p.version == version;
}

static void
add_prov(std::vector<Prov> *out, const char *name, const char *op,
	const char *version)
{
	if (name == nullptr || name[0] == '\0' || op == nullptr
		|| version == nullptr)
		return;
	Prov p;
	p.name = name;
	p.op = op;
	p.version = version;
	out->push_back(p);
}

static int
read_base_provs(std::vector<Prov> *out)
{
	FILE *fp = fopen(kBaseFile, "r");
	if (fp == nullptr)
		return -1;
	char buf[1024];
	int any = 0;
	while (fgets(buf, sizeof(buf), fp) != nullptr) {
		if (strchr(buf, '\n') == nullptr && !feof(fp)) {
			fclose(fp);
			return -1;
		}
		size_t n = strlen(buf);
		while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'
				|| buf[n - 1] == ' ' || buf[n - 1] == '\t'))
			buf[--n] = '\0';
		char *s = buf;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == '\0')
			continue;
		char *fields[3];
		int nf = 0;
		char *tok = s;
		while (tok != nullptr && nf < 3) {
			while (*tok == ' ' || *tok == '\t')
				tok++;
			if (*tok == '\0')
				break;
			fields[nf++] = tok;
			char *sp = tok;
			while (*sp != '\0' && *sp != ' ' && *sp != '\t')
				sp++;
			if (*sp == '\0')
				tok = nullptr;
			else {
				*sp = '\0';
				tok = sp + 1;
			}
		}
		if (tok != nullptr) {
			while (*tok == ' ' || *tok == '\t')
				tok++;
			if (*tok != '\0') {
				fclose(fp);
				return -1;
			}
		}
		if (nf == 1)
			add_prov(out, fields[0], "=", "0");
		else if (nf == 3)
			add_prov(out, fields[0], fields[1], fields[2]);
		else {
			fclose(fp);
			return -1;
		}
		any = 1;
	}
	int err = ferror(fp);
	fclose(fp);
	if (err != 0 || !any)
		return -1;
	return 0;
}

static int
load_offer_provs(PGconn *conn, kpac **pkgs, int npkgs, std::vector<Prov> *out)
{
	if (read_base_provs(out) != 0)
		add_prov(out, "kanso_base", "=", "2026.4");
	PGresult *rows = PQexec(conn,
		"SELECT name, COALESCE(version, '0') FROM packages "
		"WHERE installed IS TRUE AND name <> 'kanso_base'");
	if (rows == nullptr || PQresultStatus(rows) != PGRES_TUPLES_OK) {
		if (rows != nullptr)
			PQclear(rows);
		return -1;
	}
	for (int i = 0; i < PQntuples(rows); i++)
		add_prov(out, PQgetvalue(rows, i, 0), "=", PQgetvalue(rows, i, 1));
	PQclear(rows);
	PGresult *deps = PQexec(conn,
		"SELECT r.name, r.op, r.version FROM package_resolvables r "
		"JOIN packages p ON p.name = r.package_name "
		"WHERE p.installed IS TRUE AND r.kind = 'provides' "
		"AND r.scope = 'system'");
	if (deps == nullptr || PQresultStatus(deps) != PGRES_TUPLES_OK) {
		if (deps != nullptr)
			PQclear(deps);
		return -1;
	}
	for (int i = 0; i < PQntuples(deps); i++)
		add_prov(out, PQgetvalue(deps, i, 0), PQgetvalue(deps, i, 1),
			PQgetvalue(deps, i, 2));
	PQclear(deps);
	for (int i = 0; i < npkgs; i++) {
		const kpac_identity *id = kpac_get_identity(pkgs[i]);
		if (id == nullptr || id->name == nullptr || id->version == nullptr)
			return -1;
		add_prov(out, id->name, "=", id->version);
		uint32_t n = kpac_resolvable_count(pkgs[i]);
		for (uint32_t r = 0; r < n; r++) {
			kpac_resolvable row;
			if (kpac_resolvable_at(pkgs[i], r, &row) != KPAC_OK)
				return -1;
			if (row.kind != 1)
				continue;
			const char *op = op_word(row.op);
			if (op == nullptr || row.name == nullptr || row.version == nullptr)
				return -1;
			add_prov(out, row.name, op, row.version);
		}
	}
	return 0;
}

static int
have_line(const std::vector<std::string> &lines, const std::string &one)
{
	for (size_t i = 0; i < lines.size(); i++) {
		if (lines[i] == one)
			return 1;
	}
	return 0;
}

static int
name_in_files(kpac **pkgs, int npkgs, const char *name)
{
	for (int i = 0; i < npkgs; i++) {
		const kpac_identity *id = kpac_get_identity(pkgs[i]);
		if (id != nullptr && id->name != nullptr && strcmp(id->name, name) == 0)
			return 1;
	}
	return 0;
}

static int
name_installed(PGconn *conn, const char *name, int *yes)
{
	const char *vals[1] = { name };
	PGresult *r = PQexecParams(conn,
		"SELECT 1 FROM packages WHERE name=$1 AND installed IS TRUE",
		1, nullptr, vals, nullptr, nullptr, 0);
	if (r == nullptr || PQresultStatus(r) != PGRES_TUPLES_OK) {
		if (r != nullptr)
			PQclear(r);
		return -1;
	}
	*yes = PQntuples(r) > 0;
	PQclear(r);
	return 0;
}

/* Unsatisfied requires of the files that were sent. 0 and fills reply
   with NEED lines. -1 when the installed set cannot be read. */
static int
write_need(PGconn *conn, int job, const char *job_name, kpac **pkgs,
	int npkgs, char *reply, size_t cap)
{
	std::vector<Prov> provs;
	if (load_offer_provs(conn, pkgs, npkgs, &provs) != 0)
		return -1;
	std::vector<std::string> lines;
	for (int i = 0; i < npkgs; i++) {
		uint32_t n = kpac_resolvable_count(pkgs[i]);
		for (uint32_t r = 0; r < n; r++) {
			kpac_resolvable row;
			if (kpac_resolvable_at(pkgs[i], r, &row) != KPAC_OK)
				return -1;
			if (row.kind != 2)
				continue;
			const char *op = op_word(row.op);
			if (op == nullptr || row.name == nullptr || row.version == nullptr)
				return -1;
			int sat = 0;
			for (size_t p = 0; p < provs.size(); p++) {
				if (provs[p].name == row.name
					&& prov_satisfies(provs[p], op, row.version))
					sat = 1;
			}
			if (sat)
				continue;
			std::string line = std::string("NEED ") + row.name + " " + op
				+ " " + row.version;
			if (!have_line(lines, line))
				lines.push_back(line);
		}
	}
	if ((job == KPAC_REQ_JOB_INSTALL || job == KPAC_REQ_JOB_REMOVE)
		&& job_name != nullptr && strcmp(job_name, "*") != 0) {
		const char *p = job_name;
		while (*p != '\0') {
			if (*p == ' ')
				return -1;
			const char *start = p;
			while (*p != '\0' && *p != ' ')
				p++;
			std::string one(start, p);
			if (!name_in_files(pkgs, npkgs, one.c_str())) {
				int installed = 0;
				if (name_installed(conn, one.c_str(), &installed) != 0)
					return -1;
				if (!installed) {
					std::string line = std::string("NEED ") + one + " = 0";
					if (!have_line(lines, line))
						lines.push_back(line);
				}
			}
			if (*p == '\0')
				break;
			p++;
			if (*p == '\0')
				return -1;
		}
	}
	if (lines.empty())
		return -1;
	size_t used = 0;
	if (cap == 0)
		return -1;
	reply[0] = '\0';
	for (size_t i = 0; i < lines.size(); i++) {
		size_t n = lines[i].size();
		if (used + n + 2 > cap)
			return -1;
		memcpy(reply + used, lines[i].data(), n);
		used += n;
		reply[used++] = '\n';
		reply[used] = '\0';
	}
	return 0;
}

static void
flatten(const char *src, char *dst, size_t cap)
{
	size_t j = 0;
	int blank = 1;
	if (src == nullptr)
		src = "";
	for (size_t i = 0; src[i] != '\0' && j + 1 < cap; i++) {
		char c = src[i];
		if (c == '\n' || c == '\r' || c == '\t')
			c = ' ';
		if (c == ' ') {
			if (blank)
				continue;
			blank = 1;
		} else
			blank = 0;
		dst[j++] = c;
	}
	while (j > 0 && dst[j - 1] == ' ')
		j--;
	dst[j] = '\0';
}

struct Done {
	std::string name;
	int existed;
};

static int
row_exists(PGconn *conn, const char *name, int *exists)
{
	const char *vals[1] = { name };
	PGresult *r = PQexecParams(conn,
		"SELECT 1 FROM packages WHERE name=$1",
		1, nullptr, vals, nullptr, nullptr, 0);
	if (r == nullptr || PQresultStatus(r) != PGRES_TUPLES_OK) {
		if (r != nullptr)
			PQclear(r);
		return -1;
	}
	*exists = PQntuples(r) > 0;
	PQclear(r);
	return 0;
}

static int
set_reason(PGconn *conn, const char *name, const char *reason)
{
	const char *vals[2] = { name, reason };
	const char *sql = strcmp(reason, "dependency") == 0
		? "UPDATE packages SET install_reason=$2, installed_by='system' "
			"WHERE name=$1"
		: "UPDATE packages SET install_reason=$2 WHERE name=$1";
	PGresult *r = PQexecParams(conn, sql, 2, nullptr, vals, nullptr, nullptr,
		0);
	if (r == nullptr || PQresultStatus(r) != PGRES_COMMAND_OK) {
		if (r != nullptr)
			PQclear(r);
		return -1;
	}
	int n = atoi(PQcmdTuples(r));
	PQclear(r);
	return n == 1 ? 0 : -1;
}

static void
rmdir_cli_pkg(const char *name)
{
	if (name == nullptr || name[0] == '\0' || name[0] == '.')
		return;
	for (const char *p = name; *p != '\0'; p++) {
		if (*p == '/' || *p == '\\')
			return;
	}
	const char *root = getenv("KANSO_CLI_DIR");
	if (root == nullptr || root[0] != '/')
		return;
	char path[1024];
	int n = snprintf(path, sizeof(path), "%s/%s", root, name);
	if (n < 0 || (size_t)n >= sizeof(path))
		return;
	rmdir(path);
}

static void
roll_back(PGconn *conn, const char *blob_dir, const std::vector<Done> &done)
{
	for (size_t n = done.size(); n > 0; n--) {
		const Done &d = done[n - 1];
		if (kpac_system_package(d.name.c_str())) {
			if (kpac_system_go_back(conn) != KPAC_OK)
				fprintf(stderr, "kpac-apply: rollback %s\n", d.name.c_str());
			continue;
		}
		kpac_status st = kpac_deactivate(conn, d.name.c_str(), blob_dir);
		if (st != KPAC_OK)
			fprintf(stderr, "kpac-apply: rollback %s: %d\n",
				d.name.c_str(), (int)st);
		if (!d.existed) {
			const char *vals[1] = { d.name.c_str() };
			PGresult *r = PQexecParams(conn,
				"DELETE FROM packages WHERE name=$1",
				1, nullptr, vals, nullptr, nullptr, 0);
			if (r != nullptr)
				PQclear(r);
		}
		rmdir_cli_pkg(d.name.c_str());
	}
	/* The index directory is shared. Remove it only when this
	   request left it empty. */
	const char *root = getenv("KANSO_CLI_DIR");
	if (root != nullptr && root[0] == '/') {
		char path[1024];
		int n = snprintf(path, sizeof(path), "%s/index", root);
		if (n > 0 && (size_t)n < sizeof(path))
			rmdir(path);
	}
}

static kpac *
find_open(kpac **pkgs, int npkgs, const char *name, const char *version)
{
	for (int i = 0; i < npkgs; i++) {
		const kpac_identity *id = kpac_get_identity(pkgs[i]);
		if (id == nullptr || id->name == nullptr || id->version == nullptr)
			continue;
		if (strcmp(id->name, name) == 0 && strcmp(id->version, version) == 0)
			return pkgs[i];
	}
	return nullptr;
}

static int
fill_deps(const kpac *pkg, std::vector<kpac_solv_dep> *deps)
{
	uint32_t n = kpac_resolvable_count(pkg);
	for (uint32_t i = 0; i < n; i++) {
		kpac_resolvable row;
		if (kpac_resolvable_at(pkg, i, &row) != KPAC_OK)
			return -1;
		const char *kind = kind_word(row.kind);
		const char *op = op_word(row.op);
		if (kind == nullptr || op == nullptr || row.name == nullptr
			|| row.version == nullptr)
			return -1;
		kpac_solv_dep dep;
		dep.package = nullptr;
		dep.kind = kind;
		dep.name = row.name;
		dep.op = op;
		dep.version = row.version;
		deps->push_back(dep);
	}
	return 0;
}

static int
format_steps(const kpac_solv_result *plan, char *dst, size_t cap)
{
	size_t used = 0;
	if (cap == 0)
		return -1;
	dst[0] = '\0';
	for (size_t i = 0; i < plan->nsteps; i++) {
		const char *word = act_word(plan->steps[i].action);
		const char *why = plan->steps[i].reason;
		if (word == nullptr || plan->steps[i].name == nullptr
			|| plan->steps[i].version == nullptr)
			return -1;
		if (why == nullptr || why[0] == '\0')
			why = "user";
		char line[512];
		int n = snprintf(line, sizeof(line), "%s %s %s %s\n", word,
			plan->steps[i].name, plan->steps[i].version, why);
		if (n < 0 || (size_t)n >= sizeof(line) || used + (size_t)n + 1 > cap)
			return -1;
		memcpy(dst + used, line, (size_t)n);
		used += (size_t)n;
		dst[used] = '\0';
	}
	if (used + 4 > cap)
		return -1;
	memcpy(dst + used, "OK\n", 4);
	return 0;
}

static int
open_files(int *fds, int nfds, const uint8_t *key, int have_key,
	std::vector<kpac *> *out, char *reply, size_t cap)
{
	for (int i = 0; i < nfds; i++) {
		struct stat st;
		if (fds == nullptr || fds[i] < 0 || fstat(fds[i], &st) != 0
			|| !S_ISREG(st.st_mode)) {
			set_error(reply, cap, "the package file could not be read");
			return -1;
		}
		kpac *pkg = nullptr;
		if (kpac_open_fd(fds[i], &pkg) != KPAC_OK || pkg == nullptr) {
			set_error(reply, cap, "the package file could not be read");
			return -1;
		}
		out->push_back(pkg);
		if (have_key == 1 && kpac_helper_signature_status(pkg, key) != 0) {
			set_error(reply, cap, "not signed by the Kanso key");
			return -1;
		}
	}
	return 0;
}

/* The last year an app's "requires kanso_base" lines allow. The API and ABI
   hold for a year, so "requires kanso_base >= 2026.4" alone means 2026. An
   app tested on the next year says so with a second line, such as
   "requires kanso_base < 2028". */
struct BaseRange {
	int made_for = 0;
	int last = 0;
};

static void
base_row(BaseRange *range, const char *op, const char *version)
{
	int year = kpac_system_year(version);
	if (year == 0)
		return;
	if (strcmp(op, ">=") == 0 || strcmp(op, ">") == 0 || strcmp(op, "=") == 0)
		range->made_for = year;
	else if (strcmp(op, "<=") == 0)
		range->last = year;
	else if (strcmp(op, "<") == 0)
		range->last = strchr(version, '.') != nullptr ? year : year - 1;
}

static int
runs_on(const BaseRange &range, int year)
{
	int last = range.last != 0 ? range.last : range.made_for;
	return range.made_for == 0 || last >= year;
}

/* A new year may change the ABI. It waits until every installed app says it
   runs there. */
static int
system_update_refused(PGconn *conn, const kpac *pkg, const char *version,
	std::string *why)
{
	char have[65];
	if (kpac_system_version(have, sizeof(have)) != 0) {
		*why = "the installed Kanso has no version to compare";
		return 1;
	}
	int year = kpac_system_year(version);
	if (year == 0) {
		*why = "the package has no Kanso version";
		return 1;
	}
	if (!kpac_solv_version_newer(have, version)) {
		*why = std::string("Kanso ") + have + " is already installed";
		return 1;
	}
	if (year == kpac_system_year(have))
		return 0;
	PGresult *r = PQexec(conn,
		"SELECT p.name, r.op, r.version, COALESCE(p.version, '') "
		"FROM package_resolvables r "
		"JOIN packages p ON p.name = r.package_name "
		"WHERE p.installed IS TRUE AND r.kind = 'requires' "
		"AND r.name = 'kanso_base' ORDER BY p.name");
	if (r == nullptr || PQresultStatus(r) != PGRES_TUPLES_OK) {
		if (r != nullptr)
			PQclear(r);
		*why = "the package set could not be solved";
		return 1;
	}
	std::string waiting;
	for (int i = 0; i < PQntuples(r);) {
		std::string name = PQgetvalue(r, i, 0);
		std::string app_version = PQgetvalue(r, i, 3);
		BaseRange range;
		for (; i < PQntuples(r) && name == PQgetvalue(r, i, 0); i++)
			base_row(&range, PQgetvalue(r, i, 1), PQgetvalue(r, i, 2));
		if (kpac_core_package(name.c_str()) || runs_on(range, year)
			|| kpac_system_tested(pkg, name.c_str(), app_version.c_str(),
				kpac_solv_version_newer))
			continue;
		waiting += (waiting.empty() ? "" : ", ") + name;
	}
	PQclear(r);
	if (waiting.empty())
		return 0;
	if (waiting.size() > 400)
		waiting = waiting.substr(0, waiting.rfind(',', 400)) + " and others";
	*why = std::string("these apps are not ready for Kanso ")
		+ std::to_string(year) + ": " + waiting;
	return 1;
}

static int
app_refused(const kpac *pkg, std::string *why)
{
	const kpac_identity *id = kpac_get_identity(pkg);
	char have[65];
	if (id == nullptr || id->name == nullptr
		|| kpac_system_package(id->name)
		|| kpac_system_version(have, sizeof(have)) != 0)
		return 0;
	BaseRange range;
	uint32_t n = kpac_resolvable_count(pkg);
	for (uint32_t i = 0; i < n; i++) {
		kpac_resolvable row;
		if (kpac_resolvable_at(pkg, i, &row) != KPAC_OK || row.kind != 2
			|| row.name == nullptr || strcmp(row.name, "kanso_base") != 0
			|| op_word(row.op) == nullptr)
			continue;
		base_row(&range, op_word(row.op), row.version);
	}
	int year = kpac_system_year(have);
	if (year == 0 || runs_on(range, year)
		|| kpac_system_tested(nullptr, id->name, id->version,
			kpac_solv_version_newer))
		return 0;
	*why = std::string(id->name) + " was made for Kanso "
		+ std::to_string(range.made_for) + " and is not ready for "
		+ std::to_string(year);
	return 1;
}

/* The core programs. None can be removed. The App Store and the system can
   be replaced, and only by a newer one that carries the Kanso signature.
   The solver calls an older version an upgrade too, so the versions are
   compared here. Returns 0 when pkg may be activated. */
static int
core_update_refused(PGconn *conn, const kpac *pkg, int have_key,
	std::string *why)
{
	const kpac_identity *id = kpac_get_identity(pkg);
	if (id == nullptr || id->name == nullptr || id->version == nullptr) {
		*why = "the package file could not be read";
		return 1;
	}
	if (!kpac_core_package(id->name))
		return 0;
	int system = kpac_system_package(id->name);
	if (!system && strcmp(id->name, "depot") != 0) {
		*why = std::string(id->name)
			+ " is part of Kanso and is updated with it";
		return 1;
	}
	/* open_files checked the signature, but only when there is a key. */
	if (have_key != 1) {
		*why = "not signed by the Kanso key";
		return 1;
	}
	if (system)
		return system_update_refused(conn, pkg, id->version, why);
	PGresult *r = PQexec(conn,
		"SELECT COALESCE(version, '') FROM packages WHERE name='depot' AND installed");
	if (r == nullptr || PQresultStatus(r) != PGRES_TUPLES_OK) {
		if (r != nullptr)
			PQclear(r);
		*why = "the package set could not be solved";
		return 1;
	}
	std::string have = PQntuples(r) == 1 ? PQgetvalue(r, 0, 0) : "";
	PQclear(r);
	if (have.empty()) {
		*why = "the installed App Store has no version to compare";
		return 1;
	}
	if (!kpac_solv_version_newer(have.c_str(), id->version)) {
		*why = "the App Store can only be replaced by a newer version";
		return 1;
	}
	return 0;
}

static void
fail_step(PGconn *conn, const char *blob_dir, const std::vector<Done> &done,
	const char *name, int status, char *reply, size_t cap)
{
	fprintf(stderr, "kpac-apply: %s: %d\n", name != nullptr ? name : "?",
		status);
	roll_back(conn, blob_dir, done);
	char sentence[192];
	snprintf(sentence, sizeof(sentence),
		"%s failed and the install was rolled back",
		name != nullptr && name[0] != '\0' ? name : "the install");
	set_error(reply, cap, sentence);
}

int
kpac_helper_apply(PGconn *conn, int dry_run, int job, const char *job_name,
	int *fds, int nfds, const uint8_t *key, int have_key, char *reply,
	size_t reply_cap)
{
	if (reply == nullptr || reply_cap < 16)
		return -1;
	reply[0] = '\0';
	if (conn == nullptr) {
		set_error(reply, reply_cap, "the package set could not be solved");
		return 0;
	}
	if (job != KPAC_REQ_JOB_INSTALL && job != KPAC_REQ_JOB_REMOVE
		&& job != KPAC_REQ_JOB_UPDATE) {
		set_error(reply, reply_cap, "the request was refused");
		return 0;
	}
	if (job_name == nullptr || job_name[0] == '\0'
		|| (strcmp(job_name, "*") == 0 && job != KPAC_REQ_JOB_UPDATE)
		|| nfds < 0 || nfds > KPAC_HELPER_MAX_FILES
		|| (nfds > 0 && fds == nullptr)) {
		set_error(reply, reply_cap, "the request was refused");
		return 0;
	}
	int signed_ok = have_key == 1 && key != nullptr;
	if (!signed_ok && !(have_key == 0 && unsigned_allowed())) {
		set_error(reply, reply_cap, "not signed by the Kanso key");
		return 0;
	}

	std::vector<kpac *> pkgs;
	struct PkgClose {
		std::vector<kpac *> *pkgs;
		~PkgClose()
		{
			if (pkgs == nullptr)
				return;
			for (size_t i = 0; i < pkgs->size(); i++)
				kpac_close((*pkgs)[i]);
		}
	} pkg_close = { &pkgs };

	if (open_files(fds, nfds, key, have_key, &pkgs, reply, reply_cap) != 0)
		return 0;

	/* Removing the system package goes back to the version before it. */
	if (job == KPAC_REQ_JOB_REMOVE && kpac_system_package(job_name)) {
		char have[65];
		if (kpac_system_version(have, sizeof(have)) != 0
			|| !kpac_system_can_go_back()) {
			set_error(reply, reply_cap,
				"there is no earlier version of Kanso to go back to");
			return 0;
		}
		if (!dry_run && kpac_system_go_back(conn) != KPAC_OK) {
			set_error(reply, reply_cap,
				"going back did not finish; it continues at the next start");
			return 0;
		}
		snprintf(reply, reply_cap, "remove %s %s user\nOK\n", job_name, have);
		return 0;
	}

	kpac_solv_pool *pool = kpac_solv_pool_create();
	struct PoolClose {
		kpac_solv_pool *pool;
		~PoolClose() { kpac_solv_pool_free(pool); }
	} pool_close = { pool };
	if (pool == nullptr) {
		set_error(reply, reply_cap, "the package set could not be solved");
		return 0;
	}
	if (kpac_solv_pool_load_base(pool, nullptr) != 0
		|| kpac_solv_pool_load_installed(pool, conn) != 0) {
		set_error(reply, reply_cap, "the package set could not be solved");
		return 0;
	}
	std::vector<std::vector<kpac_solv_dep>> deps(pkgs.size());
	for (size_t i = 0; i < pkgs.size(); i++) {
		const kpac_identity *id = kpac_get_identity(pkgs[i]);
		if (id == nullptr || id->name == nullptr || id->version == nullptr
			|| fill_deps(pkgs[i], &deps[i]) != 0) {
			set_error(reply, reply_cap, "the package file could not be read");
			return 0;
		}
		kpac_solv_pkg one;
		one.name = id->name;
		one.version = id->version;
		one.install_reason = nullptr;
		one.deps = deps[i].empty() ? nullptr : deps[i].data();
		one.ndeps = deps[i].size();
		if (kpac_solv_pool_add_available(pool, &one, 1) != 0) {
			set_error(reply, reply_cap, "the package set could not be solved");
			return 0;
		}
	}

	std::vector<std::string> job_names;
	std::vector<kpac_solv_job> job_rows;
	if (strcmp(job_name, "*") == 0) {
		job_names.push_back("*");
	} else {
		const char *p = job_name;
		while (*p != '\0') {
			if (*p == ' ') {
				set_error(reply, reply_cap, "the request was refused");
				return 0;
			}
			const char *start = p;
			while (*p != '\0' && *p != ' ')
				p++;
			job_names.push_back(std::string(start, p));
			if (*p == '\0')
				break;
			p++;
			if (*p == '\0') {
				set_error(reply, reply_cap, "the request was refused");
				return 0;
			}
		}
	}
	if (job_names.empty() || job_names.size() > (size_t)KPAC_HELPER_MAX_FILES) {
		set_error(reply, reply_cap, "the request was refused");
		return 0;
	}
	for (size_t i = 0; i < job_names.size(); i++) {
		kpac_solv_job row;
		row.op = job;
		row.name = job_names[i].c_str();
		job_rows.push_back(row);
	}
	kpac_solv_result plan;
	memset(&plan, 0, sizeof(plan));
	struct PlanClose {
		kpac_solv_result *plan;
		~PlanClose() { kpac_solv_plan_free(plan); }
	} plan_close = { &plan };
	if (kpac_solv_plan_jobs(pool, job_rows.data(), job_rows.size(),
			&plan) != 0) {
		set_error(reply, reply_cap, "the package set could not be solved");
		return 0;
	}
	if (plan.problems != nullptr && plan.problems[0] != '\0') {
		if (strstr(plan.problems, "conflict") != nullptr) {
			char flat[4096];
			flatten(plan.problems, flat, sizeof(flat));
			if (flat[0] == '\0')
				set_error(reply, reply_cap,
					"the packages cannot be installed together");
			else
				set_error(reply, reply_cap, flat);
			return 0;
		}
		if (write_need(conn, job, job_name,
				pkgs.empty() ? nullptr : pkgs.data(), (int)pkgs.size(),
				reply, reply_cap) != 0)
			set_error(reply, reply_cap, "a required package was not sent");
		return 0;
	}

	/* Before anything is written. A file for a core package counts even
	   when the solver left it out. */
	for (size_t i = 0; i < pkgs.size(); i++) {
		std::string why;
		if (core_update_refused(conn, pkgs[i], have_key, &why)
			|| app_refused(pkgs[i], &why)) {
			set_error(reply, reply_cap, why.c_str());
			return 0;
		}
	}
	for (size_t i = 0; i < plan.nsteps; i++) {
		if (plan.steps[i].action != KPAC_SOLV_ACT_REMOVE
			|| !kpac_core_package(plan.steps[i].name))
			continue;
		std::string why = std::string(plan.steps[i].name)
			+ " is part of Kanso and cannot be removed";
		set_error(reply, reply_cap, why.c_str());
		return 0;
	}

	int missing = 0;
	size_t used = 0;
	reply[0] = '\0';
	for (size_t i = 0; i < plan.nsteps; i++) {
		int act = plan.steps[i].action;
		if (act != KPAC_SOLV_ACT_INSTALL && act != KPAC_SOLV_ACT_UPGRADE)
			continue;
		if (find_open(pkgs.empty() ? nullptr : pkgs.data(), (int)pkgs.size(),
				plan.steps[i].name, plan.steps[i].version) != nullptr)
			continue;
		char line[320];
		int n = snprintf(line, sizeof(line), "NEED %s = %s\n",
			plan.steps[i].name, plan.steps[i].version);
		if (n < 0 || (size_t)n >= sizeof(line) || used + (size_t)n + 1 > reply_cap) {
			set_error(reply, reply_cap, "a required package was not sent");
			return 0;
		}
		memcpy(reply + used, line, (size_t)n);
		used += (size_t)n;
		reply[used] = '\0';
		missing = 1;
	}
	if (missing)
		return 0;

	char planned[8192];
	if (format_steps(&plan, planned, sizeof(planned)) != 0) {
		set_error(reply, reply_cap, "the package set could not be solved");
		return 0;
	}
	if (dry_run) {
		snprintf(reply, reply_cap, "%s", planned);
		return 0;
	}

	const char *blob_env = getenv("KANSO_BLOB_DIR");
	std::string blob_dir = (blob_env != nullptr && blob_env[0] != '\0')
		? blob_env : "/data/blobs";
	kpac_activate_opts opt;
	opt.scope = "system";
	opt.blob_dir = blob_dir.c_str();
	opt.kpac_path = nullptr;
	opt.core_update = 0;
	std::vector<Done> done;
	for (size_t i = 0; i < plan.nsteps; i++) {
		int act = plan.steps[i].action;
		if (act != KPAC_SOLV_ACT_INSTALL && act != KPAC_SOLV_ACT_UPGRADE)
			continue;
		const char *name = plan.steps[i].name;
		kpac *pkg = find_open(pkgs.empty() ? nullptr : pkgs.data(),
			(int)pkgs.size(), name, plan.steps[i].version);
		if (pkg == nullptr) {
			fail_step(conn, blob_dir.c_str(), done, name, KPAC_ERR_NOT_FOUND,
				reply, reply_cap);
			return 0;
		}
		int existed = 0;
		if (row_exists(conn, name, &existed) != 0) {
			fail_step(conn, blob_dir.c_str(), done, name, KPAC_ERR_IO,
				reply, reply_cap);
			return 0;
		}
		kpac_status st = kpac_fetch_prepare(pkg);
		/* core_update_refused passed for every file above. */
		opt.core_update = kpac_core_package(name);
		if (st == KPAC_OK)
			st = kpac_system_package(name) ? kpac_system_apply(conn, pkg)
				: kpac_activate(conn, pkg, &opt);
		if (st != KPAC_OK) {
			fail_step(conn, blob_dir.c_str(), done, name, (int)st, reply,
				reply_cap);
			return 0;
		}
		Done one;
		one.name = name;
		one.existed = existed;
		done.push_back(one);
		const char *why = plan.steps[i].reason;
		if (why == nullptr || why[0] == '\0')
			why = "user";
		if (set_reason(conn, name, why) != 0) {
			fail_step(conn, blob_dir.c_str(), done, name, KPAC_ERR_IO, reply,
				reply_cap);
			return 0;
		}
	}
	for (size_t n = plan.nsteps; n > 0; n--) {
		if (plan.steps[n - 1].action != KPAC_SOLV_ACT_REMOVE)
			continue;
		const char *name = plan.steps[n - 1].name;
		kpac_status st = kpac_deactivate(conn, name, blob_dir.c_str());
		if (st != KPAC_OK) {
			fail_step(conn, blob_dir.c_str(), done, name, (int)st, reply,
				reply_cap);
			return 0;
		}
	}
	snprintf(reply, reply_cap, "%s", planned);
	return 0;
}

static std::string
list_field(const char *src, size_t most)
{
	std::string field = src == nullptr ? "" : src;
	if (field.size() > most)
		field.resize(most);
	for (size_t i = 0; i < field.size(); i++) {
		if (field[i] == '\t' || field[i] == '\n' || field[i] == '\r')
			field[i] = ' ';
	}
	return field;
}

extern "C" int
kpac_helper_list(int fd, PGconn *conn)
{
	PGresult *rows = PQexec(conn,
		"SELECT name, COALESCE(version, ''), COALESCE(trust, ''), "
		"COALESCE(installed_by, ''), COALESCE(category, 'app') FROM packages "
		"WHERE installed = true AND name <> 'kanso_base' ORDER BY name");
	if (rows == nullptr || PQresultStatus(rows) != PGRES_TUPLES_OK) {
		if (rows != nullptr)
			PQclear(rows);
		return -1;
	}
	static const size_t kMost[5] = { 128, 64, 32, 64, 32 };
	std::string text;
	for (int i = 0; i < PQntuples(rows); i++) {
		for (int f = 0; f < 5; f++)
			text += list_field(PQgetvalue(rows, i, f), kMost[f])
				+ (f < 4 ? '\t' : '\n');
	}
	PQclear(rows);
	text += "\x1eSTATUS 0\n";
	for (size_t off = 0; off < text.size(); ) {
		ssize_t w = write(fd, text.data() + off, text.size() - off);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return -1;
		off += (size_t)w;
	}
	return 0;
}
