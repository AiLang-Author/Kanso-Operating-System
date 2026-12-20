#ifndef DEPOT_CATALOG_H
#define DEPOT_CATALOG_H

#include <stdint.h>

#include <string>
#include <vector>

// One package object from the depot catalog. Trust is not taken from
// these strings. The helper decides that from the file.
struct DepotPackage {
	std::string name;
	std::string display_name;
	std::string version;
	std::string category;
	std::string summary;
	std::string description;
	std::string filename;
	std::string sha256;
	std::string download_url;
	std::string ui_tier;
	std::string ui_tier_label;
	uint64_t size_bytes;
	bool installed;
	bool featured;
	std::string installed_version;
	/* "system" for a program the image seeded. Empty when it is not installed. */
	std::string installed_by;
};

struct DepotCatalog {
	std::string etag;
	std::vector<DepotPackage> packages;
};

struct InstalledPackage {
	std::string name;
	std::string version;
	std::string trust;
	/* "system" when the image seeded the row. A store install is "admin". */
	std::string installed_by;
	/* "cli" or "app" from the helper. Empty means the helper did not say. */
	std::string category;
};

// Left-hand entries that are not catalog categories.
static const char kCategoryFeatured[] = "Featured";
static const char kCategoryAll[] = "All";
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

// tier is "" for every tier, or native, port, or cli.
bool PackageShown(const DepotPackage &pkg, const std::string &category,
	const std::string &query, const std::string &tier = std::string());
bool QueryMatches(const std::string &name, const std::string &summary,
	const std::string &query);

// Deskbar, Tracker, the App Store, DriveSetup, and the Installer.
// kpac_deactivate refuses these names.
bool CoreImagePackage(const std::string &name);
// A core program, or a package the image seeded (installed_by system).
bool PackageBuiltIn(const DepotPackage &pkg);
// An installed package the user added. Image programs are not.
bool UserAdded(const InstalledPackage &row);
const char *PackageState(const DepotPackage &pkg);
std::string PackageDisplayName(const DepotPackage &pkg);
std::string PackageTierLabel(const DepotPackage &pkg);
int CountShown(const DepotCatalog &catalog, const std::string &category,
	const std::string &tier = std::string());

std::string FormatBytes(uint64_t n);
void StatusSentence(int status, const char *helper_line, bool remove,
	std::string *out);

bool SaveCache(const std::string &dir, const std::string &body,
	const std::string &etag);
bool LoadCache(const std::string &dir, std::string *body, std::string *etag);
bool CacheStamp(const std::string &dir, std::string *stamp);

#endif
