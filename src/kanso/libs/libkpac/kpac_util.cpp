#include "kpac_internal.h"

#include <new>

#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>
#include <zstd_errors.h>

#include <openssl/evp.h>

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include <sys/stat.h>

bool
KpacSpan::need(size_t n)
{
	if (fail || p == nullptr || n > (size_t)(end - p)) {
		fail = true;
		return false;
	}
	return true;
}

uint8_t
KpacSpan::u8()
{
	if (!need(1))
		return 0;
	return *p++;
}

uint16_t
KpacSpan::u16()
{
	if (!need(2))
		return 0;
	uint16_t v = kpac_load_u16(p);
	p += 2;
	return v;
}

uint32_t
KpacSpan::u32()
{
	if (!need(4))
		return 0;
	uint32_t v = kpac_load_u32(p);
	p += 4;
	return v;
}

uint64_t
KpacSpan::u64()
{
	if (!need(8))
		return 0;
	uint64_t v = kpac_load_u64(p);
	p += 8;
	return v;
}

bool
KpacSpan::bytes_into(uint8_t *dst, size_t n)
{
	if (!need(n))
		return false;
	if (n)
		memcpy(dst, p, n);
	p += n;
	return true;
}

std::string
KpacSpan::str(size_t n)
{
	if (!need(n))
		return std::string();
	std::string s(reinterpret_cast<const char *>(p), n);
	p += n;
	return s;
}

bool
kpac_sha256(const uint8_t *data, size_t n, uint8_t out[32])
{
	EVP_MD_CTX *ctx = EVP_MD_CTX_new();
	if (ctx == nullptr)
		return false;
	bool ok = EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) == 1
		&& EVP_DigestUpdate(ctx, data, n) == 1
		&& EVP_DigestFinal_ex(ctx, out, nullptr) == 1;
	EVP_MD_CTX_free(ctx);
	return ok;
}

void
kpac_put_bytes(std::vector<uint8_t> &o, const void *p, size_t n)
{
	const uint8_t *b = static_cast<const uint8_t *>(p);
	o.insert(o.end(), b, b + n);
}

void
kpac_put_u16(std::vector<uint8_t> &o, uint16_t v)
{
	uint8_t b[2];
	kpac_store_u16(b, v);
	kpac_put_bytes(o, b, 2);
}

void
kpac_put_u32(std::vector<uint8_t> &o, uint32_t v)
{
	uint8_t b[4];
	kpac_store_u32(b, v);
	kpac_put_bytes(o, b, 4);
}

void
kpac_put_u64(std::vector<uint8_t> &o, uint64_t v)
{
	uint8_t b[8];
	kpac_store_u64(b, v);
	kpac_put_bytes(o, b, 8);
}

uint16_t
kpac_load_u16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

uint32_t
kpac_load_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
		| ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint64_t
kpac_load_u64(const uint8_t *p)
{
	uint64_t v = 0;
	for (int i = 0; i < 8; i++)
		v |= (uint64_t)p[i] << (8 * i);
	return v;
}

void
kpac_store_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xff);
	p[1] = (uint8_t)((v >> 8) & 0xff);
}

void
kpac_store_u32(uint8_t *p, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		p[i] = (uint8_t)((v >> (8 * i)) & 0xff);
}

void
kpac_store_u64(uint8_t *p, uint64_t v)
{
	for (int i = 0; i < 8; i++)
		p[i] = (uint8_t)((v >> (8 * i)) & 0xff);
}

bool
kpac_utf8_ok(const char *s, size_t n)
{
	const unsigned char *p = reinterpret_cast<const unsigned char *>(s);
	size_t i = 0;
	while (i < n) {
		unsigned char c = p[i];
		if (c == 0)
			return false;
		if (c < 0x80) {
			i++;
			continue;
		}
		size_t need = 0;
		uint32_t cp = 0;
		if ((c & 0xe0) == 0xc0) {
			need = 2;
			cp = c & 0x1f;
		} else if ((c & 0xf0) == 0xe0) {
			need = 3;
			cp = c & 0x0f;
		} else if ((c & 0xf8) == 0xf0) {
			need = 4;
			cp = c & 0x07;
		} else
			return false;
		if (i + need > n)
			return false;
		for (size_t k = 1; k < need; k++) {
			if ((p[i + k] & 0xc0) != 0x80)
				return false;
			cp = (cp << 6) | (p[i + k] & 0x3f);
		}
		if (need == 2 && cp < 0x80)
			return false;
		if (need == 3 && cp < 0x800)
			return false;
		if (need == 4 && (cp < 0x10000 || cp > 0x10ffff))
			return false;
		if (cp >= 0xd800 && cp <= 0xdfff)
			return false;
		i += need;
	}
	return true;
}

static bool
ascii_alnum(unsigned char c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
		|| (c >= '0' && c <= '9');
}

bool
kpac_cli_bindir(const std::string &path, std::string *leaf)
{
	const char *rest = nullptr;
	if (path.size() > 8 && path.compare(0, 8, "usr/bin/") == 0)
		rest = path.c_str() + 8;
	else if (path.size() > 4 && path.compare(0, 4, "bin/") == 0)
		rest = path.c_str() + 4;
	else
		return false;
	if (strchr(rest, '/') != nullptr)
		return false;
	if (leaf != nullptr)
		*leaf = rest;
	return true;
}

bool
kpac_cli_cmd_ok(const std::string &name)
{
	if (name.size() < 1 || name.size() > 64)
		return false;
	if (name == "." || name == "..")
		return false;
	for (size_t i = 0; i < name.size(); i++) {
		unsigned char c = (unsigned char)name[i];
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
			|| (c >= '0' && c <= '9') || c == '.' || c == '_'
			|| c == '+' || c == '-')
			continue;
		return false;
	}
	return true;
}

bool
kpac_cli_pkg_ok(const std::string &name)
{
	if (name.empty() || name == "." || name == "..")
		return false;
	if (name.find('/') != std::string::npos)
		return false;
	if (name.find("..") != std::string::npos)
		return false;
	return true;
}

static bool
ascii_host_char(unsigned char c)
{
	return c > 0x20 && c < 0x7f && c != '\\' && c != '@';
}

bool
kpac_fetch_url_ok(const std::string &url)
{
	if (url.size() < 12 || url.size() > kKpacMaxUrl)
		return false;
	if (url.compare(0, 8, "https://") != 0)
		return false;
	for (size_t i = 0; i < url.size(); i++) {
		if (!ascii_host_char((unsigned char)url[i]))
			return false;
	}
	size_t host_end = url.find('/', 8);
	if (host_end == std::string::npos)
		host_end = url.size();
	if (host_end == 8)
		return false;
	std::string host = url.substr(8, host_end - 8);
	size_t colon = host.find(':');
	if (colon != std::string::npos)
		host = host.substr(0, colon);
	if (host.empty() || host.front() == '.' || host.back() == '.')
		return false;
	if (host.find('.') == std::string::npos)
		return false;
	return true;
}

bool
kpac_fetch_redirect_ok(const std::string &location)
{
	if (location.empty() || location.size() > kKpacMaxUrl)
		return false;
	if (location[0] == '/') {
		if (location.size() >= 2 && location[1] == '/')
			return false;
		for (size_t i = 0; i < location.size(); i++) {
			if (!ascii_host_char((unsigned char)location[i]))
				return false;
		}
		return true;
	}
	if (location.compare(0, 7, "http://") == 0)
		return false;
	return kpac_fetch_url_ok(location);
}

bool
kpac_state_folder_ok(const std::string &name)
{
	if (name.empty() || name.size() > kKpacMaxComponent)
		return false;
	if (name == "." || name == "..")
		return false;
	for (size_t i = 0; i < name.size(); i++) {
		unsigned char c = (unsigned char)name[i];
		if (ascii_alnum(c) || c == '.' || c == '_' || c == '+' || c == '-')
			continue;
		return false;
	}
	return true;
}

bool
kpac_env_line_ok(const std::string &line)
{
	size_t eq = line.find('=');
	if (eq == std::string::npos || eq == 0 || eq > 64)
		return false;
	if (line.size() > 1024)
		return false;
	unsigned char first = (unsigned char)line[0];
	if (!(first == '_' || (first >= 'A' && first <= 'Z')
			|| (first >= 'a' && first <= 'z')))
		return false;
	for (size_t i = 1; i < eq; i++) {
		unsigned char c = (unsigned char)line[i];
		if (ascii_alnum(c) || c == '_')
			continue;
		return false;
	}
	for (size_t i = eq + 1; i < line.size(); i++) {
		unsigned char c = (unsigned char)line[i];
		if (c < 0x20 || c == 0x7f)
			return false;
	}
	return true;
}

int
kpac_cpu_parse(const std::string &text)
{
	if (text == "x86-64-v2")
		return 2;
	if (text == "x86-64-v3")
		return 3;
	return 0;
}

const char *
kpac_cpu_label(uint8_t level)
{
	if (level == 0)
		return "x86-64";
	if (level == 2)
		return "x86-64-v2";
	if (level == 3)
		return "x86-64-v3";
	return "unknown";
}

static bool
cpu_flag_present(const std::string &flags, const char *name)
{
	std::string needle = std::string(" ") + name + " ";
	return flags.find(needle) != std::string::npos;
}

static bool
read_cpu_flags(std::string &flags)
{
	int fd = open("/proc/cpuinfo", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	std::string text;
	char buf[4096];
	for (;;) {
		ssize_t n = read(fd, buf, sizeof(buf));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			return false;
		}
		if (n == 0)
			break;
		text.append(buf, (size_t)n);
		if (text.size() > 1024 * 1024)
			break;
	}
	close(fd);
	size_t at = 0;
	while (at < text.size()) {
		size_t nl = text.find('\n', at);
		if (nl == std::string::npos)
			nl = text.size();
		std::string line = text.substr(at, nl - at);
		at = nl + 1;
		if (line.compare(0, 5, "flags") != 0 && line.compare(0, 8, "Features") != 0)
			continue;
		size_t colon = line.find(':');
		if (colon == std::string::npos)
			continue;
		flags = " " + line.substr(colon + 1) + " ";
		return true;
	}
	return false;
}

static bool
cpu_has_v2(const std::string &flags)
{
	const char *need[] = {
		"cx16", "lahf_lm", "popcnt", "sse4_1", "sse4_2", "ssse3", nullptr
	};
	for (int i = 0; need[i] != nullptr; i++) {
		if (!cpu_flag_present(flags, need[i]))
			return false;
	}
	return cpu_flag_present(flags, "pni") || cpu_flag_present(flags, "sse3");
}

static bool
cpu_has_v3(const std::string &flags)
{
	const char *need[] = {
		"avx", "avx2", "bmi1", "bmi2", "f16c", "fma", "abm", "movbe",
		"osxsave", nullptr
	};
	if (!cpu_has_v2(flags))
		return false;
	for (int i = 0; need[i] != nullptr; i++) {
		if (!cpu_flag_present(flags, need[i]))
			return false;
	}
	return true;
}

bool
kpac_cpu_supports(uint8_t level)
{
	if (level == 0)
		return true;
	if (level != 2 && level != 3)
		return false;
	std::string flags;
	if (!read_cpu_flags(flags))
		return false;
	if (level == 2)
		return cpu_has_v2(flags);
	return cpu_has_v3(flags);
}

bool
kpac_name_ok(const std::string &s)
{
	if (s.empty() || s.size() > kKpacMaxName)
		return false;
	if (!ascii_alnum((unsigned char)s[0]))
		return false;
	for (size_t i = 1; i < s.size(); i++) {
		unsigned char c = (unsigned char)s[i];
		if (ascii_alnum(c))
			continue;
		if (c == '_' || c == '.' || c == ':' || c == '/' || c == '+'
			|| c == '-')
			continue;
		return false;
	}
	return true;
}

bool
kpac_version_ok(const std::string &s)
{
	if (s.empty() || s.size() > kKpacMaxVersion)
		return false;
	if (s[0] < '0' || s[0] > '9')
		return false;
	for (size_t i = 1; i < s.size(); i++) {
		unsigned char c = (unsigned char)s[i];
		if (ascii_alnum(c))
			continue;
		if (c == '.' || c == '+' || c == ':' || c == '~' || c == '_'
			|| c == '-')
			continue;
		return false;
	}
	return true;
}

bool
kpac_summary_ok(const std::string &s)
{
	if (s.empty() || s.size() > kKpacMaxSummary)
		return false;
	for (size_t i = 0; i < s.size(); i++) {
		unsigned char c = (unsigned char)s[i];
		if (c == '\t' || c == '\n' || c == '\0')
			return false;
	}
	return kpac_utf8_ok(s.data(), s.size());
}

bool
kpac_path_ok(const std::string &s)
{
	if (s.empty() || s.size() > kKpacMaxPath)
		return false;
	if (s[0] == '/')
		return false;
	for (size_t i = 0; i < s.size(); i++) {
		unsigned char c = (unsigned char)s[i];
		if (c == '\0' || c == '\t' || c == '\n' || c == '\\')
			return false;
	}
	if (!kpac_utf8_ok(s.data(), s.size()))
		return false;
	size_t i = 0;
	while (i < s.size()) {
		size_t j = s.find('/', i);
		if (j == std::string::npos)
			j = s.size();
		size_t len = j - i;
		if (len == 0 || len > kKpacMaxComponent)
			return false;
		if (len == 1 && s[i] == '.')
			return false;
		if (len == 2 && s[i] == '.' && s[i + 1] == '.')
			return false;
		if (j == s.size())
			break;
		i = j + 1;
		if (i == s.size())
			return false;
	}
	return true;
}

bool
kpac_in_lib_tree(const std::string &rel)
{
	static const char kRoot[] = "usr/lib/kanso/lib";
	if (!kpac_path_ok(rel))
		return false;
	if (rel == kRoot)
		return true;
	return rel.size() > sizeof(kRoot)
		&& rel.compare(0, sizeof(kRoot) - 1, kRoot) == 0
		&& rel[sizeof(kRoot) - 1] == '/';
}

bool
kpac_lib_file_ok(const std::string &package, const std::string &rel)
{
	if (!kpac_cli_pkg_ok(package) || !kpac_path_ok(rel))
		return false;
	std::string prefix = std::string("usr/lib/kanso/lib/") + package + "/";
	return rel.size() > prefix.size()
		&& rel.compare(0, prefix.size(), prefix) == 0;
}

bool
kpac_lib_dir_ok(const std::string &package, const std::string &rel)
{
	if (!kpac_cli_pkg_ok(package) || !kpac_path_ok(rel))
		return false;
	static const char *kParent[] = {
		"usr",
		"usr/lib",
		"usr/lib/kanso",
		"usr/lib/kanso/lib",
	};
	for (size_t i = 0; i < sizeof(kParent) / sizeof(kParent[0]); i++) {
		if (rel == kParent[i])
			return true;
	}
	std::string dir = std::string("usr/lib/kanso/lib/") + package;
	if (rel == dir)
		return true;
	std::string under = dir + "/";
	return rel.size() > under.size()
		&& rel.compare(0, under.size(), under) == 0;
}

bool
kpac_menu_ok(const std::string &s)
{
	if (s.empty() || s.size() > kKpacMaxMenu)
		return false;
	for (size_t i = 0; i < s.size(); i++) {
		unsigned char c = (unsigned char)s[i];
		if (c == '\t' || c == '\n' || c == '\0')
			return false;
	}
	return kpac_utf8_ok(s.data(), s.size());
}

bool
kpac_section_ok(const std::string &s)
{
	return s == "Internet & Networking"
		|| s == "Graphics & Media" || s == "Productivity"
		|| s == "Development" || s == "Games" || s == "Utilities"
		|| s == "System"
		|| s == "Preferences" || s == "Desktop applets" || s == "Demos";
}

bool
kpac_attr_name_ok(const std::string &s)
{
	if (s.empty() || s.size() > kKpacMaxAttrName)
		return false;
	for (size_t i = 0; i < s.size(); i++) {
		unsigned char c = (unsigned char)s[i];
		if (c == '\t' || c == '\n' || c == '\0')
			return false;
	}
	return true;
}

bool
kpac_text_value(const uint8_t *p, size_t n)
{
	if (n == 0)
		return true;
	for (size_t i = 0; i < n; i++) {
		if (p[i] == '\t' || p[i] == '\n' || p[i] == '\0')
			return false;
	}
	return kpac_utf8_ok(reinterpret_cast<const char *>(p), n);
}

bool
kpac_resolve_link(const std::string &link_path, const std::string &target,
	std::string &resolved)
{
	if (target.empty() || target.size() > kKpacMaxPath)
		return false;
	for (size_t i = 0; i < target.size(); i++) {
		unsigned char c = (unsigned char)target[i];
		if (c == '\0' || c == '\t' || c == '\n')
			return false;
	}
	std::string candidate;
	size_t i = 0;
	if (target[0] == '/') {
		if (target.size() == 1)
			return false;
		if (target[1] == '/')
			return false;
		i = 1;
	} else {
		size_t slash = link_path.rfind('/');
		if (slash != std::string::npos)
			candidate = link_path.substr(0, slash);
	}
	while (i < target.size()) {
		size_t j = target.find('/', i);
		if (j == std::string::npos)
			j = target.size();
		std::string comp = target.substr(i, j - i);
		if (comp.empty())
			return false;
		if (comp == ".") {
		} else if (comp == "..") {
			if (candidate.empty())
				return false;
			size_t slash = candidate.rfind('/');
			if (slash == std::string::npos)
				candidate.clear();
			else
				candidate.erase(slash);
		} else {
			if (!candidate.empty())
				candidate.push_back('/');
			candidate += comp;
		}
		if (j == target.size())
			break;
		i = j + 1;
		if (i == target.size())
			return false;
	}
	resolved = candidate;
	return true;
}

bool
kpac_is_exec_member(const std::string &exec, const std::string &path,
	uint8_t kind, uint32_t mode)
{
	if (kind != 2)
		return false;
	if ((mode & 0111) == 0)
		return false;
	if (exec.size() != path.size() + 1)
		return false;
	if (exec.empty() || exec[0] != '/')
		return false;
	return exec.compare(1, path.size(), path) == 0;
}

bool
kpac_launch_member_ok(const std::string &exec, const std::string &path,
	uint8_t kind, uint32_t mode)
{
	if (kind != 2 && kind != 4)
		return false;
	if ((mode & 0111) == 0)
		return false;
	if (exec.size() != path.size() + 1)
		return false;
	if (exec.empty() || exec[0] != '/')
		return false;
	return exec.compare(1, path.size(), path) == 0;
}

static int
hex_val(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return -1;
}

bool
kpac_parse_hex_u32(const std::string &s, uint32_t &v)
{
	if (s.size() != 8)
		return false;
	uint32_t out = 0;
	for (size_t i = 0; i < s.size(); i++) {
		int d = hex_val(s[i]);
		if (d < 0)
			return false;
		out = (out << 4) | (uint32_t)d;
	}
	v = out;
	return true;
}

bool
kpac_hex_decode(const std::string &s, std::vector<uint8_t> &out)
{
	if (s.size() % 2 != 0)
		return false;
	if (s.size() / 2 > kKpacMaxAttrValue)
		return false;
	out.clear();
	out.reserve(s.size() / 2);
	for (size_t i = 0; i < s.size(); i += 2) {
		int hi = hex_val(s[i]);
		int lo = hex_val(s[i + 1]);
		if (hi < 0 || lo < 0)
			return false;
		out.push_back((uint8_t)((hi << 4) | lo));
	}
	return true;
}

void
kpac_hex_encode(const uint8_t *p, size_t n, std::string &out)
{
	static const char *kHex = "0123456789abcdef";
	out.clear();
	out.reserve(n * 2);
	for (size_t i = 0; i < n; i++) {
		out.push_back(kHex[p[i] >> 4]);
		out.push_back(kHex[p[i] & 0xf]);
	}
}

bool
kpac_add_u64(uint64_t &acc, uint64_t n)
{
	if (n > UINT64_MAX - acc)
		return false;
	acc += n;
	return true;
}

kpac_status
kpac_fetch_set(kpac *pkg, uint32_t index, const uint8_t *data, size_t n)
{
	if (pkg == nullptr || (n > 0 && data == nullptr))
		return KPAC_ERR_USAGE;
	if (index >= pkg->members.size() || pkg->members[index].kind != 4)
		return KPAC_ERR_USAGE;
	try {
		pkg->members[index].raw.assign(data, data + n);
	} catch (const std::bad_alloc &) {
		return KPAC_ERR_IO;
	}
	return KPAC_OK;
}

kpac_status
kpac_read_whole(const char *path, std::vector<uint8_t> &out, uint64_t max_size,
	kpac_status over_status)
{
	if (path == nullptr)
		return KPAC_ERR_USAGE;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return KPAC_ERR_IO;
	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
		close(fd);
		return KPAC_ERR_IO;
	}
	uint64_t sz = (uint64_t)st.st_size;
	if (sz > max_size) {
		close(fd);
		return over_status;
	}
	out.resize((size_t)sz);
	size_t off = 0;
	while (off < out.size()) {
		ssize_t n = read(fd, out.data() + off, out.size() - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			return KPAC_ERR_IO;
		}
		if (n == 0) {
			close(fd);
			return KPAC_ERR_IO;
		}
		off += (size_t)n;
	}
	close(fd);
	return KPAC_OK;
}

kpac_status
kpac_write_file(const char *path, const uint8_t *data, size_t n)
{
	if (path == nullptr)
		return KPAC_ERR_USAGE;
	struct stat st;
	if (lstat(path, &st) == 0) {
		if (!S_ISREG(st.st_mode))
			return KPAC_ERR_IO;
	} else if (errno != ENOENT)
		return KPAC_ERR_IO;
	int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0644);
	if (fd < 0)
		return KPAC_ERR_IO;
	size_t off = 0;
	while (off < n) {
		ssize_t w = write(fd, data + off, n - off);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			return KPAC_ERR_IO;
		}
		if (w == 0) {
			close(fd);
			return KPAC_ERR_IO;
		}
		off += (size_t)w;
	}
	if (close(fd) != 0)
		return KPAC_ERR_IO;
	return KPAC_OK;
}

bool
kpac_zstd_compress(const uint8_t *src, size_t n, std::vector<uint8_t> &out)
{
	ZSTD_CCtx *c = ZSTD_createCCtx();
	if (c == nullptr)
		return false;
	bool ok = !ZSTD_isError(ZSTD_CCtx_setParameter(c, ZSTD_c_compressionLevel, 3))
		&& !ZSTD_isError(ZSTD_CCtx_setParameter(c, ZSTD_c_checksumFlag, 1))
		&& !ZSTD_isError(ZSTD_CCtx_setParameter(c, ZSTD_c_contentSizeFlag, 1))
		&& !ZSTD_isError(ZSTD_CCtx_setParameter(c, ZSTD_c_windowLog,
			(int)kKpacWindowLog));
	if (!ok) {
		ZSTD_freeCCtx(c);
		return false;
	}
	size_t bound = ZSTD_compressBound(n);
	out.resize(bound);
	size_t got = ZSTD_compress2(c, out.data(), out.size(), src, n);
	ZSTD_freeCCtx(c);
	if (ZSTD_isError(got))
		return false;
	out.resize(got);
	return true;
}

kpac_status
kpac_zstd_decode(const uint8_t *src, size_t src_n, uint64_t raw_size,
	std::vector<uint8_t> &out)
{
	if (src_n == 0 || raw_size == 0 || raw_size > kKpacMaxRaw)
		return KPAC_ERR_FORMAT;
	size_t frame = ZSTD_findFrameCompressedSize(src, src_n);
	if (ZSTD_isError(frame) || frame != src_n)
		return KPAC_ERR_FORMAT;
	ZSTD_frameHeader fh;
	memset(&fh, 0, sizeof(fh));
	size_t hr = ZSTD_getFrameHeader(&fh, src, src_n);
	if (ZSTD_isError(hr) || hr != 0)
		return KPAC_ERR_FORMAT;
	if (fh.frameType != ZSTD_frame)
		return KPAC_ERR_FORMAT;
	if (fh.frameContentSize == ZSTD_CONTENTSIZE_UNKNOWN
		|| fh.frameContentSize == ZSTD_CONTENTSIZE_ERROR)
		return KPAC_ERR_FORMAT;
	if (fh.frameContentSize != raw_size)
		return KPAC_ERR_FORMAT;
	if (fh.checksumFlag == 0)
		return KPAC_ERR_FORMAT;
	if (fh.windowSize > (1ull << kKpacWindowLog))
		return KPAC_ERR_FORMAT;

	out.assign((size_t)raw_size, 0);
	ZSTD_DCtx *d = ZSTD_createDCtx();
	if (d == nullptr)
		return KPAC_ERR_IO;
	if (ZSTD_isError(ZSTD_DCtx_setParameter(d, ZSTD_d_windowLogMax,
			(int)kKpacWindowLog))) {
		ZSTD_freeDCtx(d);
		return KPAC_ERR_FORMAT;
	}
	size_t got = ZSTD_decompressDCtx(d, out.data(), out.size(), src, src_n);
	ZSTD_freeDCtx(d);
	if (ZSTD_isError(got)) {
		if (ZSTD_getErrorCode(got) == ZSTD_error_checksum_wrong)
			return KPAC_ERR_CHECKSUM;
		return KPAC_ERR_FORMAT;
	}
	if (got != raw_size)
		return KPAC_ERR_FORMAT;
	return KPAC_OK;
}

const char *
kpac_kind_word(uint8_t kind)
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

const char *
kpac_op_word(uint8_t op)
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

int
kpac_parse_op(const std::string &s)
{
	if (s == "=")
		return 1;
	if (s == ">=")
		return 2;
	if (s == ">")
		return 3;
	if (s == "<=")
		return 4;
	if (s == "<")
		return 5;
	if (s == "!=")
		return 6;
	return 0;
}
