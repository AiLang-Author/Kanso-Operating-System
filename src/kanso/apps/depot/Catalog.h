#ifndef DEPOT_CATALOG_H
#define DEPOT_CATALOG_H

#include <stdint.h>

#include <string>
#include <vector>

// One package object from the depot catalog. Trust is not taken from
// these strings. The helper decides that from the file.
struct DepotPackage {
	std::string name;
	std::string version;
	std::string category;
	std::string summary;
	std::string description;
	std::string filename;
	std::string sha256;
	std::string download_url;
	uint64_t size_bytes;
	bool installed;
	std::string installed_version;
};

struct DepotCatalog {
	std::string etag;
	std::vector<DepotPackage> packages;
};

struct InstalledPackage {
	std::string name;
	std::string version;
	std::string trust;
	/* "cli" or "app" from the helper. Empty means the helper did not say. */
	std::string category;
};

// Left-hand entries that are not catalog categories.
static const char kCategoryInstalled[] = "Installed";
static const char kCategoryUpdates[] = "Updates";
static const char kCategoryCli[] = "Command-line tool";

// Largest package the helper will read.
static const uint64_t kDepotMaxPackage = 1280ull * 1024ull * 1024ull;

bool ReadVersionId(const std::string &text, std::string *version);
bool ReadOsVersion(std::string *version);

bool CatalogFromJson(const char *text, size_t n, DepotCatalog *out,
	std::string *error);

std::string CatalogUrl(const std::string &version);
std::string PackageUrl(const std::string &download_url);
bool UrlIsDepot(const char *url);

void ApplyInstalled(DepotCatalog *catalog,
	const std::vector<InstalledPackage> &installed);

// True when catalog_version is newer than installed_version.
// libsolv pool_evrcmp_str, EVRCMP_COMPARE. Equal versions are not newer.
bool CatalogNewer(const char *installed_version, const char *catalog_version);

bool PackageShown(const DepotPackage &pkg, const std::string &category,
	const std::string &query);
bool QueryMatches(const std::string &name, const std::string &summary,
	const std::string &query);

std::string FormatBytes(uint64_t n);
void StatusSentence(int status, const char *helper_line, bool remove,
	std::string *out);

bool SaveCache(const std::string &dir, const std::string &body,
	const std::string &etag);
bool LoadCache(const std::string &dir, std::string *body, std::string *etag);
bool CacheStamp(const std::string &dir, std::string *stamp);

#endif
