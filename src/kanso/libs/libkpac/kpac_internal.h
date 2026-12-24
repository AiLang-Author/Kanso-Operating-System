#ifndef KANSO_KPAC_INTERNAL_H
#define KANSO_KPAC_INTERNAL_H

#include "kpac.h"

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

static const uint32_t kKpacFlagSignature = 0x1;
static const uint64_t kKpacHeaderSize = 176;
static const uint64_t kKpacMaxFile = 1280ull * 1024ull * 1024ull;
static const uint64_t kKpacMaxRaw = 256ull * 1024ull * 1024ull;
/* A fetched member is not stored in the archive. The vendor ELFs are
   about 340 MB, past the archive member cap, and under this one. */
static const uint64_t kKpacMaxFetch = 512ull * 1024ull * 1024ull;
static const uint64_t kKpacMaxRawSum = 1024ull * 1024ull * 1024ull;
/* Iceweasel and Mail Hound are about 8700 TOC entries, directories
   included. 32768 is still a bound on a corrupt count. */
static const uint32_t kKpacMaxToc = 32768;
static const uint32_t kKpacMaxResolvable = 256;
static const uint32_t kKpacMaxApplet = 64;
static const uint32_t kKpacMaxLaunch = 16;
static const uint32_t kKpacMaxLaunchEnv = 32;
static const size_t kKpacMaxUrl = 2048;
static const uint32_t kKpacMaxAttr = 64;
static const uint32_t kKpacMaxAttrValue = 1048576;
static const size_t kKpacMaxPath = 1024;
static const size_t kKpacMaxComponent = 255;
static const size_t kKpacMaxName = 128;
static const size_t kKpacMaxVersion = 64;
static const size_t kKpacMaxSummary = 200;
static const size_t kKpacMaxMenu = 128;
static const size_t kKpacMaxSection = 64;
static const size_t kKpacMaxAttrName = 255;
static const unsigned kKpacWindowLog = 23;

enum {
	kOffMagic = 0,
	kOffVersion = 4,
	kOffHeaderSize = 6,
	kOffFlags = 8,
	kOffTocCount = 12,
	kOffTocOff = 16,
	kOffTocBytes = 24,
	kOffResCount = 32,
	kOffAppCount = 36,
	kOffResOff = 40,
	kOffResBytes = 48,
	kOffAppletOff = 56,
	kOffAppletBytes = 64,
	kOffIdOff = 72,
	kOffIdBytes = 80,
	kOffSigOff = 88,
	kOffPayloadBytes = 96,
	kOffCompression = 104,
	// 0: the package may use the network. 1: it may not. A missing
	// metadata line stores 0. Anything else is not a v1 package.
	kOffNet = 106,
	kOffReserved1 = 108,
	kOffHeaderSha = 112,
	kOffBodySha = 144
};

struct KpacAttr {
	std::string name;
	uint32_t type_code;
	std::vector<uint8_t> value;
};

struct KpacMember {
	std::string path;
	uint8_t kind;
	uint8_t entry_compression;
	uint32_t mode;
	uint64_t raw_size;
	uint64_t payload_offset;
	uint64_t payload_size;
	uint8_t sha256[32];
	std::string link_target;
	std::vector<KpacAttr> attrs;
	std::vector<uint8_t> raw;
	std::vector<uint8_t> payload;
};

struct KpacResolvable {
	uint8_t kind;
	uint8_t op;
	std::string name;
	std::string version;
};

struct KpacApplet {
	std::string section;
	std::string menu_name;
	std::string exec_path;
};

/* One `cli` line: the Terminal command, the absolute exec path of a
   member, and the state folder name under the account's home. */
struct KpacLaunch {
	std::string command;
	std::string exec_path;
	std::string state;
};

/* The package file. kpac_open and kpac_open_fd map it read-only from disk,
   so the pages are the file's: the kernel drops them under pressure and
   the process holds no copy. A package built in memory keeps its buffer. */
class KpacBytes {
public:
	KpacBytes() : fMap(nullptr), fMapSize(0) {}
	~KpacBytes() { reset(); }
	KpacBytes(const KpacBytes &) = delete;
	KpacBytes &operator=(const KpacBytes &) = delete;

	const uint8_t *data() const
	{
		return fMap != nullptr ? static_cast<const uint8_t *>(fMap)
			: fOwned.data();
	}
	size_t size() const { return fMap != nullptr ? fMapSize : fOwned.size(); }

	/* Take a buffer that is already in memory. */
	void swap(std::vector<uint8_t> &bytes);
	/* Map size bytes of fd read-only. The caller keeps fd. */
	bool map_fd(int fd, size_t size);
	void reset();

private:
	void *fMap;
	size_t fMapSize;
	std::vector<uint8_t> fOwned;
};

struct kpac {
	KpacBytes bytes;
	uint32_t flags;
	uint16_t format_version;
	uint16_t compression;
	uint16_t net;
	/* 0: any x86-64. 2: x86-64-v2. 3: x86-64-v3. */
	uint8_t cpu_level;
	uint64_t signature_offset;
	std::string name;
	std::string version;
	std::string architecture;
	std::string summary;
	// True when the metadata line is "kind cli". Absent means an app.
	bool cli;
	// True when the metadata line is "kind lib". A library installs only
	// under /usr/lib/kanso/lib/<package>/.
	bool lib;
	std::string kind_text;
	kpac_identity identity;
	std::vector<KpacMember> members;
	std::vector<KpacResolvable> resolvables;
	std::vector<KpacApplet> applets;
	std::vector<KpacLaunch> launches;
	/* NAME=VALUE lines the jail sets. Not taken from the client. */
	std::vector<std::string> launch_env;
	std::string fail_kind;
	std::string fail_path;
};

struct KpacSpan {
	const uint8_t *p;
	const uint8_t *end;
	bool fail;

	bool need(size_t n);
	uint8_t u8();
	uint16_t u16();
	uint32_t u32();
	uint64_t u64();
	bool bytes_into(uint8_t *dst, size_t n);
	std::string str(size_t n);
};

bool kpac_sha256(const uint8_t *data, size_t n, uint8_t out[32]);
void kpac_put_u16(std::vector<uint8_t> &o, uint16_t v);
void kpac_put_u32(std::vector<uint8_t> &o, uint32_t v);
void kpac_put_u64(std::vector<uint8_t> &o, uint64_t v);
void kpac_put_bytes(std::vector<uint8_t> &o, const void *p, size_t n);
uint16_t kpac_load_u16(const uint8_t *p);
uint32_t kpac_load_u32(const uint8_t *p);
uint64_t kpac_load_u64(const uint8_t *p);
void kpac_store_u16(uint8_t *p, uint16_t v);
void kpac_store_u32(uint8_t *p, uint32_t v);
void kpac_store_u64(uint8_t *p, uint64_t v);

bool kpac_utf8_ok(const char *s, size_t n);
bool kpac_name_ok(const std::string &s);
bool kpac_version_ok(const std::string &s);
bool kpac_summary_ok(const std::string &s);
bool kpac_path_ok(const std::string &s);
/* usr/lib/kanso/lib or a path under it. */
bool kpac_in_lib_tree(const std::string &rel);
/* A file or symlink under usr/lib/kanso/lib/<package>/. */
bool kpac_lib_file_ok(const std::string &package, const std::string &rel);
/* A parent of that folder, the folder, or a directory inside it. */
bool kpac_lib_dir_ok(const std::string &package, const std::string &rel);
bool kpac_menu_ok(const std::string &s);
bool kpac_section_ok(const std::string &s);
bool kpac_attr_name_ok(const std::string &s);
bool kpac_text_value(const uint8_t *p, size_t n);
bool kpac_resolve_link(const std::string &link_path, const std::string &target,
	std::string &resolved);
bool kpac_is_exec_member(const std::string &exec, const std::string &path,
	uint8_t kind, uint32_t mode);
/* Absolute exec path of a regular file or a fetched member with an
   execute bit. exec is "/" plus the TOC path. */
bool kpac_launch_member_ok(const std::string &exec, const std::string &path,
	uint8_t kind, uint32_t mode);

/* usr/bin/<leaf> or bin/<leaf>, one component. leaf may still be illegal. */
bool kpac_cli_bindir(const std::string &path, std::string *leaf);
/* 1..64 of letters, digits, '.', '_', '+', '-'. Not "." or "..". */
bool kpac_cli_cmd_ok(const std::string &name);
/* A directory name under the cli root. No slash and no "..". */
bool kpac_cli_pkg_ok(const std::string &name);
/* https URL, no userinfo, host present, no controls. */
bool kpac_fetch_url_ok(const std::string &url);
/* A redirect Location. https, or a path on the same host. http is refused. */
bool kpac_fetch_redirect_ok(const std::string &location);
/* One path component: .grok, .claude, .cargo. Not "." or "..". */
bool kpac_state_folder_ok(const std::string &name);
/* NAME=VALUE. NAME is [A-Za-z_][A-Za-z0-9_]*. Value has no controls. */
bool kpac_env_line_ok(const std::string &line);
/* 2 or 3, or 0 when the text is not a level. */
int kpac_cpu_parse(const std::string &text);
const char *kpac_cpu_label(uint8_t level);
/* True when this machine's flags cover the level. Level 0 is always true. */
bool kpac_cpu_supports(uint8_t level);

bool kpac_parse_hex_u32(const std::string &s, uint32_t &v);
bool kpac_hex_decode(const std::string &s, std::vector<uint8_t> &out);
void kpac_hex_encode(const uint8_t *p, size_t n, std::string &out);

bool kpac_add_u64(uint64_t &acc, uint64_t n);

kpac_status kpac_read_whole(const char *path, std::vector<uint8_t> &out,
	uint64_t max_size, kpac_status over_status);
/* max_version 1 is a v1 reader: a v2 archive is KPAC_ERR_FORMAT.
   kpac_open uses 2. */
kpac_status kpac_open_max(const char *path, uint16_t max_version, kpac **out);
/* Copy downloaded bytes onto a fetched member. Activation checks the pin. */
kpac_status kpac_fetch_set(kpac *pkg, uint32_t index, const uint8_t *data,
	size_t n);
kpac_status kpac_write_file(const char *path, const uint8_t *data, size_t n);

bool kpac_zstd_compress(const uint8_t *src, size_t n, std::vector<uint8_t> &out);
kpac_status kpac_zstd_decode(const uint8_t *src, size_t src_n, uint64_t raw_size,
	std::vector<uint8_t> &out);

const char *kpac_kind_word(uint8_t kind);
const char *kpac_op_word(uint8_t op);
int kpac_parse_op(const std::string &s);

#endif
