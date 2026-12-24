#include "kpac_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include <openssl/evp.h>

#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/xattr.h>

#include <map>
#include <new>
#include <string>

namespace {

kpac_status
fail_sum(kpac *pkg, const char *kind, const std::string &path)
{
	pkg->fail_kind = kind;
	pkg->fail_path = path;
	return KPAC_ERR_CHECKSUM;
}

bool
span_fits(uint64_t off, uint64_t len, uint64_t size)
{
	if (off > size)
		return false;
	if (len > size - off)
		return false;
	return true;
}

bool
sha_is_zero(const uint8_t sha[32])
{
	for (int i = 0; i < 32; i++) {
		if (sha[i] != 0)
			return false;
	}
	return true;
}

kpac_status
parse_launch_tail(kpac *pkg, KpacSpan &sp)
{
	uint8_t cpu = sp.u8();
	uint16_t nlaunch = sp.u16();
	uint16_t nenv = sp.u16();
	if (sp.fail)
		return KPAC_ERR_FORMAT;
	if (cpu != 0 && cpu != 2 && cpu != 3)
		return KPAC_ERR_FORMAT;
	if (nlaunch < 1 || nlaunch > kKpacMaxLaunch)
		return KPAC_ERR_FORMAT;
	if (nenv > kKpacMaxLaunchEnv)
		return KPAC_ERR_FORMAT;
	pkg->cpu_level = cpu;
	for (uint16_t i = 0; i < nlaunch; i++) {
		uint16_t cmd_len = sp.u16();
		uint16_t path_len = sp.u16();
		uint16_t state_len = sp.u16();
		if (sp.fail)
			return KPAC_ERR_FORMAT;
		KpacLaunch launch;
		launch.command = sp.str(cmd_len);
		launch.exec_path = sp.str(path_len);
		launch.state = sp.str(state_len);
		if (sp.fail)
			return KPAC_ERR_FORMAT;
		if (!kpac_cli_cmd_ok(launch.command) || !kpac_state_folder_ok(launch.state))
			return KPAC_ERR_FORMAT;
		if (launch.exec_path.size() < 2 || launch.exec_path[0] != '/'
			|| !kpac_path_ok(launch.exec_path.substr(1)))
			return KPAC_ERR_FORMAT;
		for (size_t n = 0; n < pkg->launches.size(); n++) {
			if (pkg->launches[n].command == launch.command)
				return KPAC_ERR_FORMAT;
		}
		pkg->launches.push_back(launch);
	}
	for (uint16_t i = 0; i < nenv; i++) {
		uint16_t len = sp.u16();
		if (sp.fail)
			return KPAC_ERR_FORMAT;
		std::string line = sp.str(len);
		if (sp.fail || !kpac_env_line_ok(line))
			return KPAC_ERR_FORMAT;
		pkg->launch_env.push_back(line);
	}
	return KPAC_OK;
}

kpac_status
parse_identity(kpac *pkg, uint64_t off, uint64_t len)
{
	KpacSpan sp;
	sp.p = pkg->bytes.data() + off;
	sp.end = sp.p + len;
	sp.fail = false;
	uint16_t name_len = sp.u16();
	uint16_t ver_len = sp.u16();
	uint16_t arch_len = sp.u16();
	uint16_t sum_len = sp.u16();
	if (sp.fail)
		return KPAC_ERR_FORMAT;
	if (name_len < 1 || name_len > kKpacMaxName)
		return KPAC_ERR_FORMAT;
	if (ver_len < 1 || ver_len > kKpacMaxVersion)
		return KPAC_ERR_FORMAT;
	if (arch_len != 6)
		return KPAC_ERR_FORMAT;
	if (sum_len < 1 || sum_len > kKpacMaxSummary)
		return KPAC_ERR_FORMAT;
	pkg->name = sp.str(name_len);
	pkg->version = sp.str(ver_len);
	pkg->architecture = sp.str(arch_len);
	pkg->summary = sp.str(sum_len);
	if (sp.fail)
		return KPAC_ERR_FORMAT;
	/* An old archive ends at the summary. A newer one adds a u16 length
	   of 3 and the bytes "cli" or "lib". Anything else is refused. */
	pkg->cli = false;
	pkg->lib = false;
	pkg->kind_text = "app";
	pkg->cpu_level = 0;
	pkg->launches.clear();
	pkg->launch_env.clear();
	if (sp.p != sp.end) {
		uint16_t kind_len = sp.u16();
		if (sp.fail || kind_len != 3)
			return KPAC_ERR_FORMAT;
		std::string kind = sp.str(3);
		if (sp.fail)
			return KPAC_ERR_FORMAT;
		if (kind == "cli") {
			pkg->cli = true;
			pkg->kind_text = "cli";
		} else if (kind == "lib") {
			pkg->lib = true;
			pkg->kind_text = "lib";
		} else
			return KPAC_ERR_FORMAT;
		if (pkg->format_version >= 2 && sp.p != sp.end) {
			kpac_status tail = parse_launch_tail(pkg, sp);
			if (tail != KPAC_OK)
				return tail;
		}
		if (sp.p != sp.end)
			return KPAC_ERR_FORMAT;
	}
	if (pkg->format_version >= 2) {
		if (!pkg->cli || pkg->launches.empty())
			return KPAC_ERR_FORMAT;
	}
	if (!kpac_name_ok(pkg->name) || !kpac_version_ok(pkg->version)
		|| !kpac_summary_ok(pkg->summary))
		return KPAC_ERR_FORMAT;
	if (pkg->architecture != "x86_64")
		return KPAC_ERR_FORMAT;
	if (pkg->name == "system" || pkg->name == "kanso_base")
		return KPAC_ERR_FORMAT;
	return KPAC_OK;
}

kpac_status
parse_attr(KpacSpan &sp, KpacMember &m)
{
	uint16_t name_len = sp.u16();
	uint16_t reserved = sp.u16();
	uint32_t type = sp.u32();
	uint32_t value_len = sp.u32();
	if (sp.fail)
		return KPAC_ERR_FORMAT;
	if (reserved != 0)
		return KPAC_ERR_FORMAT;
	if (name_len < 1 || name_len > kKpacMaxAttrName)
		return KPAC_ERR_FORMAT;
	if (value_len > kKpacMaxAttrValue)
		return KPAC_ERR_FORMAT;
	KpacAttr attr;
	attr.name = sp.str(name_len);
	attr.type_code = type;
	if (value_len) {
		if (!sp.need(value_len))
			return KPAC_ERR_FORMAT;
		attr.value.assign(sp.p, sp.p + value_len);
		sp.p += value_len;
	}
	if (sp.fail)
		return KPAC_ERR_FORMAT;
	if (!kpac_attr_name_ok(attr.name))
		return KPAC_ERR_FORMAT;
	for (size_t i = 0; i < m.attrs.size(); i++) {
		if (m.attrs[i].name == attr.name)
			return KPAC_ERR_FORMAT;
	}
	m.attrs.push_back(std::move(attr));
	return KPAC_OK;
}

kpac_status
parse_member(KpacSpan &sp, KpacMember &m)
{
	uint16_t path_len = sp.u16();
	m.kind = sp.u8();
	m.entry_compression = sp.u8();
	m.mode = sp.u32();
	m.raw_size = sp.u64();
	m.payload_offset = sp.u64();
	m.payload_size = sp.u64();
	uint32_t attr_count = sp.u32();
	uint16_t link_len = sp.u16();
	if (!sp.bytes_into(m.sha256, 32))
		return KPAC_ERR_FORMAT;
	if (path_len < 1 || path_len > kKpacMaxPath)
		return KPAC_ERR_FORMAT;
	m.path = sp.str(path_len);
	if (link_len)
		m.link_target = sp.str(link_len);
	if (sp.fail)
		return KPAC_ERR_FORMAT;
	if (m.kind < 1 || m.kind > 4)
		return KPAC_ERR_FORMAT;
	if (m.entry_compression > 1)
		return KPAC_ERR_FORMAT;
	if (m.mode & ~0777u)
		return KPAC_ERR_FORMAT;
	if (!kpac_path_ok(m.path))
		return KPAC_ERR_FORMAT;
	if (attr_count > kKpacMaxAttr)
		return KPAC_ERR_FORMAT;
	if (m.kind == 4) {
		if (link_len < 1 || link_len > kKpacMaxUrl)
			return KPAC_ERR_FORMAT;
		if (m.raw_size == 0 || m.raw_size > kKpacMaxFetch)
			return KPAC_ERR_FORMAT;
		if (m.payload_size != 0 || m.payload_offset != 0
			|| m.entry_compression != 0)
			return KPAC_ERR_FORMAT;
		if (sha_is_zero(m.sha256) || !kpac_fetch_url_ok(m.link_target))
			return KPAC_ERR_FORMAT;
	} else if (m.kind == 3) {
		if (link_len < 1 || link_len > kKpacMaxPath)
			return KPAC_ERR_FORMAT;
		if (m.raw_size != 0 || m.payload_size != 0 || m.payload_offset != 0)
			return KPAC_ERR_FORMAT;
		if (m.entry_compression != 0 || !sha_is_zero(m.sha256))
			return KPAC_ERR_FORMAT;
	} else if (m.kind == 1) {
		if (link_len != 0 || m.raw_size != 0 || m.payload_size != 0
			|| m.payload_offset != 0 || m.entry_compression != 0
			|| !sha_is_zero(m.sha256))
			return KPAC_ERR_FORMAT;
	} else {
		if (link_len != 0)
			return KPAC_ERR_FORMAT;
		if (m.raw_size == 0) {
			if (m.payload_size != 0 || m.payload_offset != 0
				|| m.entry_compression != 0)
				return KPAC_ERR_FORMAT;
		} else if (m.raw_size > kKpacMaxRaw)
			return KPAC_ERR_FORMAT;
		else if (m.entry_compression == 0 && m.payload_size != m.raw_size)
			return KPAC_ERR_FORMAT;
		else if (m.entry_compression == 1 && m.payload_size == 0)
			return KPAC_ERR_FORMAT;
	}
	for (uint32_t i = 0; i < attr_count; i++) {
		kpac_status st = parse_attr(sp, m);
		if (st != KPAC_OK)
			return st;
	}
	return KPAC_OK;
}

kpac_status
parse_toc(kpac *pkg, uint64_t off, uint64_t len, uint32_t count)
{
	KpacSpan sp;
	sp.p = pkg->bytes.data() + off;
	sp.end = sp.p + len;
	sp.fail = false;
	std::map<std::string, uint8_t> seen;
	uint64_t raw_sum = 0;
	for (uint32_t i = 0; i < count; i++) {
		KpacMember m;
		memset(m.sha256, 0, 32);
		kpac_status st = parse_member(sp, m);
		if (st != KPAC_OK)
			return st;
		if (seen.count(m.path))
			return KPAC_ERR_FORMAT;
		size_t slash = m.path.rfind('/');
		if (slash != std::string::npos) {
			std::string parent = m.path.substr(0, slash);
			std::map<std::string, uint8_t>::iterator it = seen.find(parent);
			if (it == seen.end() || it->second != 1)
				return KPAC_ERR_FORMAT;
		}
		if (m.kind == 2) {
			if (!kpac_add_u64(raw_sum, m.raw_size) || raw_sum > kKpacMaxRawSum)
				return KPAC_ERR_FORMAT;
		}
		seen[m.path] = m.kind;
		pkg->members.push_back(std::move(m));
	}
	if (sp.fail || sp.p != sp.end)
		return KPAC_ERR_FORMAT;
	return KPAC_OK;
}

kpac_status
parse_resolvables(kpac *pkg, uint64_t off, uint64_t len, uint32_t count)
{
	KpacSpan sp;
	sp.p = pkg->bytes.data() + off;
	sp.end = sp.p + len;
	sp.fail = false;
	for (uint32_t i = 0; i < count; i++) {
		KpacResolvable r;
		r.kind = sp.u8();
		r.op = sp.u8();
		uint16_t name_len = sp.u16();
		uint16_t ver_len = sp.u16();
		uint16_t reserved = sp.u16();
		if (sp.fail)
			return KPAC_ERR_FORMAT;
		if (reserved != 0)
			return KPAC_ERR_FORMAT;
		if (r.kind < 1 || r.kind > 5 || r.op < 1 || r.op > 6)
			return KPAC_ERR_FORMAT;
		if (name_len < 1 || name_len > kKpacMaxName)
			return KPAC_ERR_FORMAT;
		if (ver_len < 1 || ver_len > kKpacMaxVersion)
			return KPAC_ERR_FORMAT;
		r.name = sp.str(name_len);
		r.version = sp.str(ver_len);
		if (sp.fail)
			return KPAC_ERR_FORMAT;
		if (!kpac_name_ok(r.name) || !kpac_version_ok(r.version))
			return KPAC_ERR_FORMAT;
		if ((r.kind == 1 || r.kind == 4) && r.name == "kanso_base")
			return KPAC_ERR_FORMAT;
		pkg->resolvables.push_back(r);
	}
	if (sp.fail || sp.p != sp.end)
		return KPAC_ERR_FORMAT;
	bool self = false;
	for (size_t i = 0; i < pkg->resolvables.size(); i++) {
		const KpacResolvable &r = pkg->resolvables[i];
		if (r.kind == 1 && r.op == 1 && r.name == pkg->name
			&& r.version == pkg->version)
			self = true;
	}
	if (!self)
		return KPAC_ERR_FORMAT;
	return KPAC_OK;
}

kpac_status
parse_applets(kpac *pkg, uint64_t off, uint64_t len, uint32_t count)
{
	KpacSpan sp;
	sp.p = pkg->bytes.data() + off;
	sp.end = sp.p + len;
	sp.fail = false;
	for (uint32_t i = 0; i < count; i++) {
		uint16_t section_len = sp.u16();
		uint16_t menu_len = sp.u16();
		uint16_t path_len = sp.u16();
		uint16_t reserved = sp.u16();
		if (sp.fail)
			return KPAC_ERR_FORMAT;
		if (reserved != 0)
			return KPAC_ERR_FORMAT;
		if (section_len < 1 || section_len > kKpacMaxSection)
			return KPAC_ERR_FORMAT;
		if (menu_len < 1 || menu_len > kKpacMaxMenu)
			return KPAC_ERR_FORMAT;
		if (path_len < 1 || path_len > kKpacMaxPath)
			return KPAC_ERR_FORMAT;
		KpacApplet a;
		a.section = sp.str(section_len);
		a.menu_name = sp.str(menu_len);
		a.exec_path = sp.str(path_len);
		if (sp.fail)
			return KPAC_ERR_FORMAT;
		if (!kpac_section_ok(a.section) || !kpac_menu_ok(a.menu_name))
			return KPAC_ERR_FORMAT;
		pkg->applets.push_back(a);
	}
	if (sp.fail || sp.p != sp.end)
		return KPAC_ERR_FORMAT;
	return KPAC_OK;
}

kpac_status
parse_signature(const kpac *pkg)
{
	if (pkg->signature_offset > pkg->bytes.size())
		return KPAC_ERR_FORMAT;
	size_t n = pkg->bytes.size() - (size_t)pkg->signature_offset;
	if (n < 12)
		return KPAC_ERR_FORMAT;
	const uint8_t *s = pkg->bytes.data() + pkg->signature_offset;
	if (memcmp(s, "KSIG", 4) != 0)
		return KPAC_ERR_FORMAT;
	uint16_t ver = kpac_load_u16(s + 4);
	uint16_t alg = kpac_load_u16(s + 6);
	uint16_t key_len = kpac_load_u16(s + 8);
	uint16_t sig_len = kpac_load_u16(s + 10);
	if (ver != 1 || alg != 1)
		return KPAC_ERR_FORMAT;
	if (key_len > 32 || sig_len != 64)
		return KPAC_ERR_FORMAT;
	if ((uint64_t)12 + key_len + sig_len != n)
		return KPAC_ERR_FORMAT;
	return KPAC_OK;
}

kpac_status
check_links_and_applets(kpac *pkg)
{
	std::map<std::string, uint8_t> paths;
	for (size_t i = 0; i < pkg->members.size(); i++)
		paths[pkg->members[i].path] = pkg->members[i].kind;
	for (size_t i = 0; i < pkg->members.size(); i++) {
		if (pkg->members[i].kind != 3)
			continue;
		std::string resolved;
		if (!kpac_resolve_link(pkg->members[i].path,
				pkg->members[i].link_target, resolved))
			return KPAC_ERR_FORMAT;
		if (paths.find(resolved) == paths.end())
			return KPAC_ERR_FORMAT;
	}
	for (size_t i = 0; i < pkg->applets.size(); i++) {
		bool found = false;
		for (size_t n = 0; n < pkg->members.size(); n++) {
			if (kpac_is_exec_member(pkg->applets[i].exec_path,
					pkg->members[n].path, pkg->members[n].kind,
					pkg->members[n].mode))
				found = true;
		}
		if (!found)
			return KPAC_ERR_FORMAT;
	}
	return KPAC_OK;
}

kpac_status
check_fetches(kpac *pkg)
{
	uint32_t nfetch = 0;
	for (size_t i = 0; i < pkg->members.size(); i++) {
		if (pkg->members[i].kind == 4)
			nfetch++;
	}
	if (pkg->format_version == 1 && nfetch != 0)
		return KPAC_ERR_FORMAT;
	if (pkg->format_version == 2 && nfetch == 0)
		return KPAC_ERR_FORMAT;
	if (pkg->format_version != 2)
		return KPAC_OK;
	for (size_t n = 0; n < pkg->launches.size(); n++) {
		bool found = false;
		for (size_t i = 0; i < pkg->members.size(); i++) {
			if (kpac_launch_member_ok(pkg->launches[n].exec_path,
					pkg->members[i].path, pkg->members[i].kind,
					pkg->members[i].mode))
				found = true;
		}
		if (!found)
			return KPAC_ERR_FORMAT;
	}
	return KPAC_OK;
}

kpac_status
parse_package(kpac *pkg, uint16_t max_version)
{
	const KpacBytes &b = pkg->bytes;
	if (b.size() < 8)
		return KPAC_ERR_IO;
	uint16_t ver = kpac_load_u16(b.data() + kOffVersion);
	if (memcmp(b.data(), "KPAC", 4) != 0 || ver < 1 || ver > 2
		|| ver > max_version)
		return KPAC_ERR_FORMAT;
	pkg->format_version = ver;
	if (b.size() < kKpacHeaderSize)
		return KPAC_ERR_IO;
	if (kpac_load_u16(b.data() + kOffHeaderSize) != kKpacHeaderSize)
		return KPAC_ERR_FORMAT;
	uint32_t flags = kpac_load_u32(b.data() + kOffFlags);
	if (flags & ~kKpacFlagSignature)
		return KPAC_ERR_FORMAT;
	pkg->flags = flags;
	uint16_t compression = kpac_load_u16(b.data() + kOffCompression);
	if (compression > 1)
		return KPAC_ERR_FORMAT;
	pkg->compression = compression;
	uint16_t net = kpac_load_u16(b.data() + kOffNet);
	if (net > 1)
		return KPAC_ERR_FORMAT;
	pkg->net = net;
	if (kpac_load_u32(b.data() + kOffReserved1) != 0)
		return KPAC_ERR_FORMAT;

	uint32_t toc_count = kpac_load_u32(b.data() + kOffTocCount);
	uint32_t res_count = kpac_load_u32(b.data() + kOffResCount);
	uint32_t app_count = kpac_load_u32(b.data() + kOffAppCount);
	if (toc_count > kKpacMaxToc || res_count > kKpacMaxResolvable
		|| app_count > kKpacMaxApplet)
		return KPAC_ERR_FORMAT;

	uint64_t toc_off = kpac_load_u64(b.data() + kOffTocOff);
	uint64_t toc_bytes = kpac_load_u64(b.data() + kOffTocBytes);
	uint64_t res_off = kpac_load_u64(b.data() + kOffResOff);
	uint64_t res_bytes = kpac_load_u64(b.data() + kOffResBytes);
	uint64_t app_off = kpac_load_u64(b.data() + kOffAppletOff);
	uint64_t app_bytes = kpac_load_u64(b.data() + kOffAppletBytes);
	uint64_t id_off = kpac_load_u64(b.data() + kOffIdOff);
	uint64_t id_bytes = kpac_load_u64(b.data() + kOffIdBytes);
	pkg->signature_offset = kpac_load_u64(b.data() + kOffSigOff);
	uint64_t payload_bytes = kpac_load_u64(b.data() + kOffPayloadBytes);
	uint64_t file_size = b.size();

	if (id_off != kKpacHeaderSize || id_bytes == 0
		|| !span_fits(id_off, id_bytes, file_size))
		return KPAC_ERR_FORMAT;
	kpac_status st = parse_identity(pkg, id_off, id_bytes);
	if (st != KPAC_OK)
		return st;
	uint64_t cursor = kKpacHeaderSize;
	if (!kpac_add_u64(cursor, id_bytes))
		return KPAC_ERR_FORMAT;

	if (toc_count == 0) {
		if (toc_off != 0 || toc_bytes != 0)
			return KPAC_ERR_FORMAT;
	} else {
		if (toc_off != cursor || toc_bytes == 0
			|| !span_fits(toc_off, toc_bytes, file_size))
			return KPAC_ERR_FORMAT;
		st = parse_toc(pkg, toc_off, toc_bytes, toc_count);
		if (st != KPAC_OK)
			return st;
		if (pkg->members.size() != toc_count)
			return KPAC_ERR_FORMAT;
		if (!kpac_add_u64(cursor, toc_bytes))
			return KPAC_ERR_FORMAT;
	}

	if (res_count == 0) {
		if (res_off != 0 || res_bytes != 0)
			return KPAC_ERR_FORMAT;
	} else {
		if (res_off != cursor || res_bytes == 0
			|| !span_fits(res_off, res_bytes, file_size))
			return KPAC_ERR_FORMAT;
		st = parse_resolvables(pkg, res_off, res_bytes, res_count);
		if (st != KPAC_OK)
			return st;
		if (!kpac_add_u64(cursor, res_bytes))
			return KPAC_ERR_FORMAT;
	}
	if (res_count == 0)
		return KPAC_ERR_FORMAT;

	if (app_count == 0) {
		if (app_off != 0 || app_bytes != 0)
			return KPAC_ERR_FORMAT;
	} else {
		if (app_off != cursor || app_bytes == 0
			|| !span_fits(app_off, app_bytes, file_size))
			return KPAC_ERR_FORMAT;
		st = parse_applets(pkg, app_off, app_bytes, app_count);
		if (st != KPAC_OK)
			return st;
		if (!kpac_add_u64(cursor, app_bytes))
			return KPAC_ERR_FORMAT;
	}

	uint64_t payload_sum = 0;
	bool any_frame = false;
	for (size_t i = 0; i < pkg->members.size(); i++) {
		KpacMember &m = pkg->members[i];
		if (m.payload_size > 0) {
			if (m.payload_offset != cursor)
				return KPAC_ERR_FORMAT;
			if (!kpac_add_u64(cursor, m.payload_size))
				return KPAC_ERR_FORMAT;
			if (!span_fits(m.payload_offset, m.payload_size, file_size))
				return KPAC_ERR_FORMAT;
		} else if (m.payload_offset != 0)
			return KPAC_ERR_FORMAT;
		if (!kpac_add_u64(payload_sum, m.payload_size))
			return KPAC_ERR_FORMAT;
		if (m.entry_compression == 1)
			any_frame = true;
	}
	if (payload_sum != payload_bytes)
		return KPAC_ERR_FORMAT;
	if (compression == 0 && any_frame)
		return KPAC_ERR_FORMAT;
	if (compression == 1 && !any_frame)
		return KPAC_ERR_FORMAT;

	if (flags & kKpacFlagSignature) {
		if (pkg->signature_offset == 0 || pkg->signature_offset != cursor)
			return KPAC_ERR_FORMAT;
		st = parse_signature(pkg);
		if (st != KPAC_OK)
			return st;
	} else {
		if (pkg->signature_offset != 0 || cursor != file_size)
			return KPAC_ERR_FORMAT;
	}

	st = check_links_and_applets(pkg);
	if (st != KPAC_OK)
		return st;
	st = check_fetches(pkg);
	if (st != KPAC_OK)
		return st;
	if ((pkg->cli || pkg->lib) && !pkg->applets.empty())
		return KPAC_ERR_META;
	if (pkg->lib && !kpac_cli_pkg_ok(pkg->name))
		return KPAC_ERR_META;

	pkg->identity.name = pkg->name.c_str();
	pkg->identity.version = pkg->version.c_str();
	pkg->identity.architecture = pkg->architecture.c_str();
	pkg->identity.summary = pkg->summary.c_str();
	pkg->identity.kind = pkg->kind_text.c_str();
	return KPAC_OK;
}

kpac_status
check_header_sha(kpac *pkg)
{
	uint8_t header[kKpacHeaderSize];
	memcpy(header, pkg->bytes.data(), kKpacHeaderSize);
	memset(header + kOffHeaderSha, 0, 64);
	uint8_t dig[32];
	if (!kpac_sha256(header, kKpacHeaderSize, dig))
		return KPAC_ERR_IO;
	if (memcmp(dig, pkg->bytes.data() + kOffHeaderSha, 32) != 0)
		return fail_sum(pkg, "header", "header");
	return KPAC_OK;
}

kpac_status
check_body_sha(kpac *pkg)
{
	uint64_t end = (pkg->flags & kKpacFlagSignature)
		? pkg->signature_offset : pkg->bytes.size();
	if (end < kKpacHeaderSize || end > pkg->bytes.size())
		return KPAC_ERR_FORMAT;
	uint8_t dig[32];
	if (!kpac_sha256(pkg->bytes.data() + kKpacHeaderSize,
			(size_t)(end - kKpacHeaderSize), dig))
		return KPAC_ERR_IO;
	if (memcmp(dig, pkg->bytes.data() + kOffBodySha, 32) != 0)
		return fail_sum(pkg, "body", "body");
	return KPAC_OK;
}

kpac_status
decode_file(kpac *pkg, const KpacMember &m, std::vector<uint8_t> &out)
{
	if (m.kind != 2)
		return KPAC_OK;
	if (m.payload_size == 0) {
		out.clear();
		return KPAC_OK;
	}
	if (!span_fits(m.payload_offset, m.payload_size, pkg->bytes.size()))
		return KPAC_ERR_FORMAT;
	const uint8_t *src = pkg->bytes.data() + m.payload_offset;
	if (m.entry_compression == 0) {
		if (m.payload_size != m.raw_size)
			return KPAC_ERR_FORMAT;
		out.assign(src, src + m.payload_size);
		return KPAC_OK;
	}
	return kpac_zstd_decode(src, (size_t)m.payload_size, m.raw_size, out);
}

/* Decode member i and check it against its sha256. */
static kpac_status
check_member(kpac *pkg, size_t i, std::vector<uint8_t> &raw)
{
	kpac_status st = decode_file(pkg, pkg->members[i], raw);
	if (st == KPAC_ERR_CHECKSUM)
		return fail_sum(pkg, "zstd", pkg->members[i].path);
	if (st != KPAC_OK)
		return st;
	uint8_t dig[32];
	if (!kpac_sha256(raw.data(), raw.size(), dig))
		return KPAC_ERR_IO;
	if (memcmp(dig, pkg->members[i].sha256, 32) != 0)
		return fail_sum(pkg, "member", pkg->members[i].path);
	return KPAC_OK;
}

/* Check the header, the body and the file members (all, or only the one
   at index only). One member is decoded at a time and dropped after its
   check, so a package never sits in memory decoded. keep, when given,
   receives the decoded bytes of member only; it needs only >= 0. */
kpac_status
check_files(kpac *pkg, int only, std::vector<std::vector<uint8_t> > *keep)
{
	pkg->fail_kind.clear();
	pkg->fail_path.clear();
	if (keep != nullptr && only < 0)
		return KPAC_ERR_USAGE;
	kpac_status st = check_header_sha(pkg);
	if (st != KPAC_OK)
		return st;
	st = check_body_sha(pkg);
	if (st != KPAC_OK)
		return st;

	if (keep != nullptr)
		keep->assign(pkg->members.size(), std::vector<uint8_t>());
	std::vector<uint8_t> raw;
	for (size_t i = 0; i < pkg->members.size(); i++) {
		if (only >= 0 && (int)i != only)
			continue;
		if (pkg->members[i].kind != 2)
			continue;
		st = check_member(pkg, i, raw);
		if (st != KPAC_OK)
			return st;
		if (keep != nullptr)
			(*keep)[i].swap(raw);
	}
	return KPAC_OK;
}

kpac_status
close_fd(int fd)
{
	if (close(fd) == 0)
		return KPAC_OK;
	return KPAC_ERR_IO;
}

kpac_status
write_all(int fd, const uint8_t *data, size_t n)
{
	size_t off = 0;
	while (off < n) {
		ssize_t w = write(fd, data + off, n - off);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return KPAC_ERR_IO;
		}
		if (w == 0)
			return KPAC_ERR_IO;
		off += (size_t)w;
	}
	return KPAC_OK;
}

kpac_status
set_user_xattr(int fd, const KpacAttr &attr)
{
	std::string name = std::string("user.kanso.") + attr.name;
	std::vector<uint8_t> buf(4 + attr.value.size());
	kpac_store_u32(buf.data(), attr.type_code);
	if (!attr.value.empty())
		memcpy(buf.data() + 4, attr.value.data(), attr.value.size());
	if (fsetxattr(fd, name.c_str(), buf.data(), buf.size(), 0) != 0)
		return KPAC_ERR_IO;
	return KPAC_OK;
}

kpac_status
set_link_xattr(int dirfd, const char *base, const KpacAttr &attr)
{
	std::string proc = std::string("/proc/self/fd/") + std::to_string(dirfd)
		+ "/" + base;
	std::string name = std::string("user.kanso.") + attr.name;
	std::vector<uint8_t> buf(4 + attr.value.size());
	kpac_store_u32(buf.data(), attr.type_code);
	if (!attr.value.empty())
		memcpy(buf.data() + 4, attr.value.data(), attr.value.size());
	if (lsetxattr(proc.c_str(), name.c_str(), buf.data(), buf.size(), 0) != 0)
		return KPAC_ERR_IO;
	return KPAC_OK;
}

kpac_status
open_parent(int root, const std::string &path, std::string &base, int &parent)
{
	size_t slash = path.rfind('/');
	std::string dir = slash == std::string::npos ? std::string()
		: path.substr(0, slash);
	base = slash == std::string::npos ? path : path.substr(slash + 1);
	parent = dup(root);
	if (parent < 0)
		return KPAC_ERR_IO;
	size_t i = 0;
	while (i < dir.size()) {
		size_t j = dir.find('/', i);
		if (j == std::string::npos)
			j = dir.size();
		std::string comp = dir.substr(i, j - i);
		int next = openat(parent, comp.c_str(),
			O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (next < 0) {
			close(parent);
			parent = -1;
			return KPAC_ERR_IO;
		}
		close(parent);
		parent = next;
		if (j == dir.size())
			break;
		i = j + 1;
	}
	return KPAC_OK;
}

kpac_status
extract_one_at(int root, const KpacMember &m, const std::vector<uint8_t> &data)
{
	std::string base;
	int parent = -1;
	kpac_status st = open_parent(root, m.path, base, parent);
	if (st != KPAC_OK)
		return st;
	if (m.kind == 4) {
		close(parent);
		return KPAC_OK;
	}
	if (m.kind == 1) {
		if (mkdirat(parent, base.c_str(), 0755) != 0 && errno != EEXIST) {
			close(parent);
			return KPAC_ERR_IO;
		}
		int dfd = openat(parent, base.c_str(),
			O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		close(parent);
		if (dfd < 0)
			return KPAC_ERR_IO;
		if (fchmod(dfd, m.mode & 0777) != 0) {
			close(dfd);
			return KPAC_ERR_IO;
		}
		for (size_t i = 0; i < m.attrs.size(); i++) {
			st = set_user_xattr(dfd, m.attrs[i]);
			if (st != KPAC_OK) {
				close(dfd);
				return st;
			}
		}
		close(dfd);
		return KPAC_OK;
	}
	if (m.kind == 3) {
		if (unlinkat(parent, base.c_str(), 0) != 0 && errno != ENOENT) {
			close(parent);
			return KPAC_ERR_IO;
		}
		if (symlinkat(m.link_target.c_str(), parent, base.c_str()) != 0) {
			close(parent);
			return KPAC_ERR_IO;
		}
		for (size_t i = 0; i < m.attrs.size(); i++) {
			st = set_link_xattr(parent, base.c_str(), m.attrs[i]);
			if (st != KPAC_OK) {
				close(parent);
				return st;
			}
		}
		close(parent);
		return KPAC_OK;
	}
	int fd = openat(parent, base.c_str(),
		O_CREAT | O_TRUNC | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0644);
	close(parent);
	if (fd < 0)
		return KPAC_ERR_IO;
	st = write_all(fd, data.data(), data.size());
	if (st != KPAC_OK) {
		close(fd);
		return st;
	}
	if (fchmod(fd, m.mode & 0777) != 0) {
		close(fd);
		return KPAC_ERR_IO;
	}
	for (size_t i = 0; i < m.attrs.size(); i++) {
		st = set_user_xattr(fd, m.attrs[i]);
		if (st != KPAC_OK) {
			close(fd);
			return st;
		}
	}
	return close_fd(fd);
}

void
write_member_line(FILE *out, const KpacMember &m)
{
	unsigned mode = (unsigned)(m.mode & 0777);
	if (m.kind == 3) {
		fprintf(out, "member\tsymlink\t%04o\t0\t-\t%s\t%s\n", mode,
			m.path.c_str(), m.link_target.c_str());
		return;
	}
	if (m.kind == 1) {
		fprintf(out, "member\tdir\t%04o\t0\t", mode);
		for (int i = 0; i < 64; i++)
			fputc('0', out);
		fprintf(out, "\t%s\n", m.path.c_str());
		return;
	}
	if (m.kind == 4) {
		fprintf(out, "member\tfetch\t%04o\t%llu\t", mode,
			(unsigned long long)m.raw_size);
		std::string hex;
		kpac_hex_encode(m.sha256, 32, hex);
		fputs(hex.c_str(), out);
		fprintf(out, "\t%s\t%s\n", m.path.c_str(), m.link_target.c_str());
		return;
	}
	fprintf(out, "member\tfile\t%04o\t%llu\t", mode,
		(unsigned long long)m.raw_size);
	std::string hex;
	kpac_hex_encode(m.sha256, 32, hex);
	fputs(hex.c_str(), out);
	fprintf(out, "\t%s\n", m.path.c_str());
}

void
write_attr_line(FILE *out, const std::string &path, const KpacAttr &attr)
{
	fprintf(out, "attr\t%s\t%s\t%08x\t", path.c_str(), attr.name.c_str(),
		attr.type_code);
	if (kpac_text_value(attr.value.data(), attr.value.size())) {
		if (!attr.value.empty())
			fwrite(attr.value.data(), 1, attr.value.size(), out);
	} else {
		std::string hex;
		kpac_hex_encode(attr.value.data(), attr.value.size(), hex);
		fputs("hex:", out);
		fputs(hex.c_str(), out);
	}
	fputc('\n', out);
}

const char *
member_kind_word(uint8_t kind)
{
	if (kind == 1)
		return "dir";
	if (kind == 2)
		return "file";
	if (kind == 4)
		return "fetch";
	return "symlink";
}

}

void
KpacBytes::swap(std::vector<uint8_t> &bytes)
{
	reset();
	fOwned.swap(bytes);
}

bool
KpacBytes::map_fd(int fd, size_t size)
{
	reset();
	if (size == 0)
		return true;
	void *p = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
	if (p == MAP_FAILED)
		return false;
	// Members are read front to back; read-ahead helps, and pages behind
	// are cheap to drop.
	madvise(p, size, MADV_SEQUENTIAL);
	fMap = p;
	fMapSize = size;
	return true;
}

void
KpacBytes::reset()
{
	if (fMap != nullptr)
		munmap(fMap, fMapSize);
	fMap = nullptr;
	fMapSize = 0;
	std::vector<uint8_t>().swap(fOwned);
}

static kpac *
new_package()
{
	kpac *pkg = new kpac();
	pkg->flags = 0;
	pkg->format_version = 0;
	pkg->compression = 0;
	pkg->net = 0;
	pkg->cpu_level = 0;
	pkg->signature_offset = 0;
	memset(&pkg->identity, 0, sizeof(pkg->identity));
	return pkg;
}

/* Parse a package whose bytes are in place. Takes pkg. */
static kpac_status
finish_open(kpac *pkg, uint16_t max_version, kpac **out)
{
	try {
		kpac_status st = parse_package(pkg, max_version);
		if (st != KPAC_OK) {
			delete pkg;
			return st;
		}
		*out = pkg;
		return KPAC_OK;
	} catch (const std::bad_alloc &) {
		delete pkg;
		return KPAC_ERR_IO;
	}
}

/* Map fd, which no other process can write (see kpac_open_fd), and parse
   it. The caller keeps fd. */
static kpac_status
open_mapped(int fd, uint16_t max_version, kpac **out)
{
	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0)
		return KPAC_ERR_IO;
	if ((uint64_t)st.st_size > kKpacMaxFile)
		return KPAC_ERR_FORMAT;
	kpac *pkg = nullptr;
	try {
		pkg = new_package();
	} catch (const std::bad_alloc &) {
		return KPAC_ERR_IO;
	}
	if (!pkg->bytes.map_fd(fd, (size_t)st.st_size)) {
		delete pkg;
		return KPAC_ERR_IO;
	}
	return finish_open(pkg, max_version, out);
}

/* Open path read-only and map it. */
static kpac_status
open_path_mapped(const char *path, uint16_t max_version, kpac **out)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return KPAC_ERR_IO;
	kpac_status st = open_mapped(fd, max_version, out);
	close(fd);
	return st;
}

static kpac_status
open_parsed(std::vector<uint8_t> &bytes, uint16_t max_version, kpac **out)
{
	kpac *pkg = nullptr;
	try {
		pkg = new_package();
		pkg->bytes.swap(bytes);
		kpac_status st = parse_package(pkg, max_version);
		if (st != KPAC_OK) {
			delete pkg;
			return st;
		}
		*out = pkg;
		return KPAC_OK;
	} catch (const std::bad_alloc &) {
		delete pkg;
		return KPAC_ERR_IO;
	}
}

extern "C" kpac_status
kpac_open(const char *path, kpac **out)
{
	if (out != nullptr)
		*out = nullptr;
	if (path == nullptr || out == nullptr)
		return KPAC_ERR_USAGE;
	return open_path_mapped(path, 2, out);
}

kpac_status
kpac_open_max(const char *path, uint16_t max_version, kpac **out)
{
	if (out != nullptr)
		*out = nullptr;
	if (path == nullptr || out == nullptr)
		return KPAC_ERR_USAGE;
	if (max_version < 1 || max_version > 2)
		return KPAC_ERR_USAGE;
	return open_path_mapped(path, max_version, out);
}

/* The folder for private copies of packages handed in by descriptor. */
static const char kSpoolDir[] = "/var/cache/kpac";

/* Copy all of fd into an unlinked file only this process can reach, on
   disk, with copy_file_range so the bytes stay in the kernel. Returns the
   new descriptor, or -1 when there is no spool folder (not root, tests). */
static int
private_copy(int fd, uint64_t size)
{
	mkdir("/var/cache", 0755);
	mkdir(kSpoolDir, 0700);
	int copy = open(kSpoolDir, O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
	if (copy < 0)
		return -1;
	loff_t in = 0;
	uint64_t left = size;
	while (left > 0) {
		size_t chunk = left > (64u << 20) ? (64u << 20) : (size_t)left;
		ssize_t n = copy_file_range(fd, &in, copy, nullptr, chunk, 0);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			close(copy);
			return -1;
		}
		left -= (uint64_t)n;
	}
	return copy;
}

/* Read all of fd into memory: the fallback when there is no spool. */
static kpac_status
open_fd_in_memory(int fd, uint64_t sz, kpac **out)
{
	std::vector<uint8_t> bytes;
	try {
		bytes.resize((size_t)sz);
	} catch (const std::bad_alloc &) {
		return KPAC_ERR_IO;
	}
	size_t off = 0;
	while (off < bytes.size()) {
		ssize_t n = pread(fd, bytes.data() + off, bytes.size() - off,
			(off_t)off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return KPAC_ERR_IO;
		}
		if (n == 0)
			return KPAC_ERR_IO;
		off += (size_t)n;
	}
	return open_parsed(bytes, 2, out);
}

/* fd may belong to another process, which could rewrite the file after
   the checks and before the members are read. The package is read from a
   private copy on disk, mapped, so the checked bytes are the installed
   bytes and the package does not sit in this process's memory. */
extern "C" kpac_status
kpac_open_fd(int fd, kpac **out)
{
	if (out != nullptr)
		*out = nullptr;
	if (fd < 0 || out == nullptr)
		return KPAC_ERR_USAGE;
	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0)
		return KPAC_ERR_IO;
	uint64_t sz = (uint64_t)st.st_size;
	if (sz > kKpacMaxFile)
		return KPAC_ERR_FORMAT;
	int copy = private_copy(fd, sz);
	if (copy < 0)
		return open_fd_in_memory(fd, sz, out);
	kpac_status opened = open_mapped(copy, 2, out);
	close(copy);
	return opened;
}

extern "C" void
kpac_close(kpac *pkg)
{
	delete pkg;
}

extern "C" kpac_status
kpac_verify(kpac *pkg)
{
	if (pkg == nullptr)
		return KPAC_ERR_USAGE;
	try {
		return check_files(pkg, -1, nullptr);
	} catch (const std::bad_alloc &) {
		return KPAC_ERR_IO;
	}
}

extern "C" kpac_status
kpac_extract(kpac *pkg, const char *member_path, const char *output_path)
{
	if (pkg == nullptr || member_path == nullptr || output_path == nullptr)
		return KPAC_ERR_USAGE;
	try {
		int index = -1;
		for (size_t i = 0; i < pkg->members.size(); i++) {
			if (pkg->members[i].path == member_path) {
				index = (int)i;
				break;
			}
		}
		if (index < 0)
			return KPAC_ERR_NOT_FOUND;
		const KpacMember &m = pkg->members[index];
		if (m.kind == 1 || m.kind == 4)
			return KPAC_ERR_USAGE;
		std::vector<std::vector<uint8_t> > decoded;
		kpac_status st = check_files(pkg, index, &decoded);
		if (st != KPAC_OK)
			return st;
		if (m.kind == 3) {
			struct stat stbuf;
			if (lstat(output_path, &stbuf) == 0) {
				if (unlink(output_path) != 0)
					return KPAC_ERR_IO;
			} else if (errno != ENOENT)
				return KPAC_ERR_IO;
			if (symlink(m.link_target.c_str(), output_path) != 0)
				return KPAC_ERR_IO;
			return KPAC_OK;
		}
		int fd = open(output_path, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0644);
		if (fd < 0)
			return KPAC_ERR_IO;
		st = write_all(fd, decoded[index].data(), decoded[index].size());
		if (st != KPAC_OK) {
			close(fd);
			return st;
		}
		if (fchmod(fd, m.mode & 0777) != 0) {
			close(fd);
			return KPAC_ERR_IO;
		}
		return close_fd(fd);
	} catch (const std::bad_alloc &) {
		return KPAC_ERR_IO;
	}
}

extern "C" kpac_status
kpac_extract_tree(kpac *pkg, const char *dest_dir)
{
	if (pkg == nullptr || dest_dir == nullptr)
		return KPAC_ERR_USAGE;
	try {
		// The header and body sums cover every payload byte. Each file
		// member is then decoded, checked and written before the next.
		pkg->fail_kind.clear();
		pkg->fail_path.clear();
		kpac_status st = check_header_sha(pkg);
		if (st != KPAC_OK)
			return st;
		st = check_body_sha(pkg);
		if (st != KPAC_OK)
			return st;
		int root = open(dest_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (root < 0)
			return KPAC_ERR_IO;
		std::vector<uint8_t> raw;
		for (size_t i = 0; i < pkg->members.size(); i++) {
			raw.clear();
			if (pkg->members[i].kind == 2) {
				st = check_member(pkg, i, raw);
				if (st != KPAC_OK) {
					close(root);
					return st;
				}
			}
			st = extract_one_at(root, pkg->members[i], raw);
			if (st != KPAC_OK) {
				close(root);
				return st;
			}
		}
		return close_fd(root);
	} catch (const std::bad_alloc &) {
		return KPAC_ERR_IO;
	}
}

extern "C" const kpac_identity *
kpac_get_identity(const kpac *pkg)
{
	if (pkg == nullptr)
		return nullptr;
	return &pkg->identity;
}

extern "C" uint32_t
kpac_member_count(const kpac *pkg)
{
	if (pkg == nullptr)
		return 0;
	return (uint32_t)pkg->members.size();
}

extern "C" kpac_status
kpac_member_at(const kpac *pkg, uint32_t index, kpac_member *out)
{
	if (pkg == nullptr || out == nullptr)
		return KPAC_ERR_USAGE;
	if (index >= pkg->members.size())
		return KPAC_ERR_NOT_FOUND;
	const KpacMember &m = pkg->members[index];
	out->path = m.path.c_str();
	out->kind = m.kind;
	out->mode = m.mode & 0777;
	out->raw_size = m.raw_size;
	out->sha256 = (m.kind == 2 || m.kind == 4) ? m.sha256 : nullptr;
	out->link_target = (m.kind == 3 || m.kind == 4)
		? m.link_target.c_str() : nullptr;
	out->attr_count = (uint32_t)m.attrs.size();
	return KPAC_OK;
}

extern "C" kpac_status
kpac_member_attr_at(const kpac *pkg, uint32_t member_index, uint32_t attr_index,
	kpac_attr *out)
{
	if (pkg == nullptr || out == nullptr)
		return KPAC_ERR_USAGE;
	if (member_index >= pkg->members.size())
		return KPAC_ERR_NOT_FOUND;
	const KpacMember &m = pkg->members[member_index];
	if (attr_index >= m.attrs.size())
		return KPAC_ERR_NOT_FOUND;
	const KpacAttr &a = m.attrs[attr_index];
	out->name = a.name.c_str();
	out->type_code = a.type_code;
	out->value = a.value.data();
	out->value_len = (uint32_t)a.value.size();
	return KPAC_OK;
}

extern "C" uint32_t
kpac_resolvable_count(const kpac *pkg)
{
	if (pkg == nullptr)
		return 0;
	return (uint32_t)pkg->resolvables.size();
}

extern "C" kpac_status
kpac_resolvable_at(const kpac *pkg, uint32_t index, kpac_resolvable *out)
{
	if (pkg == nullptr || out == nullptr)
		return KPAC_ERR_USAGE;
	if (index >= pkg->resolvables.size())
		return KPAC_ERR_NOT_FOUND;
	const KpacResolvable &r = pkg->resolvables[index];
	out->kind = r.kind;
	out->op = r.op;
	out->name = r.name.c_str();
	out->version = r.version.c_str();
	return KPAC_OK;
}

extern "C" uint32_t
kpac_applet_count(const kpac *pkg)
{
	if (pkg == nullptr)
		return 0;
	return (uint32_t)pkg->applets.size();
}

extern "C" kpac_status
kpac_applet_at(const kpac *pkg, uint32_t index, kpac_applet *out)
{
	if (pkg == nullptr || out == nullptr)
		return KPAC_ERR_USAGE;
	if (index >= pkg->applets.size())
		return KPAC_ERR_NOT_FOUND;
	const KpacApplet &a = pkg->applets[index];
	out->section = a.section.c_str();
	out->menu_name = a.menu_name.c_str();
	out->exec_path = a.exec_path.c_str();
	return KPAC_OK;
}

extern "C" int
kpac_signature_present(const kpac *pkg)
{
	if (pkg == nullptr)
		return 0;
	return (pkg->flags & kKpacFlagSignature) ? 1 : 0;
}

extern "C" int
kpac_signature_key_id(const kpac *pkg, const uint8_t **id, size_t *len)
{
	if (id != nullptr)
		*id = nullptr;
	if (len != nullptr)
		*len = 0;
	if (pkg == nullptr || id == nullptr || len == nullptr)
		return 0;
	if ((pkg->flags & kKpacFlagSignature) == 0)
		return 0;
	if (pkg->signature_offset > pkg->bytes.size())
		return 0;
	size_t n = pkg->bytes.size() - (size_t)pkg->signature_offset;
	if (n < 12)
		return 0;
	const uint8_t *s = pkg->bytes.data() + pkg->signature_offset;
	if (memcmp(s, "KSIG", 4) != 0)
		return 0;
	uint16_t ver = kpac_load_u16(s + 4);
	uint16_t alg = kpac_load_u16(s + 6);
	uint16_t key_len = kpac_load_u16(s + 8);
	uint16_t sig_len = kpac_load_u16(s + 10);
	if (ver != 1 || alg != 1 || key_len > 32 || sig_len != 64)
		return 0;
	if ((uint64_t)12 + key_len + sig_len != n)
		return 0;
	*id = s + 12;
	*len = key_len;
	return 1;
}

extern "C" int
kpac_signature_verify(const kpac *pkg, const uint8_t key[32])
{
	if (pkg == nullptr || key == nullptr)
		return 0;
	if ((pkg->flags & kKpacFlagSignature) == 0)
		return 0;
	if (pkg->signature_offset > pkg->bytes.size())
		return 0;
	size_t n = pkg->bytes.size() - (size_t)pkg->signature_offset;
	if (n < 12)
		return 0;
	const uint8_t *s = pkg->bytes.data() + pkg->signature_offset;
	if (memcmp(s, "KSIG", 4) != 0)
		return 0;
	uint16_t ver = kpac_load_u16(s + 4);
	uint16_t alg = kpac_load_u16(s + 6);
	uint16_t key_len = kpac_load_u16(s + 8);
	uint16_t sig_len = kpac_load_u16(s + 10);
	if (ver != 1 || alg != 1 || key_len > 32 || sig_len != 64)
		return 0;
	if ((uint64_t)12 + key_len + sig_len != n)
		return 0;
	const uint8_t *sig = s + 12 + key_len;

	EVP_PKEY *pkey = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr,
		key, 32);
	if (pkey == nullptr)
		return -1;
	EVP_MD_CTX *ctx = EVP_MD_CTX_new();
	if (ctx == nullptr) {
		EVP_PKEY_free(pkey);
		return -1;
	}
	int rc = 0;
	if (EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, pkey) != 1)
		rc = -1;
	else {
		int vr = EVP_DigestVerify(ctx, sig, 64, pkg->bytes.data(),
			(size_t)pkg->signature_offset);
		if (vr == 1)
			rc = 1;
		else if (vr < 0)
			rc = -1;
	}
	EVP_MD_CTX_free(ctx);
	EVP_PKEY_free(pkey);
	return rc;
}

extern "C" kpac_status
kpac_checksum_failure(const kpac *pkg, const char **kind, const char **path)
{
	if (pkg == nullptr || kind == nullptr || path == nullptr)
		return KPAC_ERR_USAGE;
	if (pkg->fail_kind.empty())
		return KPAC_ERR_NOT_FOUND;
	*kind = pkg->fail_kind.c_str();
	*path = pkg->fail_path.c_str();
	return KPAC_OK;
}

extern "C" void
kpac_write_list(const kpac *pkg, FILE *out)
{
	if (pkg == nullptr || out == nullptr)
		return;
	for (size_t i = 0; i < pkg->members.size(); i++)
		write_member_line(out, pkg->members[i]);
}

extern "C" void
kpac_write_info(const kpac *pkg, FILE *out)
{
	if (pkg == nullptr || out == nullptr)
		return;
	fprintf(out, "kpac\t%u\t%s\t%s\t%s\t%s\n",
		(unsigned)pkg->format_version, pkg->name.c_str(),
		pkg->version.c_str(), pkg->architecture.c_str(),
		pkg->summary.c_str());
	for (size_t i = 0; i < pkg->resolvables.size(); i++) {
		const KpacResolvable &r = pkg->resolvables[i];
		fprintf(out, "%s\t%s\t%s\t%s\n", kpac_kind_word(r.kind),
			r.name.c_str(), kpac_op_word(r.op), r.version.c_str());
	}
	for (size_t i = 0; i < pkg->members.size(); i++)
		write_member_line(out, pkg->members[i]);
	for (size_t i = 0; i < pkg->members.size(); i++) {
		for (size_t a = 0; a < pkg->members[i].attrs.size(); a++)
			write_attr_line(out, pkg->members[i].path,
				pkg->members[i].attrs[a]);
	}
	for (size_t i = 0; i < pkg->applets.size(); i++) {
		const KpacApplet &a = pkg->applets[i];
		fprintf(out, "applet\t%s\t%s\t%s\n", a.section.c_str(),
			a.menu_name.c_str(), a.exec_path.c_str());
	}
	if (pkg->cli)
		fprintf(out, "kind\tcli\n");
	else if (pkg->lib)
		fprintf(out, "kind\tlib\n");
	for (size_t i = 0; i < pkg->launches.size(); i++) {
		const KpacLaunch &launch = pkg->launches[i];
		fprintf(out, "cli\t%s\t%s\t%s\n", launch.command.c_str(),
			launch.exec_path.c_str(), launch.state.c_str());
	}
	if (pkg->cpu_level != 0)
		fprintf(out, "cpu\t%s\n", kpac_cpu_label(pkg->cpu_level));
	for (size_t i = 0; i < pkg->launch_env.size(); i++)
		fprintf(out, "env\t%s\n", pkg->launch_env[i].c_str());
	fprintf(out, "signature\t%s\n",
		(pkg->flags & kKpacFlagSignature) ? "present" : "absent");
}

extern "C" void
kpac_write_list_human(const kpac *pkg, FILE *out)
{
	if (pkg == nullptr || out == nullptr)
		return;
	fprintf(out, "%u members\n", (unsigned)pkg->members.size());
	for (size_t i = 0; i < pkg->members.size(); i++) {
		const KpacMember &m = pkg->members[i];
		if (m.kind == 3 || m.kind == 4) {
			fprintf(out, "%s %04o %s -> %s\n", member_kind_word(m.kind),
				(unsigned)(m.mode & 0777), m.path.c_str(),
				m.link_target.c_str());
		} else {
			fprintf(out, "%s %04o %llu %s\n", member_kind_word(m.kind),
				(unsigned)(m.mode & 0777),
				(unsigned long long)m.raw_size, m.path.c_str());
		}
	}
}

extern "C" void
kpac_write_info_human(const kpac *pkg, FILE *out)
{
	if (pkg == nullptr || out == nullptr)
		return;
	fprintf(out, "KPac version %u\n", (unsigned)pkg->format_version);
	fprintf(out, "Name: %s\nVersion: %s\nArchitecture: %s\nSummary: %s\n",
		pkg->name.c_str(), pkg->version.c_str(), pkg->architecture.c_str(),
		pkg->summary.c_str());
	fprintf(out, "Network: %s\n", pkg->net == 1 ? "no" : "yes");
	fprintf(out, "Kind: %s\n\n", pkg->kind_text.c_str());
	fprintf(out, "Resolvables:\n");
	for (size_t i = 0; i < pkg->resolvables.size(); i++) {
		const KpacResolvable &r = pkg->resolvables[i];
		fprintf(out, "  %s %s %s %s\n", kpac_kind_word(r.kind),
			r.name.c_str(), kpac_op_word(r.op), r.version.c_str());
	}
	fprintf(out, "\nMembers:\n");
	for (size_t i = 0; i < pkg->members.size(); i++) {
		const KpacMember &m = pkg->members[i];
		if (m.kind == 3 || m.kind == 4) {
			fprintf(out, "  %s %04o %s -> %s\n",
				member_kind_word(m.kind), (unsigned)(m.mode & 0777),
				m.path.c_str(), m.link_target.c_str());
		} else {
			fprintf(out, "  %s %04o %llu bytes %s\n",
				member_kind_word(m.kind), (unsigned)(m.mode & 0777),
				(unsigned long long)m.raw_size, m.path.c_str());
		}
	}
	if (!pkg->members.empty())
		fprintf(out, "\nAttributes:\n");
	for (size_t i = 0; i < pkg->members.size(); i++) {
		for (size_t a = 0; a < pkg->members[i].attrs.size(); a++) {
			const KpacAttr &attr = pkg->members[i].attrs[a];
			fprintf(out, "  %s %s %08x (%u bytes)\n",
				pkg->members[i].path.c_str(), attr.name.c_str(),
				attr.type_code, (unsigned)attr.value.size());
		}
	}
	fprintf(out, "\nApplets:\n");
	for (size_t i = 0; i < pkg->applets.size(); i++) {
		const KpacApplet &a = pkg->applets[i];
		fprintf(out, "  %s / %s / %s\n", a.section.c_str(),
			a.menu_name.c_str(), a.exec_path.c_str());
	}
	fprintf(out, "\nSignature: %s\n",
		(pkg->flags & kKpacFlagSignature) ? "present" : "absent");
}
