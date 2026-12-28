#include "Catalog.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <solv/evr.h>
#include <solv/pool.h>

#include <algorithm>

namespace {

struct Cur {
	const char *s;
	size_t n;
	size_t i;
	std::string *error;
};

void
Fail(Cur *c, const char *why)
{
	if (c->error != nullptr && c->error->empty())
		*c->error = why;
}

void
SkipWs(Cur *c)
{
	while (c->i < c->n) {
		char ch = c->s[c->i];
		if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r')
			break;
		c->i++;
	}
}

bool
Eat(Cur *c, char ch)
{
	SkipWs(c);
	if (c->i >= c->n || c->s[c->i] != ch) {
		Fail(c, "catalog is not valid JSON");
		return false;
	}
	c->i++;
	return true;
}

bool
Peek(Cur *c, char ch)
{
	SkipWs(c);
	return c->i < c->n && c->s[c->i] == ch;
}

void
AppendUtf8(std::string *out, unsigned cp)
{
	if (cp < 0x80) {
		out->push_back((char)cp);
		return;
	}
	if (cp < 0x800) {
		out->push_back((char)(0xc0 | (cp >> 6)));
		out->push_back((char)(0x80 | (cp & 0x3f)));
		return;
	}
	out->push_back((char)(0xe0 | (cp >> 12)));
	out->push_back((char)(0x80 | ((cp >> 6) & 0x3f)));
	out->push_back((char)(0x80 | (cp & 0x3f)));
}

int
HexNibble(char ch)
{
	if (ch >= '0' && ch <= '9')
		return ch - '0';
	if (ch >= 'a' && ch <= 'f')
		return ch - 'a' + 10;
	if (ch >= 'A' && ch <= 'F')
		return ch - 'A' + 10;
	return -1;
}

bool
ParseString(Cur *c, std::string *out)
{
	if (!Eat(c, '"'))
		return false;
	out->clear();
	while (c->i < c->n) {
		unsigned char ch = (unsigned char)c->s[c->i++];
		if (ch == '"')
			return true;
		if (ch == '\\') {
			if (c->i >= c->n) {
				Fail(c, "catalog is not valid JSON");
				return false;
			}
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
				if (c->i + 4 > c->n) {
					Fail(c, "catalog is not valid JSON");
					return false;
				}
				unsigned cp = 0;
				for (int k = 0; k < 4; k++) {
					int n = HexNibble(c->s[c->i++]);
					if (n < 0) {
						Fail(c, "catalog is not valid JSON");
						return false;
					}
					cp = (cp << 4) | (unsigned)n;
				}
				if (cp >= 0xd800 && cp <= 0xdfff) {
					Fail(c, "catalog is not valid JSON");
					return false;
				}
				AppendUtf8(out, cp);
			} else {
				Fail(c, "catalog is not valid JSON");
				return false;
			}
		} else if (ch < 0x20) {
			Fail(c, "catalog is not valid JSON");
			return false;
		} else
			out->push_back((char)ch);
		if (out->size() > 65536) {
			Fail(c, "catalog field is too long");
			return false;
		}
	}
	Fail(c, "catalog is not valid JSON");
	return false;
}

bool SkipValue(Cur *c, int depth);

bool
SkipNumber(Cur *c)
{
	SkipWs(c);
	if (c->i < c->n && c->s[c->i] == '-')
		c->i++;
	if (c->i >= c->n || c->s[c->i] < '0' || c->s[c->i] > '9') {
		Fail(c, "catalog is not valid JSON");
		return false;
	}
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
	return true;
}

bool
SkipLiteral(Cur *c, const char *lit)
{
	SkipWs(c);
	size_t n = strlen(lit);
	if (c->i + n > c->n || memcmp(c->s + c->i, lit, n) != 0) {
		Fail(c, "catalog is not valid JSON");
		return false;
	}
	c->i += n;
	return true;
}

bool
SkipValue(Cur *c, int depth)
{
	if (depth > 8) {
		Fail(c, "catalog is not valid JSON");
		return false;
	}
	SkipWs(c);
	if (c->i >= c->n) {
		Fail(c, "catalog is not valid JSON");
		return false;
	}
	char ch = c->s[c->i];
	if (ch == '"') {
		std::string ignored;
		return ParseString(c, &ignored);
	}
	if (ch == '{') {
		if (!Eat(c, '{'))
			return false;
		SkipWs(c);
		if (Peek(c, '}'))
			return Eat(c, '}');
		for (;;) {
			std::string key;
			if (!ParseString(c, &key) || !Eat(c, ':'))
				return false;
			if (!SkipValue(c, depth + 1))
				return false;
			SkipWs(c);
			if (Peek(c, '}'))
				return Eat(c, '}');
			if (!Eat(c, ','))
				return false;
		}
	}
	if (ch == '[') {
		if (!Eat(c, '['))
			return false;
		SkipWs(c);
		if (Peek(c, ']'))
			return Eat(c, ']');
		for (;;) {
			if (!SkipValue(c, depth + 1))
				return false;
			SkipWs(c);
			if (Peek(c, ']'))
				return Eat(c, ']');
			if (!Eat(c, ','))
				return false;
		}
	}
	if (ch == '-' || (ch >= '0' && ch <= '9'))
		return SkipNumber(c);
	if (ch == 't')
		return SkipLiteral(c, "true");
	if (ch == 'f')
		return SkipLiteral(c, "false");
	if (ch == 'n')
		return SkipLiteral(c, "null");
	Fail(c, "catalog is not valid JSON");
	return false;
}

bool
ParseBool(Cur *c, bool *out)
{
	SkipWs(c);
	if (c->i + 4 <= c->n && memcmp(c->s + c->i, "true", 4) == 0) {
		c->i += 4;
		*out = true;
		return true;
	}
	if (c->i + 5 <= c->n && memcmp(c->s + c->i, "false", 5) == 0) {
		c->i += 5;
		*out = false;
		return true;
	}
	Fail(c, "catalog flag is not true or false");
	return false;
}

bool
ParseUint(Cur *c, uint64_t *out)
{
	SkipWs(c);
	if (c->i >= c->n || c->s[c->i] < '0' || c->s[c->i] > '9') {
		Fail(c, "catalog size is not a number");
		return false;
	}
	uint64_t v = 0;
	while (c->i < c->n && c->s[c->i] >= '0' && c->s[c->i] <= '9') {
		unsigned digit = (unsigned)(c->s[c->i] - '0');
		if (v > (UINT64_MAX - digit) / 10) {
			Fail(c, "catalog size is not a number");
			return false;
		}
		v = v * 10 + digit;
		c->i++;
	}
	if (c->i < c->n && (c->s[c->i] == '.' || c->s[c->i] == 'e'
			|| c->s[c->i] == 'E')) {
		Fail(c, "catalog size is not a number");
		return false;
	}
	*out = v;
	return true;
}

bool
PackageComplete(const DepotPackage &pkg)
{
	return !pkg.name.empty() && !pkg.version.empty()
		&& !pkg.filename.empty() && pkg.sha256.size() == 64
		&& !pkg.download_url.empty();
}

bool
ParsePackage(Cur *c, DepotPackage *pkg)
{
	if (!Eat(c, '{'))
		return false;
	*pkg = DepotPackage();
	pkg->size_bytes = 0;
	pkg->installed = false;
	SkipWs(c);
	if (Peek(c, '}')) {
		Eat(c, '}');
		Fail(c, "catalog package is missing a field");
		return false;
	}
	for (;;) {
		std::string key;
		if (!ParseString(c, &key) || !Eat(c, ':'))
			return false;
		if (key == "name") {
			if (!ParseString(c, &pkg->name))
				return false;
		} else if (key == "version") {
			if (!ParseString(c, &pkg->version))
				return false;
		} else if (key == "category") {
			if (!ParseString(c, &pkg->category))
				return false;
		} else if (key == "summary") {
			if (!ParseString(c, &pkg->summary))
				return false;
		} else if (key == "description") {
			if (!ParseString(c, &pkg->description))
				return false;
		} else if (key == "filename") {
			if (!ParseString(c, &pkg->filename))
				return false;
		} else if (key == "sha256") {
			if (!ParseString(c, &pkg->sha256))
				return false;
		} else if (key == "download_url") {
			if (!ParseString(c, &pkg->download_url))
				return false;
		} else if (key == "size_bytes") {
			if (!ParseUint(c, &pkg->size_bytes))
				return false;
		} else if (key == "display_name") {
			if (!ParseString(c, &pkg->display_name))
				return false;
		} else if (key == "ui_tier") {
			if (!ParseString(c, &pkg->ui_tier))
				return false;
		} else if (key == "ui_tier_label") {
			if (!ParseString(c, &pkg->ui_tier_label))
				return false;
		} else if (key == "featured") {
			if (!ParseBool(c, &pkg->featured))
				return false;
		} else if (!SkipValue(c, 1))
			return false;
		SkipWs(c);
		if (Peek(c, '}')) {
			if (!Eat(c, '}'))
				return false;
			if (!PackageComplete(*pkg)) {
				Fail(c, "catalog package is missing a field");
				return false;
			}
			return true;
		}
		if (!Eat(c, ','))
			return false;
	}
}

char
Fold(char ch)
{
	if (ch >= 'A' && ch <= 'Z')
		return (char)(ch - 'A' + 'a');
	return ch;
}

bool
ContainsFold(const std::string &hay, const std::string &needle)
{
	if (needle.empty())
		return true;
	if (needle.size() > hay.size())
		return false;
	for (size_t i = 0; i + needle.size() <= hay.size(); i++) {
		size_t j = 0;
		while (j < needle.size()
			&& Fold(hay[i + j]) == Fold(needle[j]))
			j++;
		if (j == needle.size())
			return true;
	}
	return false;
}

std::string
JoinPath(const std::string &dir, const char *leaf)
{
	if (!dir.empty() && dir[dir.size() - 1] == '/')
		return dir + leaf;
	return dir + "/" + leaf;
}

bool
WriteFile(const std::string &path, const std::string &body)
{
	std::string tmp = path + ".tmp";
	FILE *fp = fopen(tmp.c_str(), "wb");
	if (fp == nullptr)
		return false;
	size_t n = fwrite(body.data(), 1, body.size(), fp);
	if (fclose(fp) != 0 || n != body.size()) {
		remove(tmp.c_str());
		return false;
	}
	if (rename(tmp.c_str(), path.c_str()) != 0) {
		remove(tmp.c_str());
		return false;
	}
	return true;
}

bool
ReadFile(const std::string &path, std::string *body)
{
	FILE *fp = fopen(path.c_str(), "rb");
	if (fp == nullptr)
		return false;
	char buf[4096];
	body->clear();
	for (;;) {
		size_t n = fread(buf, 1, sizeof(buf), fp);
		if (n > 0)
			body->append(buf, n);
		if (n < sizeof(buf))
			break;
	}
	int bad = ferror(fp);
	fclose(fp);
	return bad == 0;
}

}  // namespace

bool
ReadVersionId(const std::string &text, std::string *version)
{
	if (version == nullptr)
		return false;
	version->clear();
	size_t i = 0;
	while (i < text.size()) {
		size_t end = text.find('\n', i);
		if (end == std::string::npos)
			end = text.size();
		std::string line = text.substr(i, end - i);
		if (!line.empty() && line[line.size() - 1] == '\r')
			line.erase(line.size() - 1);
		i = end < text.size() ? end + 1 : end;
		if (line.empty() || line[0] == '#')
			continue;
		const char *key = "VERSION_ID=";
		if (line.compare(0, strlen(key), key) != 0)
			continue;
		std::string value = line.substr(strlen(key));
		if (value.size() >= 2 && value[0] == '"'
			&& value[value.size() - 1] == '"')
			value = value.substr(1, value.size() - 2);
		if (value.empty() || value.find(' ') != std::string::npos)
			return false;
		*version = value;
		return true;
	}
	return false;
}

bool
ReadOsVersion(std::string *version)
{
	std::string text;
	if (!ReadFile("/etc/os-release", &text))
		return false;
	return ReadVersionId(text, version);
}

bool
CatalogFromJson(const char *text, size_t n, DepotCatalog *out,
	std::string *error)
{
	if (out == nullptr)
		return false;
	out->packages.clear();
	out->etag.clear();
	if (error != nullptr)
		error->clear();
	if (text == nullptr) {
		if (error != nullptr)
			*error = "catalog is not valid JSON";
		return false;
	}
	Cur c;
	c.s = text;
	c.n = n;
	c.i = 0;
	c.error = error;
	if (!Eat(&c, '{'))
		return false;
	SkipWs(&c);
	if (Peek(&c, '}')) {
		Fail(&c, "catalog has no packages");
		return false;
	}
	bool saw_packages = false;
	for (;;) {
		std::string key;
		if (!ParseString(&c, &key) || !Eat(&c, ':'))
			return false;
		if (key == "catalog_etag") {
			if (!ParseString(&c, &out->etag))
				return false;
		} else if (key == "packages") {
			if (!Eat(&c, '['))
				return false;
			saw_packages = true;
			SkipWs(&c);
			if (!Peek(&c, ']')) {
				for (;;) {
					DepotPackage pkg;
					if (!ParsePackage(&c, &pkg))
						return false;
					out->packages.push_back(pkg);
					SkipWs(&c);
					if (Peek(&c, ']'))
						break;
					if (!Eat(&c, ','))
						return false;
				}
			}
			if (!Eat(&c, ']'))
				return false;
		} else if (!SkipValue(&c, 1))
			return false;
		SkipWs(&c);
		if (Peek(&c, '}'))
			break;
		if (!Eat(&c, ','))
			return false;
	}
	if (!Eat(&c, '}'))
		return false;
	SkipWs(&c);
	if (c.i != c.n) {
		Fail(&c, "catalog is not valid JSON");
		return false;
	}
	if (!saw_packages) {
		Fail(&c, "catalog has no packages");
		return false;
	}
	std::sort(out->packages.begin(), out->packages.end(),
		[](const DepotPackage &a, const DepotPackage &b) {
			return a.name < b.name;
		});
	return true;
}

std::string
CatalogUrl(const std::string &version)
{
	std::string url =
		"https://kansoos.com/api/depot/v1/packages?os_version=";
	for (size_t i = 0; i < version.size(); i++) {
		unsigned char ch = (unsigned char)version[i];
		if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')
			|| (ch >= '0' && ch <= '9') || ch == '.' || ch == '_'
			|| ch == '-')
			url.push_back((char)ch);
		else {
			char hex[4];
			snprintf(hex, sizeof(hex), "%%%02X", ch);
			url += hex;
		}
	}
	url += "&arch=x86_64";
	return url;
}

bool
UrlIsDepot(const char *url)
{
	if (url == nullptr)
		return false;
	const char *scheme = "https://";
	size_t i = 0;
	for (; scheme[i] != '\0'; i++) {
		char ch = url[i];
		if (ch >= 'A' && ch <= 'Z')
			ch = (char)(ch - 'A' + 'a');
		if (ch != scheme[i])
			return false;
	}
	const char *host = url + i;
	if (*host == '\0' || *host == '/' || *host == '?' || *host == '#')
		return false;
	const char *p = host;
	while (*p != '\0' && *p != '/' && *p != '?' && *p != '#' && *p != ':') {
		if (*p == '@' || *p == '\\' || *p == ' ')
			return false;
		p++;
	}
	const char *expect = "kansoos.com";
	size_t host_len = (size_t)(p - host);
	if (host_len != strlen(expect))
		return false;
	for (size_t k = 0; k < host_len; k++) {
		char ch = host[k];
		if (ch >= 'A' && ch <= 'Z')
			ch = (char)(ch - 'A' + 'a');
		if (ch != expect[k])
			return false;
	}
	if (*p == ':') {
		if (p[1] != '4' || p[2] != '4' || p[3] != '3')
			return false;
		p += 4;
		if (*p != '\0' && *p != '/' && *p != '?' && *p != '#')
			return false;
	}
	return true;
}

std::string
PackageUrl(const std::string &download_url)
{
	if (download_url.empty())
		return std::string();
	if (download_url[0] == '/')
		return std::string("https://kansoos.com") + download_url;
	if (!UrlIsDepot(download_url.c_str()))
		return std::string();
	return download_url;
}

void
ApplyInstalled(DepotCatalog *catalog,
	const std::vector<InstalledPackage> &installed)
{
	if (catalog == nullptr)
		return;
	for (size_t i = 0; i < catalog->packages.size(); i++) {
		DepotPackage &pkg = catalog->packages[i];
		pkg.installed = false;
		pkg.installed_version.clear();
		pkg.installed_by.clear();
		for (size_t j = 0; j < installed.size(); j++) {
			if (installed[j].name == pkg.name) {
				pkg.installed = true;
				pkg.installed_version = installed[j].version;
				pkg.installed_by = installed[j].installed_by;
				break;
			}
		}
	}
}

bool
CatalogNewer(const char *installed_version, const char *catalog_version)
{
	if (installed_version == nullptr || catalog_version == nullptr)
		return false;
	if (installed_version[0] == '\0' || catalog_version[0] == '\0')
		return false;
	Pool *pool = pool_create();
	if (pool == nullptr)
		return false;
	int cmp = pool_evrcmp_str(pool, installed_version, catalog_version,
		EVRCMP_COMPARE);
	pool_free(pool);
	return cmp < 0;
}

bool
QueryMatches(const std::string &name, const std::string &summary,
	const std::string &query)
{
	if (query.empty())
		return true;
	return ContainsFold(name, query) || ContainsFold(summary, query);
}

bool
TierShown(const DepotPackage &pkg, const std::string &tier)
{
	if (tier.empty())
		return true;
	return pkg.ui_tier == tier;
}

bool
CoreImagePackage(const std::string &name)
{
	std::string low = name;
	for (size_t i = 0; i < low.size(); i++)
		low[i] = Fold(low[i]);
	return low == "deskbar" || low == "filemanager" || low == "tracker"
		|| low == "depot" || low == "drivesetup" || low == "installer";
}

bool
PackageBuiltIn(const DepotPackage &pkg)
{
	if (CoreImagePackage(pkg.name))
		return true;
	return pkg.installed && pkg.installed_by == "system";
}

bool
UserAdded(const InstalledPackage &row)
{
	if (row.installed_by == "system" || CoreImagePackage(row.name))
		return false;
	return !row.name.empty();
}

const char *
PackageState(const DepotPackage &pkg)
{
	// A program of the image can be updated too, just not removed.
	if (pkg.installed && CatalogNewer(pkg.installed_version.c_str(),
			pkg.version.c_str()))
		return "Update";
	if (PackageBuiltIn(pkg))
		return "Built in";
	if (pkg.installed)
		return "Installed";
	return "Install";
}

std::string
PackageDisplayName(const DepotPackage &pkg)
{
	if (!pkg.display_name.empty())
		return pkg.display_name;
	return pkg.name;
}

std::string
PackageTierLabel(const DepotPackage &pkg)
{
	if (!pkg.ui_tier_label.empty())
		return pkg.ui_tier_label;
	if (pkg.ui_tier == "native")
		return "Kanso Native";
	if (pkg.ui_tier == "port")
		return "Integrated Port";
	if (pkg.ui_tier == "cli")
		return "CLI / Terminal";
	return std::string();
}

bool
PackageShown(const DepotPackage &pkg, const std::string &category,
	const std::string &query, const std::string &tier)
{
	if (!QueryMatches(pkg.name, pkg.summary, query)
		&& !QueryMatches(pkg.display_name, "", query))
		return false;
	if (!TierShown(pkg, tier))
		return false;
	if (category == kCategoryAll || category.empty())
		return true;
	if (category == kCategoryFeatured)
		return pkg.featured;
	if (category == kCategoryInstalled)
		return pkg.installed && !PackageBuiltIn(pkg);
	if (category == kCategoryUpdates)
		return pkg.installed
			&& CatalogNewer(pkg.installed_version.c_str(), pkg.version.c_str());
	return pkg.category == category;
}

int
CountShown(const DepotCatalog &catalog, const std::string &category,
	const std::string &tier)
{
	int count = 0;
	for (size_t i = 0; i < catalog.packages.size(); i++) {
		if (PackageShown(catalog.packages[i], category, "", tier))
			count++;
	}
	return count;
}

std::string
FormatBytes(uint64_t n)
{
	char buf[64];
	if (n < 1024)
		snprintf(buf, sizeof(buf), "%llu bytes",
			(unsigned long long)n);
	else if (n < 1024ull * 1024ull)
		snprintf(buf, sizeof(buf), "%.1f KiB", (double)n / 1024.0);
	else
		snprintf(buf, sizeof(buf), "%.1f MiB",
			(double)n / (1024.0 * 1024.0));
	return std::string(buf);
}

void
StatusSentence(int status, const char *helper_line, bool remove,
	std::string *out)
{
	if (out == nullptr)
		return;
	if (status == 0) {
		*out = remove ? "Removed" : "Installed";
		return;
	}
	if (status == 9) {
		*out = "Wrong password or not an administrator";
		return;
	}
	if (status == 10) {
		*out = "Not a file";
		return;
	}
	if (status == 11) {
		*out = "Not signed by the Kanso key";
		return;
	}
	if (status == 4) {
		*out = "Damaged download";
		return;
	}
	if (status == 3) {
		*out = "Not a Kanso package";
		return;
	}
	if (status == 12 && !remove) {
		*out = "It needs other packages. Use kpac install in a Terminal";
		return;
	}
	char buf[80];
	snprintf(buf, sizeof(buf), "%s failed (status %d)",
		remove ? "Remove" : "Install", status);
	*out = buf;
	if (helper_line != nullptr && helper_line[0] != '\0') {
		*out += ". ";
		*out += helper_line;
	}
}

bool
SaveCache(const std::string &dir, const std::string &body,
	const std::string &etag)
{
	if (dir.empty())
		return false;
	if (!WriteFile(JoinPath(dir, "catalog.json"), body))
		return false;
	return WriteFile(JoinPath(dir, "catalog.etag"), etag);
}

bool
LoadCache(const std::string &dir, std::string *body, std::string *etag)
{
	if (body == nullptr || etag == nullptr)
		return false;
	if (!ReadFile(JoinPath(dir, "catalog.json"), body))
		return false;
	etag->clear();
	ReadFile(JoinPath(dir, "catalog.etag"), etag);
	while (!etag->empty()
		&& (etag->back() == '\n' || etag->back() == '\r'))
		etag->erase(etag->size() - 1);
	return true;
}

bool
CacheStamp(const std::string &dir, std::string *stamp)
{
	if (stamp == nullptr)
		return false;
	struct stat st;
	std::string path = JoinPath(dir, "catalog.json");
	if (stat(path.c_str(), &st) != 0)
		return false;
	struct tm tm;
	if (localtime_r(&st.st_mtime, &tm) == nullptr)
		return false;
	char buf[64];
	if (strftime(buf, sizeof(buf), "Last updated %Y-%m-%d %H:%M", &tm) == 0)
		return false;
	*stamp = buf;
	return true;
}
