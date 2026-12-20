#include "kpac_install.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

namespace {

struct Cur {
	const char *s;
	size_t n;
	size_t i;
};

struct Dep {
	std::string kind;
	std::string name;
	std::string op;
	std::string version;
};

struct Pkg {
	std::string name;
	std::string version;
	std::string filename;
	std::string sha256;
	uint64_t size_bytes;
	int saw_size;
	std::vector<Dep> deps;
};

void
skip_ws(Cur *c)
{
	while (c->i < c->n) {
		char ch = c->s[c->i];
		if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r')
			break;
		c->i++;
	}
}

int
peek(Cur *c, char expect)
{
	skip_ws(c);
	return c->i < c->n && c->s[c->i] == expect;
}

int
eat(Cur *c, char expect)
{
	skip_ws(c);
	if (c->i >= c->n || c->s[c->i] != expect)
		return 0;
	c->i++;
	return 1;
}

int
hex_nibble(char ch)
{
	if (ch >= '0' && ch <= '9')
		return ch - '0';
	if (ch >= 'a' && ch <= 'f')
		return ch - 'a' + 10;
	if (ch >= 'A' && ch <= 'F')
		return ch - 'A' + 10;
	return -1;
}

void
append_utf8(std::string *out, unsigned cp)
{
	if (cp < 0x80) {
		out->push_back((char)cp);
	} else if (cp < 0x800) {
		out->push_back((char)(0xc0 | (cp >> 6)));
		out->push_back((char)(0x80 | (cp & 0x3f)));
	} else {
		out->push_back((char)(0xe0 | (cp >> 12)));
		out->push_back((char)(0x80 | ((cp >> 6) & 0x3f)));
		out->push_back((char)(0x80 | (cp & 0x3f)));
	}
}

int
parse_string(Cur *c, std::string *out)
{
	skip_ws(c);
	if (c->i >= c->n || c->s[c->i] != '"')
		return 0;
	c->i++;
	out->clear();
	while (c->i < c->n) {
		unsigned char ch = (unsigned char)c->s[c->i++];
		if (ch == '"')
			return 1;
		if (ch == '\\') {
			if (c->i >= c->n)
				return 0;
			char esc = c->s[c->i++];
			if (esc == '"' || esc == '\\' || esc == '/')
				out->push_back(esc);
			else if (esc == 'b')
				out->push_back('\b');
			else if (esc == 'f')
				out->push_back('\f');
			else if (esc == 'n')
				out->push_back('\n');
			else if (esc == 'r')
				out->push_back('\r');
			else if (esc == 't')
				out->push_back('\t');
			else if (esc == 'u') {
				if (c->i + 4 > c->n)
					return 0;
				unsigned cp = 0;
				for (int k = 0; k < 4; k++) {
					int n = hex_nibble(c->s[c->i++]);
					if (n < 0)
						return 0;
					cp = (cp << 4) | (unsigned)n;
				}
				if (cp >= 0xd800 && cp <= 0xdfff)
					return 0;
				append_utf8(out, cp);
			} else
				return 0;
		} else if (ch < 0x20)
			return 0;
		else
			out->push_back((char)ch);
		if (out->size() > 65536)
			return 0;
	}
	return 0;
}

int
skip_number(Cur *c)
{
	skip_ws(c);
	if (c->i < c->n && c->s[c->i] == '-')
		c->i++;
	if (c->i >= c->n || c->s[c->i] < '0' || c->s[c->i] > '9')
		return 0;
	while (c->i < c->n && c->s[c->i] >= '0' && c->s[c->i] <= '9')
		c->i++;
	if (c->i < c->n && c->s[c->i] == '.') {
		c->i++;
		while (c->i < c->n && c->s[c->i] >= '0' && c->s[c->i] <= '9')
			c->i++;
	}
	if (c->i < c->n && (c->s[c->i] == 'e' || c->s[c->i] == 'E')) {
		c->i++;
		if (c->i < c->n && (c->s[c->i] == '+' || c->s[c->i] == '-'))
			c->i++;
		while (c->i < c->n && c->s[c->i] >= '0' && c->s[c->i] <= '9')
			c->i++;
	}
	return 1;
}

int
skip_literal(Cur *c, const char *lit)
{
	skip_ws(c);
	size_t n = strlen(lit);
	if (c->i + n > c->n || memcmp(c->s + c->i, lit, n) != 0)
		return 0;
	c->i += n;
	return 1;
}

int
skip_value(Cur *c, int depth)
{
	if (depth > 8)
		return 0;
	skip_ws(c);
	if (c->i >= c->n)
		return 0;
	char ch = c->s[c->i];
	if (ch == '"') {
		std::string ignored;
		return parse_string(c, &ignored);
	}
	if (ch == '{') {
		if (!eat(c, '{'))
			return 0;
		skip_ws(c);
		if (peek(c, '}'))
			return eat(c, '}');
		for (;;) {
			std::string key;
			if (!parse_string(c, &key) || !eat(c, ':'))
				return 0;
			if (!skip_value(c, depth + 1))
				return 0;
			skip_ws(c);
			if (peek(c, '}'))
				return eat(c, '}');
			if (!eat(c, ','))
				return 0;
		}
	}
	if (ch == '[') {
		if (!eat(c, '['))
			return 0;
		skip_ws(c);
		if (peek(c, ']'))
			return eat(c, ']');
		for (;;) {
			if (!skip_value(c, depth + 1))
				return 0;
			skip_ws(c);
			if (peek(c, ']'))
				return eat(c, ']');
			if (!eat(c, ','))
				return 0;
		}
	}
	if (ch == '-' || (ch >= '0' && ch <= '9'))
		return skip_number(c);
	if (ch == 't')
		return skip_literal(c, "true");
	if (ch == 'f')
		return skip_literal(c, "false");
	if (ch == 'n')
		return skip_literal(c, "null");
	return 0;
}

int
parse_uint(Cur *c, uint64_t *out)
{
	skip_ws(c);
	if (c->i >= c->n || c->s[c->i] < '0' || c->s[c->i] > '9')
		return 0;
	uint64_t v = 0;
	while (c->i < c->n && c->s[c->i] >= '0' && c->s[c->i] <= '9') {
		unsigned digit = (unsigned)(c->s[c->i] - '0');
		if (v > (UINT64_MAX - digit) / 10)
			return 0;
		v = v * 10 + digit;
		c->i++;
	}
	if (c->i < c->n && (c->s[c->i] == '.' || c->s[c->i] == 'e'
			|| c->s[c->i] == 'E'))
		return 0;
	*out = v;
	return 1;
}

int
sha_ok(const std::string &s)
{
	if (s.size() != 64)
		return 0;
	for (size_t i = 0; i < s.size(); i++) {
		if (hex_nibble(s[i]) < 0)
			return 0;
	}
	return 1;
}

int
parse_deps(Cur *c, const char *kind, std::vector<Dep> *deps)
{
	if (!eat(c, '['))
		return 0;
	skip_ws(c);
	if (peek(c, ']'))
		return eat(c, ']');
	for (;;) {
		if (!eat(c, '{'))
			return 0;
		Dep dep;
		dep.kind = kind;
		int saw_name = 0;
		int saw_op = 0;
		int saw_ver = 0;
		skip_ws(c);
		if (!peek(c, '}')) {
			for (;;) {
				std::string key;
				if (!parse_string(c, &key) || !eat(c, ':'))
					return 0;
				if (key == "name") {
					if (!parse_string(c, &dep.name))
						return 0;
					saw_name = 1;
				} else if (key == "op") {
					if (!parse_string(c, &dep.op))
						return 0;
					saw_op = 1;
				} else if (key == "version") {
					if (!parse_string(c, &dep.version))
						return 0;
					saw_ver = 1;
				} else if (!skip_value(c, 1))
					return 0;
				skip_ws(c);
				if (peek(c, '}'))
					break;
				if (!eat(c, ','))
					return 0;
			}
		}
		if (!eat(c, '}'))
			return 0;
		if (!saw_name || !saw_op || !saw_ver)
			return 0;
		if (dep.name.empty() || dep.op.empty() || dep.version.empty())
			return 0;
		deps->push_back(dep);
		skip_ws(c);
		if (peek(c, ']'))
			break;
		if (!eat(c, ','))
			return 0;
	}
	return eat(c, ']');
}

int
kind_of(const std::string &key, const char **kind)
{
	if (key == "provides" || key == "requires" || key == "conflicts"
		|| key == "replaces" || key == "supplements") {
		*kind = key.c_str();
		return 1;
	}
	return 0;
}

int
parse_package(Cur *c, Pkg *pkg)
{
	if (!eat(c, '{'))
		return 0;
	*pkg = Pkg();
	skip_ws(c);
	if (peek(c, '}'))
		return 0;
	for (;;) {
		std::string key;
		if (!parse_string(c, &key) || !eat(c, ':'))
			return 0;
		const char *kind = nullptr;
		if (key == "name") {
			if (!parse_string(c, &pkg->name))
				return 0;
		} else if (key == "version") {
			if (!parse_string(c, &pkg->version))
				return 0;
		} else if (key == "filename") {
			if (!parse_string(c, &pkg->filename))
				return 0;
		} else if (key == "sha256") {
			if (!parse_string(c, &pkg->sha256))
				return 0;
		} else if (key == "size_bytes") {
			if (!parse_uint(c, &pkg->size_bytes))
				return 0;
			pkg->saw_size = 1;
		} else if (kind_of(key, &kind)) {
			if (!parse_deps(c, kind, &pkg->deps))
				return 0;
		} else if (!skip_value(c, 1))
			return 0;
		skip_ws(c);
		if (peek(c, '}'))
			break;
		if (!eat(c, ','))
			return 0;
	}
	if (!eat(c, '}'))
		return 0;
	if (pkg->name.empty() || pkg->version.empty() || pkg->filename.empty()
		|| !pkg->saw_size || !sha_ok(pkg->sha256))
		return 0;
	return 1;
}

int
parse_catalog(const char *json, size_t n, std::vector<Pkg> *pkgs)
{
	if (json == nullptr)
		return 0;
	Cur c;
	c.s = json;
	c.n = n;
	c.i = 0;
	if (!eat(&c, '{'))
		return 0;
	skip_ws(&c);
	int saw = 0;
	if (!peek(&c, '}')) {
		for (;;) {
			std::string key;
			if (!parse_string(&c, &key) || !eat(&c, ':'))
				return 0;
			if (key == "packages") {
				if (!eat(&c, '['))
					return 0;
				saw = 1;
				skip_ws(&c);
				if (!peek(&c, ']')) {
					for (;;) {
						Pkg pkg;
						if (!parse_package(&c, &pkg))
							return 0;
						pkgs->push_back(pkg);
						skip_ws(&c);
						if (peek(&c, ']'))
							break;
						if (!eat(&c, ','))
							return 0;
					}
				}
				if (!eat(&c, ']'))
					return 0;
			} else if (!skip_value(&c, 1))
				return 0;
			skip_ws(&c);
			if (peek(&c, '}'))
				break;
			if (!eat(&c, ','))
				return 0;
		}
	}
	if (!eat(&c, '}'))
		return 0;
	skip_ws(&c);
	if (c.i != c.n || !saw)
		return 0;
	return 1;
}

const Pkg *
find_pkg(const std::vector<Pkg> &pkgs, const char *name, const char *version)
{
	if (name == nullptr || version == nullptr)
		return nullptr;
	for (size_t i = 0; i < pkgs.size(); i++) {
		if (pkgs[i].name == name && pkgs[i].version == version)
			return &pkgs[i];
	}
	return nullptr;
}

int
same_installed(const Pkg &pkg, const kpac_install_installed *installed,
	size_t ninstalled)
{
	for (size_t i = 0; i < ninstalled; i++) {
		if (pkg.name == installed[i].name
			&& pkg.version == installed[i].version)
			return 1;
	}
	return 0;
}

void
fill_deps(const Pkg &pkg, std::vector<kpac_solv_dep> *store, size_t *begin)
{
	*begin = store->size();
	for (size_t i = 0; i < pkg.deps.size(); i++) {
		kpac_solv_dep dep;
		dep.package = pkg.name.c_str();
		dep.kind = pkg.deps[i].kind.c_str();
		dep.name = pkg.deps[i].name.c_str();
		dep.op = pkg.deps[i].op.c_str();
		dep.version = pkg.deps[i].version.c_str();
		store->push_back(dep);
	}
}

char *
dup_c(const char *s)
{
	if (s == nullptr)
		return nullptr;
	size_t n = strlen(s);
	char *p = static_cast<char *>(malloc(n + 1));
	if (p == nullptr)
		return nullptr;
	memcpy(p, s, n + 1);
	return p;
}

char *
dup_str(const std::string &s)
{
	return dup_c(s.c_str());
}

void
append_size(std::string *out, uint64_t n)
{
	char buf[64];
	if (n < 1000)
		snprintf(buf, sizeof(buf), "%llu bytes", (unsigned long long)n);
	else if (n < 1000000ull) {
		unsigned long long v = (unsigned long long)((n + 500ull) / 1000ull);
		snprintf(buf, sizeof(buf), "%llu KB", v);
	} else {
		unsigned long long v = (unsigned long long)((n + 500000ull) / 1000000ull);
		if (v == 0)
			v = 1;
		snprintf(buf, sizeof(buf), "%llu MB", v);
	}
	out->append(buf);
}

uint64_t
download_size(const kpac_install_view *view, const char *name,
	const char *version)
{
	for (size_t i = 0; i < view->ndownloads; i++) {
		if (strcmp(view->downloads[i].name, name) == 0
			&& strcmp(view->downloads[i].version, version) == 0)
			return view->downloads[i].size_bytes;
	}
	return 0;
}

const char *
old_version(const kpac_install_installed *installed, size_t n,
	const char *name)
{
	for (size_t i = 0; i < n; i++) {
		if (installed[i].name != nullptr && strcmp(installed[i].name, name) == 0)
			return installed[i].version;
	}
	return nullptr;
}

/* Empty when every named package is installed, or the jobs are not a
   remove. Otherwise one line per name that is not installed. A mixed
   list is refused whole: the installed names are not removed. */
std::string
absent_removes(const kpac_solv_job *jobs, size_t njobs,
	const kpac_install_installed *installed, size_t ninstalled)
{
	if (njobs < 1 || jobs == nullptr || jobs[0].op != KPAC_SOLV_JOB_REMOVE)
		return std::string();
	for (size_t i = 0; i < njobs; i++) {
		if (jobs[i].op != KPAC_SOLV_JOB_REMOVE || jobs[i].name == nullptr
			|| jobs[i].name[0] == '\0')
			return std::string();
	}
	std::string missing;
	for (size_t i = 0; i < njobs; i++) {
		if (old_version(installed, ninstalled, jobs[i].name) != nullptr)
			continue;
		if (!missing.empty())
			missing.push_back('\n');
		missing.append(jobs[i].name);
		missing.append(" is not installed");
	}
	return missing;
}

int
job_named(const kpac_solv_job *jobs, size_t njobs, const char *name)
{
	for (size_t i = 0; i < njobs; i++) {
		if (jobs[i].name == nullptr || strcmp(jobs[i].name, "*") == 0)
			continue;
		if (strcmp(jobs[i].name, name) == 0)
			return 1;
	}
	return 0;
}

void
append_job_names(std::string *out, const kpac_solv_job *jobs, size_t njobs)
{
	for (size_t i = 0; i < njobs; i++) {
		if (i > 0)
			out->append(", ");
		if (jobs[i].name != nullptr)
			out->append(jobs[i].name);
	}
}

void
append_installs(std::string *out, const kpac_install_view *view,
	const kpac_solv_job *jobs, size_t njobs)
{
	int any = 0;
	for (size_t i = 0; i < view->plan.nsteps; i++) {
		const kpac_solv_step *step = &view->plan.steps[i];
		if (step->action != KPAC_SOLV_ACT_INSTALL
			&& step->action != KPAC_SOLV_ACT_UPGRADE)
			continue;
		/* An update already names its upgrades in the lead. */
		if (njobs > 0 && jobs[0].op == KPAC_SOLV_JOB_UPDATE
			&& step->action == KPAC_SOLV_ACT_UPGRADE)
			continue;
		if (job_named(jobs, njobs, step->name))
			continue;
		if (!any)
			out->append(" also installs: ");
		else
			out->append(", ");
		any = 1;
		out->append(step->name);
		out->append(" ");
		out->append(step->version);
		out->append(" (");
		append_size(out, download_size(view, step->name, step->version));
		out->append(")");
	}
	if (any)
		out->append(".");
	else
		out->append(".");
}

void
append_removes(std::string *out, const kpac_install_view *view,
	const kpac_solv_job *jobs, size_t njobs)
{
	int any = 0;
	for (size_t i = 0; i < view->plan.nsteps; i++) {
		const kpac_solv_step *step = &view->plan.steps[i];
		if (step->action != KPAC_SOLV_ACT_REMOVE)
			continue;
		if (job_named(jobs, njobs, step->name))
			continue;
		if (!any)
			out->append(" Also removes: ");
		else
			out->append(", ");
		any = 1;
		out->append(step->name);
		out->append(" (");
		out->append(step->reason);
		out->append(")");
	}
	if (any)
		out->append(".");
}

std::string
sentence_for(const kpac_install_view *view, const kpac_solv_job *jobs,
	size_t njobs, const kpac_install_installed *installed, size_t ninstalled)
{
	if (view->plan.problems != nullptr && view->plan.problems[0] != '\0')
		return std::string(view->plan.problems);
	if (view->plan.nsteps == 0) {
		std::string missing = absent_removes(jobs, njobs, installed,
			ninstalled);
		if (!missing.empty())
			return missing;
		return std::string("Nothing to change.");
	}

	const kpac_solv_job *job = &jobs[0];
	std::string out;
	if (job->op == KPAC_SOLV_JOB_INSTALL) {
		out = "Installing ";
		append_job_names(&out, jobs, njobs);
		append_installs(&out, view, jobs, njobs);
	} else if (job->op == KPAC_SOLV_JOB_REMOVE) {
		out = "Removing ";
		append_job_names(&out, jobs, njobs);
		out.append(".");
		append_removes(&out, view, jobs, njobs);
	} else {
		out = "Updating ";
		if (job->name != nullptr && strcmp(job->name, "*") != 0) {
			const char *neu = nullptr;
			for (size_t i = 0; i < view->plan.nsteps; i++) {
				if (view->plan.steps[i].action == KPAC_SOLV_ACT_UPGRADE
					&& strcmp(view->plan.steps[i].name, job->name) == 0)
					neu = view->plan.steps[i].version;
			}
			out.append(job->name);
			const char *old = old_version(installed, ninstalled, job->name);
			if (old != nullptr && neu != nullptr) {
				out.append(" ");
				out.append(old);
				out.append(" to ");
				out.append(neu);
			} else if (neu != nullptr) {
				out.append(" to ");
				out.append(neu);
			}
		} else {
			int any = 0;
			for (size_t i = 0; i < view->plan.nsteps; i++) {
				if (view->plan.steps[i].action != KPAC_SOLV_ACT_UPGRADE)
					continue;
				if (any)
					out.append(", ");
				any = 1;
				const char *name = view->plan.steps[i].name;
				out.append(name);
				const char *old = old_version(installed, ninstalled, name);
				if (old != nullptr) {
					out.append(" ");
					out.append(old);
				}
				out.append(" to ");
				out.append(view->plan.steps[i].version);
			}
			if (!any)
				out.append("packages");
		}
		append_installs(&out, view, jobs, njobs);
		append_removes(&out, view, jobs, njobs);
	}
	if (view->ndownloads > 0) {
		out.append(" Total ");
		append_size(&out, view->download_bytes);
		out.append(".");
	}
	return out;
}

int
fill_downloads(kpac_install_view *view, const std::vector<Pkg> &pkgs)
{
	size_t n = 0;
	for (size_t i = 0; i < view->plan.nsteps; i++) {
		int action = view->plan.steps[i].action;
		if (action == KPAC_SOLV_ACT_INSTALL || action == KPAC_SOLV_ACT_UPGRADE)
			n++;
	}
	if (n == 0)
		return 0;
	view->downloads = static_cast<kpac_install_download *>(
		calloc(n, sizeof(kpac_install_download)));
	if (view->downloads == nullptr)
		return -1;
	size_t at = 0;
	for (size_t i = 0; i < view->plan.nsteps; i++) {
		int action = view->plan.steps[i].action;
		if (action != KPAC_SOLV_ACT_INSTALL && action != KPAC_SOLV_ACT_UPGRADE)
			continue;
		const Pkg *pkg = find_pkg(pkgs, view->plan.steps[i].name,
			view->plan.steps[i].version);
		if (pkg == nullptr) {
			view->ndownloads = at;
			return -1;
		}
		kpac_install_download *row = &view->downloads[at++];
		row->name = dup_str(pkg->name);
		row->version = dup_str(pkg->version);
		row->filename = dup_str(pkg->filename);
		row->sha256 = dup_str(pkg->sha256);
		row->size_bytes = pkg->size_bytes;
		if (row->name == nullptr || row->version == nullptr
			|| row->filename == nullptr || row->sha256 == nullptr) {
			view->ndownloads = at;
			return -1;
		}
		view->download_bytes += row->size_bytes;
	}
	view->ndownloads = at;
	return 0;
}

} // namespace

extern "C" int
kpac_install_plan_catalog_jobs(const char *base_path, const char *json,
	size_t njson, const kpac_install_installed *installed,
	size_t ninstalled, const kpac_solv_job *jobs, size_t njobs,
	kpac_install_view *view)
{
	if (view == nullptr)
		return -1;
	memset(view, 0, sizeof(*view));
	if (jobs == nullptr || njobs < 1
		|| (ninstalled > 0 && installed == nullptr))
		return -1;

	std::vector<Pkg> pkgs;
	if (!parse_catalog(json, njson, &pkgs))
		return -1;

	kpac_solv_pool *pool = kpac_solv_pool_create();
	if (pool == nullptr)
		return -1;
	if (kpac_solv_pool_load_base(pool, base_path) != 0) {
		kpac_solv_pool_free(pool);
		return -1;
	}

	for (size_t i = 0; i < ninstalled; i++) {
		if (installed[i].name == nullptr || installed[i].version == nullptr) {
			kpac_solv_pool_free(pool);
			return -1;
		}
	}
	for (size_t i = 0; i < pkgs.size(); i++) {
		for (size_t j = i + 1; j < pkgs.size(); j++) {
			if (pkgs[i].name == pkgs[j].name
				&& pkgs[i].version == pkgs[j].version) {
				kpac_solv_pool_free(pool);
				return -1;
			}
		}
	}

	/* Each add copies the dependency text. The next package may
	   reallocate the store, so add before filling the next one. */
	std::vector<kpac_solv_dep> store;
	for (size_t i = 0; i < ninstalled; i++) {
		const Pkg *pkg = find_pkg(pkgs, installed[i].name, installed[i].version);
		if (pkg == nullptr) {
			/* The catalog no longer carries this version: an update
			   replaced it, or the package left the channel. It enters
			   the pool by name and version so the solver can upgrade
			   it. The helper solves again from its own records. */
			kpac_solv_pkg bare;
			bare.name = installed[i].name;
			bare.version = installed[i].version;
			bare.install_reason = installed[i].install_reason;
			bare.deps = nullptr;
			bare.ndeps = 0;
			if (kpac_solv_pool_add_installed(pool, &bare, 1) != 0) {
				kpac_solv_pool_free(pool);
				return -1;
			}
			continue;
		}
		size_t begin = 0;
		fill_deps(*pkg, &store, &begin);
		kpac_solv_pkg row;
		row.name = pkg->name.c_str();
		row.version = pkg->version.c_str();
		row.install_reason = installed[i].install_reason;
		row.deps = pkg->deps.empty() ? nullptr : &store[begin];
		row.ndeps = pkg->deps.size();
		if (kpac_solv_pool_add_installed(pool, &row, 1) != 0) {
			kpac_solv_pool_free(pool);
			return -1;
		}
	}

	for (size_t i = 0; i < pkgs.size(); i++) {
		if (same_installed(pkgs[i], installed, ninstalled))
			continue;
		size_t begin = 0;
		fill_deps(pkgs[i], &store, &begin);
		kpac_solv_pkg row;
		row.name = pkgs[i].name.c_str();
		row.version = pkgs[i].version.c_str();
		row.install_reason = nullptr;
		row.deps = pkgs[i].deps.empty() ? nullptr : &store[begin];
		row.ndeps = pkgs[i].deps.size();
		if (kpac_solv_pool_add_available(pool, &row, 1) != 0) {
			kpac_solv_pool_free(pool);
			return -1;
		}
	}

	std::string missing = absent_removes(jobs, njobs, installed, ninstalled);
	if (!missing.empty()) {
		kpac_solv_pool_free(pool);
		view->sentence = dup_str(missing);
		if (view->sentence == nullptr)
			return -1;
		return 0;
	}

	if (kpac_solv_plan_jobs(pool, jobs, njobs, &view->plan) != 0) {
		kpac_solv_pool_free(pool);
		return -1;
	}
	kpac_solv_pool_free(pool);

	if (view->plan.problems != nullptr && view->plan.problems[0] != '\0') {
		view->sentence = dup_c(view->plan.problems);
		if (view->sentence == nullptr) {
			kpac_install_view_free(view);
			return -1;
		}
		return 0;
	}

	if (fill_downloads(view, pkgs) != 0) {
		kpac_install_view_free(view);
		return -1;
	}
	std::string sentence = sentence_for(view, jobs, njobs, installed,
		ninstalled);
	view->sentence = dup_str(sentence);
	if (view->sentence == nullptr) {
		kpac_install_view_free(view);
		return -1;
	}
	return 0;
}

extern "C" int
kpac_install_plan_catalog(const char *base_path, const char *json,
	size_t njson, const kpac_install_installed *installed,
	size_t ninstalled, const kpac_solv_job *job, kpac_install_view *view)
{
	if (job == nullptr)
		return kpac_install_plan_catalog_jobs(base_path, json, njson,
			installed, ninstalled, nullptr, 0, view);
	return kpac_install_plan_catalog_jobs(base_path, json, njson, installed,
		ninstalled, job, 1, view);
}

extern "C" void
kpac_install_view_free(kpac_install_view *view)
{
	if (view == nullptr)
		return;
	kpac_solv_plan_free(&view->plan);
	if (view->downloads != nullptr) {
		for (size_t i = 0; i < view->ndownloads; i++) {
			free(view->downloads[i].name);
			free(view->downloads[i].version);
			free(view->downloads[i].filename);
			free(view->downloads[i].sha256);
		}
		free(view->downloads);
	}
	free(view->sentence);
	memset(view, 0, sizeof(*view));
}
