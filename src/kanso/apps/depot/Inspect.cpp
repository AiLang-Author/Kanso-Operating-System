#include "Inspect.h"

#include "kpac.h"
#include "kpac_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/evp.h>

namespace {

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

int
ReadKey(uint8_t out[32])
{
	const char *path = "/usr/share/kanso/keys/kanso-packages-2026.pub";
	struct stat st;
	if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size != 32)
		return -1;
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return -1;
	size_t n = 0;
	while (n < 32) {
		ssize_t got = read(fd, out + n, 32 - n);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (got == 0)
			break;
		n += (size_t)got;
	}
	close(fd);
	if (n != 32) {
		explicit_bzero(out, 32);
		return -1;
	}
	return 0;
}

}  // namespace

int
NetFromHeader(const uint8_t *header, size_t n)
{
	if (header == nullptr || n < 108)
		return -1;
	if (memcmp(header, "KPAC", 4) != 0)
		return -1;
	unsigned version = (unsigned)header[4] | ((unsigned)header[5] << 8);
	unsigned header_size = (unsigned)header[6] | ((unsigned)header[7] << 8);
	if ((version != 1 && version != 2) || header_size != 176)
		return -1;
	unsigned net = (unsigned)header[106] | ((unsigned)header[107] << 8);
	if (net == 0 || net == 1)
		return (int)net;
	return -1;
}

static bool
HostListed(const std::string &list, const std::string &host)
{
	size_t at = 0;
	while (at <= list.size()) {
		size_t comma = list.find(", ", at);
		size_t end = comma == std::string::npos ? list.size() : comma;
		if (list.compare(at, end - at, host) == 0)
			return true;
		if (comma == std::string::npos)
			break;
		at = comma + 2;
	}
	return false;
}

static std::string
HostOf(const char *url)
{
	if (url == nullptr)
		return std::string();
	const char *scheme = strstr(url, "://");
	if (scheme == nullptr)
		return std::string();
	const char *host = scheme + 3;
	const char *end = host;
	while (*end != '\0' && *end != '/' && *end != ':' && *end != '?'
		&& *end != '#')
		end++;
	if (end == host)
		return std::string();
	return std::string(host, end);
}

int
FetchHosts(const char *path, std::string *hosts)
{
	if (hosts == nullptr)
		return -1;
	hosts->clear();
	if (path == nullptr)
		return -1;
	kpac *pkg = nullptr;
	if (kpac_open(path, &pkg) != KPAC_OK || pkg == nullptr)
		return -1;
	uint32_t n = kpac_member_count(pkg);
	for (uint32_t i = 0; i < n; i++) {
		kpac_member m;
		if (kpac_member_at(pkg, i, &m) != KPAC_OK)
			continue;
		if (m.kind != 4 || m.link_target == nullptr)
			continue;
		std::string host = HostOf(m.link_target);
		if (host.empty())
			continue;
		if (HostListed(*hosts, host))
			continue;
		if (!hosts->empty())
			*hosts += ", ";
		*hosts += host;
	}
	kpac_close(pkg);
	return 0;
}

int
PackageCpuOk(const char *path)
{
	if (path == nullptr)
		return -1;
	kpac *pkg = nullptr;
	if (kpac_open(path, &pkg) != KPAC_OK || pkg == nullptr)
		return -1;
	int ok = kpac_cpu_supports(pkg->cpu_level) ? 1 : 0;
	kpac_close(pkg);
	return ok;
}

int
Sha256Matches(const char *path, const char *expect)
{
	if (path == nullptr || expect == nullptr)
		return -1;
	for (int i = 0; i < 64; i++) {
		if (HexNibble(expect[i]) < 0)
			return -1;
	}
	if (expect[64] != '\0')
		return -1;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	EVP_MD_CTX *ctx = EVP_MD_CTX_new();
	if (ctx == nullptr || EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1) {
		EVP_MD_CTX_free(ctx);
		close(fd);
		return -1;
	}
	char buf[8192];
	for (;;) {
		ssize_t n = read(fd, buf, sizeof(buf));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			EVP_MD_CTX_free(ctx);
			close(fd);
			return -1;
		}
		if (n == 0)
			break;
		if (EVP_DigestUpdate(ctx, buf, (size_t)n) != 1) {
			EVP_MD_CTX_free(ctx);
			close(fd);
			return -1;
		}
	}
	close(fd);
	unsigned char dig[32];
	unsigned int dig_len = 0;
	if (EVP_DigestFinal_ex(ctx, dig, &dig_len) != 1 || dig_len != 32) {
		EVP_MD_CTX_free(ctx);
		return -1;
	}
	EVP_MD_CTX_free(ctx);
	for (int i = 0; i < 32; i++) {
		int hi = HexNibble(expect[i * 2]);
		int lo = HexNibble(expect[i * 2 + 1]);
		if (((hi << 4) | lo) != dig[i])
			return -1;
	}
	return 0;
}

int
SignedByKanso(const char *path)
{
	uint8_t key[32];
	if (ReadKey(key) != 0)
		return -1;
	kpac *pkg = nullptr;
	if (kpac_open(path, &pkg) != KPAC_OK) {
		explicit_bzero(key, sizeof(key));
		return 0;
	}
	static const char kId[] = "kanso-packages-2026";
	const uint8_t *id = nullptr;
	size_t id_len = 0;
	int named = kpac_signature_key_id(pkg, &id, &id_len) == 1
		&& id_len == sizeof(kId) - 1
		&& memcmp(id, kId, id_len) == 0;
	int ok = named && kpac_signature_verify(pkg, key) == 1;
	kpac_close(pkg);
	explicit_bzero(key, sizeof(key));
	return ok ? 1 : 0;
}

int
ReadPackageFile(const char *path, DepotPackage *pkg, int *net, int *signed_ok)
{
	if (path == nullptr || pkg == nullptr)
		return -1;
	*pkg = DepotPackage();
	if (net != nullptr)
		*net = -1;
	if (signed_ok != nullptr)
		*signed_ok = 0;
	kpac *opened = nullptr;
	if (kpac_open(path, &opened) != KPAC_OK || opened == nullptr)
		return -1;
	const kpac_identity *id = kpac_get_identity(opened);
	if (id == nullptr || id->name == nullptr || id->name[0] == '\0') {
		kpac_close(opened);
		return -1;
	}
	pkg->name = id->name;
	if (id->version != nullptr)
		pkg->version = id->version;
	if (id->summary != nullptr)
		pkg->summary = id->summary;
	if (id->kind != nullptr && strcmp(id->kind, "cli") == 0)
		pkg->category = "Command-line tool";
	kpac_close(opened);

	struct stat st;
	if (stat(path, &st) == 0 && st.st_size > 0)
		pkg->size_bytes = (uint64_t)st.st_size;

	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		uint8_t header[176];
		size_t n = 0;
		while (n < sizeof(header)) {
			ssize_t got = read(fd, header + n, sizeof(header) - n);
			if (got < 0) {
				if (errno == EINTR)
					continue;
				break;
			}
			if (got == 0)
				break;
			n += (size_t)got;
		}
		close(fd);
		if (net != nullptr)
			*net = NetFromHeader(header, n);
	}
	if (signed_ok != nullptr)
		*signed_ok = SignedByKanso(path);
	return 0;
}
