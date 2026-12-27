#include "Catalog.h"
#include "Helper.h"
#include "Http.h"
#include "Inspect.h"

#include "kpac.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/stat.h>

static int g_fails = 0;

static void
Expect(bool ok, const char* what)
{
	if (ok)
		return;
	fprintf(stderr, "fail: %s\n", what);
	g_fails++;
}

static DepotPackage
Sample(const char* name, const char* category, const char* tier, bool featured)
{
	DepotPackage pkg;
	pkg.name = name;
	pkg.version = "1.0";
	pkg.category = category;
	pkg.summary = std::string(name) + " summary";
	pkg.filename = "sample.kpac";
	pkg.sha256.assign(64, 'a');
	pkg.download_url = "/depot/files/sample.kpac";
	pkg.ui_tier = tier;
	pkg.featured = featured;
	pkg.size_bytes = 10;
	return pkg;
}

static void
TestLayout()
{
	const char* json =
		"{\"count\":1,\"catalog_etag\":\"e\",\"packages\":[{"
		"\"name\":\"iceweasel\",\"display_name\":\"Iceweasel\","
		"\"version\":\"153\",\"category\":\"Internet & Networking\","
		"\"summary\":\"Web browser\",\"description\":\"d\","
		"\"filename\":\"iceweasel.kpac\",\"size_bytes\":12,"
		"\"sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
		"\"download_url\":\"/depot/files/iceweasel.kpac\","
		"\"ui_tier\":\"port\",\"ui_tier_label\":\"Integrated Port\","
		"\"featured\":true}]}";
	std::string error;
	DepotCatalog parsed;
	Expect(CatalogFromJson(json, strlen(json), &parsed, &error), "layout json");
	if (!parsed.packages.empty()) {
		const DepotPackage& pkg = parsed.packages[0];
		Expect(pkg.featured, "featured flag");
		Expect(pkg.display_name == "Iceweasel", "display name");
		Expect(pkg.ui_tier == "port", "ui tier");
		Expect(pkg.ui_tier_label == "Integrated Port", "tier label");
		Expect(PackageDisplayName(pkg) == "Iceweasel", "shown name");
		Expect(PackageTierLabel(pkg) == "Integrated Port", "shown tier");
	}

	DepotCatalog catalog;
	catalog.packages.push_back(
		Sample("aboutsystem", "System & Utilities", "native", false));
	catalog.packages.push_back(
		Sample("ardour", "Multimedia & Audio", "native", false));
	catalog.packages.push_back(
		Sample("iceweasel", "Internet & Networking", "port", true));
	catalog.packages.push_back(
		Sample("stylededit", "System & Utilities", "native", true));
	catalog.packages.push_back(
		Sample("btop", "Command-line Tools", "cli", false));
	catalog.packages.push_back(
		Sample("deskbar", "System & Utilities", "native", false));
	catalog.packages[3].display_name = "StyledEdit";

	InstalledPackage system;
	system.name = "aboutsystem";
	system.version = "1.0";
	system.installed_by = "system";
	InstalledPackage core;
	core.name = "deskbar";
	core.version = "1.0";
	core.installed_by = "admin";
	InstalledPackage added;
	added.name = "ardour";
	added.version = "0.9";
	added.installed_by = "admin";
	std::vector<InstalledPackage> rows;
	rows.push_back(system);
	rows.push_back(core);
	rows.push_back(added);
	ApplyInstalled(&catalog, rows);

	Expect(CountShown(catalog, kCategoryAll, "") == 6, "all count");
	Expect(CountShown(catalog, kCategoryFeatured, "") == 2, "featured count");
	Expect(CountShown(catalog, "System & Utilities", "") == 3, "system count");
	Expect(CountShown(catalog, kCategoryAll, "native") == 4, "native tier");
	Expect(CountShown(catalog, kCategoryAll, "port") == 1, "port tier");
	Expect(CountShown(catalog, kCategoryAll, "cli") == 1, "cli tier");
	Expect(CountShown(catalog, "Multimedia & Audio", "port") == 0,
		"tier inside category");
	Expect(PackageShown(catalog.packages[1], "Multimedia & Audio", "ardour",
		"native"), "search inside tier");
	Expect(!PackageShown(catalog.packages[1], "Multimedia & Audio", "ardour",
		"cli"), "search misses other tier");
	Expect(PackageShown(catalog.packages[3], kCategoryAll, "styled", ""),
		"display name search");
	Expect(PackageShown(catalog.packages[2], kCategoryFeatured, "", ""),
		"featured package");
	Expect(!PackageShown(catalog.packages[0], kCategoryFeatured, "", ""),
		"plain package is not featured");

	Expect(PackageBuiltIn(catalog.packages[0]), "aboutsystem built in");
	Expect(strcmp(PackageState(catalog.packages[0]), "Built in") == 0,
		"aboutsystem state");
	Expect(!PackageShown(catalog.packages[0], kCategoryInstalled, "", ""),
		"built in stays out of installed");
	Expect(PackageBuiltIn(catalog.packages[5]), "deskbar built in");
	Expect(!PackageShown(catalog.packages[5], kCategoryInstalled, "", ""),
		"core stays out of installed");
	Expect(PackageShown(catalog.packages[1], kCategoryInstalled, "", ""),
		"user package is installed");
	Expect(strcmp(PackageState(catalog.packages[1]), "Update") == 0,
		"user package update");
	Expect(PackageShown(catalog.packages[1], kCategoryUpdates, "", ""),
		"user update listed");
	Expect(!PackageShown(catalog.packages[0], kCategoryUpdates, "", ""),
		"built in without a newer version is no update");
	catalog.packages[0].version = "9.0";
	Expect(PackageShown(catalog.packages[0], kCategoryUpdates, "", ""),
		"built in update listed");
	Expect(strcmp(PackageState(catalog.packages[0]), "Update") == 0,
		"built in update state");
	Expect(!PackageShown(catalog.packages[0], kCategoryInstalled, "", ""),
		"built in update stays out of installed");
	Expect(CountShown(catalog, kCategoryInstalled, "") == 1, "installed count");
	Expect(!UserAdded(system), "system row is not user added");
	Expect(UserAdded(added), "admin row is user added");
	Expect(CoreImagePackage("Depot"), "depot is core");
	Expect(!CoreImagePackage("aboutsystem"), "aboutsystem is not core");
	Expect(PackageDisplayName(catalog.packages[1]) == "ardour",
		"package id when there is no display name");
	Expect(PackageTierLabel(catalog.packages[4]) == "CLI / Terminal",
		"cli tier label");
}

static const char kCatalog[] =
	"{\n"
	"  \"os_version\": \"2026.4\",\n"
	"  \"arch\": \"x86_64\",\n"
	"  \"count\": 1,\n"
	"  \"catalog_etag\": \"\\\"etag\\\"\",\n"
	"  \"packages\": [\n"
	"    {\n"
	"      \"name\": \"wget\",\n"
	"      \"version\": \"1.24.5-1\",\n"
	"      \"os_version\": \"2026.4\",\n"
	"      \"arch\": \"x86_64\",\n"
	"      \"category\": \"Network\",\n"
	"      \"summary\": \"GNU command-line file retriever\",\n"
	"      \"description\": \"Quote \\\" and \\\\ path\",\n"
	"      \"filename\": \"wget-1.24.5-1-x86_64.kpac\",\n"
	"      \"size_bytes\": 542100,\n"
	"      \"sha256\": \"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\",\n"
	"      \"depends\": [\"glibc\", \"openssl\"],\n"
	"      \"signature\": \"ignored\",\n"
	"      \"download_url\": \"/depot/files/2026.4/x86_64/wget-1.24.5-1-x86_64.kpac\",\n"
	"      \"updated_at\": \"2026-12-15T19:45:00+00:00\"\n"
	"    }\n"
	"  ]\n"
	"}\n";

int
main()
{
	std::string version;
	Expect(ReadVersionId("NAME=\"Kanso\"\nVERSION_ID=2026.4\n", &version)
		&& version == "2026.4", "unquoted version");
	Expect(ReadVersionId("VERSION_ID=\"2026.4\"\n", &version)
		&& version == "2026.4", "quoted version");
	Expect(!ReadVersionId("NAME=Kanso\n", &version), "missing version");

	std::string error;
	DepotCatalog catalog;
	Expect(CatalogFromJson(kCatalog, strlen(kCatalog), &catalog, &error),
		"parse catalog");
	Expect(error.empty(), "parse error empty");
	Expect(catalog.packages.size() == 1, "one package");
	if (catalog.packages.size() == 1) {
		const DepotPackage& pkg = catalog.packages[0];
		Expect(pkg.name == "wget", "name");
		Expect(pkg.version == "1.24.5-1", "version");
		Expect(pkg.category == "Network", "category");
		Expect(pkg.summary == "GNU command-line file retriever", "summary");
		Expect(pkg.description == "Quote \" and \\ path", "description");
		Expect(pkg.size_bytes == 542100, "size");
		Expect(pkg.sha256.size() == 64, "sha length");
		Expect(pkg.download_url[0] == '/', "download path");
		Expect(!pkg.featured, "featured defaults off");
		Expect(pkg.display_name.empty(), "display name defaults empty");
		Expect(pkg.ui_tier.empty(), "tier defaults empty");
		Expect(CountShown(catalog, kCategoryAll, "") == 1, "all count");
		Expect(CountShown(catalog, "Network", "") == 1, "category count");
		Expect(CountShown(catalog, kCategoryFeatured, "") == 0, "no featured");
		Expect(CountShown(catalog, kCategoryAll, "native") == 0,
			"empty tier is not native");
	}
	Expect(catalog.etag == "\"etag\"", "etag");

	Expect(!CatalogFromJson("{", 1, &catalog, &error), "broken json");
	Expect(!error.empty(), "broken json explains");

	Expect(CatalogUrl("2026.4")
		== "https://kansoos.com/api/depot/v1/packages?os_version=2026.4&arch=x86_64",
		"catalog url");
	Expect(UrlIsDepot("https://kansoos.com/depot/files/a"), "host https");
	Expect(UrlIsDepot("https://KANSOOS.COM:443/a"), "host port");
	Expect(!UrlIsDepot("http://kansoos.com/a"), "plain http");
	Expect(!UrlIsDepot("https://user@kansoos.com/a"), "userinfo");
	Expect(!UrlIsDepot("https://kansoos.com.evil/a"), "suffix host");
	Expect(!UrlIsDepot("https://evil.com/a"), "other host");
	Expect(!UrlIsDepot("https://kansoos.com:8443/a"), "other port");
	Expect(PackageUrl("/depot/files/2026.4/x86_64/wget.kpac")
		== "https://kansoos.com/depot/files/2026.4/x86_64/wget.kpac",
		"prefix path");
	Expect(PackageUrl("https://evil.example/wget.kpac").empty(),
		"reject other download host");

	InstalledPackage row;
	row.name = "wget";
	row.version = "1.0.0";
	std::vector<InstalledPackage> installed;
	installed.push_back(row);
	CatalogFromJson(kCatalog, strlen(kCatalog), &catalog, &error);
	ApplyInstalled(&catalog, installed);
	Expect(catalog.packages[0].installed, "marked installed");
	Expect(catalog.packages[0].installed_version == "1.0.0",
		"installed version");
	Expect(PackageShown(catalog.packages[0], "Network", ""), "category");
	Expect(PackageShown(catalog.packages[0], "Network", "gnu"), "search");
	Expect(!PackageShown(catalog.packages[0], "Network", "zzz"), "search miss");
	Expect(PackageShown(catalog.packages[0], kCategoryInstalled, ""),
		"installed filter");
	Expect(PackageShown(catalog.packages[0], kCategoryUpdates, ""),
		"updates when catalog is newer");
	catalog.packages[0].installed_version = "1.24.5-1";
	Expect(!PackageShown(catalog.packages[0], kCategoryUpdates, ""),
		"equal version is not an update");
	catalog.packages[0].installed_version = "9.0";
	Expect(!PackageShown(catalog.packages[0], kCategoryUpdates, ""),
		"older catalog is not an update");
	catalog.packages[0].installed = false;
	Expect(!PackageShown(catalog.packages[0], kCategoryUpdates, ""),
		"not installed is not an update");

	Expect(CatalogNewer("1.9", "1.10"), "1.9 < 1.10");
	Expect(!CatalogNewer("1.10", "1.9"), "1.10 is not older than 1.9");
	Expect(!CatalogNewer("1.10", "1.10"), "equal versions");
	Expect(CatalogNewer("1.0-1", "1.0-2"), "1.0-1 < 1.0-2");
	Expect(!CatalogNewer("1.0-2", "1.0-1"), "1.0-2 is not older than 1.0-1");
	Expect(CatalogNewer("1.0", "1:1.0"), "epoch 0 < epoch 1");
	Expect(!CatalogNewer("1:1.0", "1.0"), "epoch 1 is not older than epoch 0");
	Expect(CatalogNewer("1:1.0", "2:1.0"), "epoch 1 < epoch 2");
	Expect(!CatalogNewer("", "1.0"), "empty installed");
	Expect(!CatalogNewer(nullptr, "1.0"), "null installed");

	const char kEmpty[] =
		"{\"count\":0,\"catalog_etag\":\"e\",\"packages\":[]}";
	Expect(CatalogFromJson(kEmpty, strlen(kEmpty), &catalog, &error)
		&& error.empty() && catalog.packages.empty(), "empty catalog");

	Expect(HelperAccepts("admin", "secret", nullptr) == 1, "install creds");
	Expect(HelperAccepts("admin", "secret", "wget") == 1, "remove creds");
	Expect(HelperAccepts("ad min", "secret", nullptr) == 0, "user space");
	Expect(HelperAccepts("admin", "sec\nret", nullptr) == 0, "pass newline");
	Expect(HelperAccepts("", "secret", nullptr) == 0, "empty user");
	HelperResult reply;
	Expect(HelperApplyReply("STEP install searxng 1\nOK\n", &reply) == 0
		&& reply.status == 0, "apply ok");
	Expect(HelperApplyReply("NEED searxng >= 1\n", &reply) == 0
		&& reply.status != 0 && reply.line.find("searxng >= 1")
			!= std::string::npos, "apply need");
	Expect(HelperApplyReply("ERROR not signed by the Kanso key\n", &reply) == 0
		&& reply.status != 0 && reply.line == "not signed by the Kanso key",
		"apply error");
	Expect(HelperApplyReply("\x1eSTATUS 9\n", &reply) == 0
		&& reply.status == 9, "apply password");
	Expect(HelperApplyReply("", &reply) == -1, "apply no answer");

	HttpBody http;
	Expect(HttpGet("http://kansoos.com/a", nullptr, 128, "Depot", &http) != 0,
		"http refused");
	Expect(HttpGet("https://evil.com/a", nullptr, 128, "Depot", &http) != 0,
		"other host refused");

	std::string sentence;
	StatusSentence(11, "kpac-activate: signature required", false, &sentence);
	Expect(sentence == "Not signed by the Kanso key", "status 11");
	StatusSentence(4, "", false, &sentence);
	Expect(sentence == "Damaged download", "status 4");
	StatusSentence(9, "", true, &sentence);
	Expect(sentence == "Wrong password or not an administrator", "status 9");
	StatusSentence(0, "", true, &sentence);
	Expect(sentence == "Removed", "removed");
	StatusSentence(8, "kpac-activate: bad request", false, &sentence);
	Expect(sentence.find("Install failed (status 8)") == 0, "other status");
	Expect(sentence.find("bad request") != std::string::npos, "helper line");

	uint8_t header[176];
	memset(header, 0, sizeof(header));
	memcpy(header, "KPAC", 4);
	header[4] = 1;
	header[6] = 176;
	Expect(NetFromHeader(header, sizeof(header)) == 0, "net yes");
	header[106] = 1;
	Expect(NetFromHeader(header, sizeof(header)) == 1, "net no");
	header[106] = 2;
	Expect(NetFromHeader(header, sizeof(header)) == -1, "net other");
	Expect(NetFromHeader(header, 10) == -1, "short header");
	header[4] = 2;
	header[106] = 0;
	Expect(NetFromHeader(header, sizeof(header)) == 0, "net v2");
	header[4] = 3;
	Expect(NetFromHeader(header, sizeof(header)) == -1, "net v3");

	char dir[] = "/tmp/depot-catalog-XXXXXX";
	if (mkdtemp(dir) == nullptr) {
		fprintf(stderr, "fail: temp dir\n");
		return 1;
	}
	std::string path = std::string(dir) + "/empty";
	FILE* fp = fopen(path.c_str(), "wb");
	Expect(fp != nullptr, "empty file");
	if (fp != nullptr)
		fclose(fp);
	Expect(Sha256Matches(path.c_str(),
		"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")
		== 0, "empty sha");
	Expect(Sha256Matches(path.c_str(),
		"E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855")
		== 0, "empty sha upper");
	fp = fopen(path.c_str(), "wb");
	if (fp != nullptr) {
		fputs("hi\n", fp);
		fclose(fp);
	}
	Expect(Sha256Matches(path.c_str(),
		"98ea6e4f216f2fb4b69fff9b3a44842c38686ca685f3f55dc48c5d3fb1107be4")
		== 0, "hi sha");
	Expect(Sha256Matches(path.c_str(),
		"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")
		!= 0, "sha mismatch");
	Expect(SaveCache(dir, kCatalog, "\"etag\""), "save cache");
	std::string body;
	std::string etag;
	Expect(LoadCache(dir, &body, &etag) && etag == "\"etag\"", "load cache");
	std::string stamp;
	Expect(CacheStamp(dir, &stamp) && stamp.find("Last updated ") == 0,
		"stamp");
	std::string stage = std::string(dir) + "/stage";
	std::string meta_path = std::string(dir) + "/fetch.meta";
	std::string kpac_path = std::string(dir) + "/fetch.kpac";
	Expect(mkdir(stage.c_str(), 0755) == 0, "fetch stage");
	fp = fopen(meta_path.c_str(), "wb");
	Expect(fp != nullptr, "fetch meta");
	if (fp != nullptr) {
		fputs("name fetchcli\nversion 1.0.0\narchitecture x86_64\n"
			"summary Fetch\nprovides fetchcli = 1.0.0\n"
			"requires kanso_base >= 2026.4\nkind cli\nnet yes\n"
			"fetch\tusr/libexec/kanso-cli/fetchcli/fetchcli\t0755\t"
			"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
			"\t11\thttps://x.ai/cli/unified/agent\n"
			"cli\tfetchcli\t/usr/libexec/kanso-cli/fetchcli/fetchcli\t.grok\n",
			fp);
		fclose(fp);
	}
	Expect(kpac_create(stage.c_str(), meta_path.c_str(), kpac_path.c_str())
		== KPAC_OK, "create fetch");
	std::string hosts;
	Expect(FetchHosts(kpac_path.c_str(), &hosts) == 0, "fetch hosts rc");
	Expect(hosts == "x.ai", "fetch host x.ai");
	Expect(PackageCpuOk(kpac_path.c_str()) == 1, "cpu level 0");
	Expect(FetchHosts(path.c_str(), &hosts) == -1, "hosts of a text file");
	unlink(kpac_path.c_str());
	unlink(meta_path.c_str());
	rmdir(stage.c_str());
	unlink(path.c_str());
	std::string json = std::string(dir) + "/catalog.json";
	std::string etag_path = std::string(dir) + "/catalog.etag";
	unlink(json.c_str());
	unlink(etag_path.c_str());
	rmdir(dir);

	TestLayout();

	if (g_fails != 0) {
		fprintf(stderr, "%d failed\n", g_fails);
		return 1;
	}
	printf("ok\n");
	return 0;
}
