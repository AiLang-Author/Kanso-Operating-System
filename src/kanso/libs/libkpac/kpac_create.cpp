#include "kpac_internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include <sys/stat.h>

#include <algorithm>
#include <map>
#include <new>

namespace {

struct Meta {
	Meta()
		:
		net(0),
		have_net(false),
		cli(false),
		lib(false),
		have_kind(false),
		cpu_level(0),
		have_cpu(false)
	{
	}

	std::string name;
	std::string version;
	std::string architecture;
	std::string summary;
	// 0 uses the network (the default). 1 does not.
	uint16_t net;
	bool have_net;
	// kind cli. The default, and "kind app", is a Deskbar application.
	// kind lib installs only under /usr/lib/kanso/lib/<name>/.
	bool cli;
	bool lib;
	bool have_kind;
	uint8_t cpu_level;
	bool have_cpu;
	std::vector<KpacResolvable> resolvables;
	std::vector<KpacApplet> applets;
	std::vector<KpacMember> fetches;
	std::vector<KpacLaunch> launches;
	std::vector<std::string> launch_env;
	struct Attr {
		std::string path;
		KpacAttr attr;
	};
	std::vector<Attr> attrs;
};

std::vector<std::string>
split_on(const std::string &s, char sep)
{
	std::vector<std::string> out;
	size_t i = 0;
	for (;;) {
		size_t j = s.find(sep, i);
		if (j == std::string::npos) {
			out.push_back(s.substr(i));
			break;
		}
		out.push_back(s.substr(i, j - i));
		i = j + 1;
	}
	return out;
}

bool
parse_octal_mode(const std::string &s, uint32_t &mode)
{
	if (s.size() < 3 || s.size() > 4)
		return false;
	uint32_t out = 0;
	for (size_t i = 0; i < s.size(); i++) {
		if (s[i] < '0' || s[i] > '7')
			return false;
		out = (out << 3) | (uint32_t)(s[i] - '0');
	}
	if (out & ~0777u)
		return false;
	mode = out;
	return true;
}

bool
parse_dec_u64(const std::string &s, uint64_t &out)
{
	if (s.empty() || s.size() > 20)
		return false;
	if (s[0] == '0')
		return false;
	uint64_t n = 0;
	for (size_t i = 0; i < s.size(); i++) {
		if (s[i] < '0' || s[i] > '9')
			return false;
		uint64_t d = (uint64_t)(s[i] - '0');
		if (n > (UINT64_MAX - d) / 10)
			return false;
		n = n * 10 + d;
	}
	out = n;
	return true;
}

/* A Kanso release: year.quarter, or year.quarter.fix. */
bool
release_ok(const std::string &v)
{
	if (v.size() < 6 || v.find_first_not_of("0123456789.") != std::string::npos
		|| v.compare(0, 2, "20") != 0 || v.find('.') != 4
		|| v[5] < '1' || v[5] > '4')
		return false;
	return v.size() == 6 || (v[6] == '.' && v.size() > 7 && v.size() <= 10
		&& v.find('.', 7) == std::string::npos);
}

kpac_status
parse_meta(const std::vector<uint8_t> &bytes, Meta &meta)
{
	if (bytes.empty() || bytes.back() != '\n')
		return KPAC_ERR_META;
	bool have_name = false;
	bool have_version = false;
	bool have_arch = false;
	bool have_summary = false;
	std::map<std::string, int> attr_seen;
	size_t i = 0;
	while (i < bytes.size()) {
		size_t j = i;
		while (j < bytes.size() && bytes[j] != '\n')
			j++;
		if (j == bytes.size())
			return KPAC_ERR_META;
		std::string line(reinterpret_cast<const char *>(bytes.data() + i),
			j - i);
		i = j + 1;
		size_t sp = 0;
		while (sp < line.size() && (line[sp] == ' ' || line[sp] == '\t'))
			sp++;
		if (sp == line.size() || line[sp] == '#')
			continue;
		if (sp != 0)
			return KPAC_ERR_META;

		if (line.compare(0, 5, "name ") == 0) {
			if (have_name)
				return KPAC_ERR_META;
			meta.name = line.substr(5);
			if (!kpac_name_ok(meta.name)
				|| meta.name == "system" || meta.name == "kanso_base")
				return KPAC_ERR_META;
			have_name = true;
			continue;
		}
		if (line.compare(0, 8, "version ") == 0) {
			if (have_version)
				return KPAC_ERR_META;
			meta.version = line.substr(8);
			if (!kpac_version_ok(meta.version))
				return KPAC_ERR_META;
			have_version = true;
			continue;
		}
		if (line.compare(0, 13, "architecture ") == 0) {
			if (have_arch)
				return KPAC_ERR_META;
			meta.architecture = line.substr(13);
			if (meta.architecture != "x86_64")
				return KPAC_ERR_META;
			have_arch = true;
			continue;
		}
		if (line.compare(0, 8, "summary ") == 0) {
			if (have_summary)
				return KPAC_ERR_META;
			meta.summary = line.substr(8);
			if (!kpac_summary_ok(meta.summary))
				return KPAC_ERR_META;
			have_summary = true;
			continue;
		}
		if (line.compare(0, 4, "net ") == 0) {
			if (meta.have_net)
				return KPAC_ERR_META;
			std::string value = line.substr(4);
			if (value == "yes")
				meta.net = 0;
			else if (value == "no")
				meta.net = 1;
			else
				return KPAC_ERR_META;
			meta.have_net = true;
			continue;
		}
		if (line.compare(0, 5, "kind ") == 0) {
			if (meta.have_kind)
				return KPAC_ERR_META;
			std::string value = line.substr(5);
			if (value == "cli") {
				meta.cli = true;
				meta.lib = false;
			} else if (value == "app") {
				meta.cli = false;
				meta.lib = false;
			} else if (value == "lib") {
				meta.cli = false;
				meta.lib = true;
			} else
				return KPAC_ERR_META;
			meta.have_kind = true;
			continue;
		}
		if (line.compare(0, 6, "applet") == 0) {
			std::vector<std::string> f = split_on(line, '\t');
			if (f.size() != 4 || f[0] != "applet")
				return KPAC_ERR_META;
			KpacApplet a;
			a.section = f[1];
			a.menu_name = f[2];
			a.exec_path = f[3];
			if (!kpac_section_ok(a.section) || !kpac_menu_ok(a.menu_name))
				return KPAC_ERR_META;
			if (a.exec_path.empty() || a.exec_path.size() > kKpacMaxPath
				|| a.exec_path[0] != '/')
				return KPAC_ERR_META;
			if (meta.applets.size() >= kKpacMaxApplet)
				return KPAC_ERR_FORMAT;
			meta.applets.push_back(a);
			continue;
		}
		if (line.compare(0, 5, "fetch") == 0) {
			std::vector<std::string> f = split_on(line, '\t');
			if (f.size() != 6 || f[0] != "fetch")
				return KPAC_ERR_META;
			if (!kpac_path_ok(f[1]) || !kpac_fetch_url_ok(f[5]))
				return KPAC_ERR_META;
			uint32_t mode = 0;
			if (!parse_octal_mode(f[2], mode))
				return KPAC_ERR_META;
			if (f[3].size() != 64)
				return KPAC_ERR_META;
			std::vector<uint8_t> dig;
			if (!kpac_hex_decode(f[3], dig) || dig.size() != 32)
				return KPAC_ERR_META;
			bool zero = true;
			for (size_t b = 0; b < dig.size(); b++) {
				if (dig[b] != 0)
					zero = false;
			}
			if (zero)
				return KPAC_ERR_META;
			uint64_t sz = 0;
			if (!parse_dec_u64(f[4], sz) || sz == 0 || sz > kKpacMaxFetch)
				return KPAC_ERR_META;
			for (size_t n = 0; n < meta.fetches.size(); n++) {
				if (meta.fetches[n].path == f[1])
					return KPAC_ERR_META;
			}
			KpacMember m;
			memset(m.sha256, 0, sizeof(m.sha256));
			m.path = f[1];
			m.kind = 4;
			m.entry_compression = 0;
			m.mode = mode;
			m.raw_size = sz;
			m.payload_offset = 0;
			m.payload_size = 0;
			memcpy(m.sha256, dig.data(), 32);
			m.link_target = f[5];
			meta.fetches.push_back(std::move(m));
			continue;
		}
		if (line.compare(0, 3, "cli") == 0 && line.size() > 3
			&& line[3] == '\t') {
			std::vector<std::string> f = split_on(line, '\t');
			if (f.size() != 4 || f[0] != "cli")
				return KPAC_ERR_META;
			if (!kpac_cli_cmd_ok(f[1]) || !kpac_state_folder_ok(f[3]))
				return KPAC_ERR_META;
			if (f[2].size() < 2 || f[2][0] != '/' || !kpac_path_ok(f[2].substr(1)))
				return KPAC_ERR_META;
			if (meta.launches.size() >= kKpacMaxLaunch)
				return KPAC_ERR_FORMAT;
			for (size_t n = 0; n < meta.launches.size(); n++) {
				if (meta.launches[n].command == f[1])
					return KPAC_ERR_META;
			}
			KpacLaunch launch;
			launch.command = f[1];
			launch.exec_path = f[2];
			launch.state = f[3];
			meta.launches.push_back(launch);
			continue;
		}
		if (line.compare(0, 4, "cpu ") == 0) {
			if (meta.have_cpu)
				return KPAC_ERR_META;
			int level = kpac_cpu_parse(line.substr(4));
			if (level != 2 && level != 3)
				return KPAC_ERR_META;
			meta.cpu_level = (uint8_t)level;
			meta.have_cpu = true;
			continue;
		}
		if (line.compare(0, 4, "env\t") == 0) {
			std::string value = line.substr(4);
			if (!kpac_env_line_ok(value))
				return KPAC_ERR_META;
			if (meta.launch_env.size() >= kKpacMaxLaunchEnv)
				return KPAC_ERR_FORMAT;
			meta.launch_env.push_back(value);
			continue;
		}
		if (line.compare(0, 4, "attr") == 0) {
			std::vector<std::string> f = split_on(line, '\t');
			if (f.size() != 5 || f[0] != "attr")
				return KPAC_ERR_META;
			if (!kpac_path_ok(f[1]) || !kpac_attr_name_ok(f[2]))
				return KPAC_ERR_META;
			KpacAttr attr;
			attr.name = f[2];
			if (!kpac_parse_hex_u32(f[3], attr.type_code))
				return KPAC_ERR_META;
			if (!kpac_hex_decode(f[4], attr.value))
				return KPAC_ERR_META;
			std::string key = f[1] + "\n" + f[2];
			if (attr_seen.count(key))
				return KPAC_ERR_META;
			attr_seen[key] = 1;
			Meta::Attr row;
			row.path = f[1];
			row.attr = attr;
			meta.attrs.push_back(row);
			continue;
		}

		std::vector<std::string> f = split_on(line, ' ');
		if (f.size() != 4)
			return KPAC_ERR_META;
		int kind = 0;
		if (f[0] == "provides")
			kind = 1;
		else if (f[0] == "requires")
			kind = 2;
		else if (f[0] == "conflicts")
			kind = 3;
		else if (f[0] == "replaces")
			kind = 4;
		else if (f[0] == "supplements")
			kind = 5;
		else
			return KPAC_ERR_META;
		for (size_t t = 0; t < f.size(); t++) {
			if (f[t].empty())
				return KPAC_ERR_META;
		}
		int op = kpac_parse_op(f[2]);
		if (op == 0)
			return KPAC_ERR_META;
		if (!kpac_name_ok(f[1]) || !kpac_version_ok(f[3]))
			return KPAC_ERR_META;
		if ((kind == 1 || kind == 4) && f[1] == "kanso_base")
			return KPAC_ERR_META;
		if (meta.resolvables.size() >= kKpacMaxResolvable)
			return KPAC_ERR_FORMAT;
		KpacResolvable r;
		r.kind = (uint8_t)kind;
		r.op = (uint8_t)op;
		r.name = f[1];
		r.version = f[3];
		meta.resolvables.push_back(r);
	}
	if (!have_name || !have_version || !have_arch || !have_summary)
		return KPAC_ERR_META;
	// A command-line package has no Deskbar entry. A library has none either.
	if ((meta.cli || meta.lib) && !meta.applets.empty())
		return KPAC_ERR_META;
	if (meta.lib && !kpac_cli_pkg_ok(meta.name))
		return KPAC_ERR_META;
	if (!meta.fetches.empty() && !meta.cli)
		return KPAC_ERR_META;
	if (!meta.launches.empty() && meta.fetches.empty())
		return KPAC_ERR_META;
	if (!meta.launch_env.empty() && meta.fetches.empty())
		return KPAC_ERR_META;
	if (meta.cpu_level != 0 && meta.fetches.empty())
		return KPAC_ERR_META;
	if (!meta.fetches.empty() && meta.launches.empty())
		return KPAC_ERR_META;
	bool self = false;
	bool base = false;
	for (size_t n = 0; n < meta.resolvables.size(); n++) {
		const KpacResolvable &r = meta.resolvables[n];
		if (r.kind == 1 && r.op == 1 && r.name == meta.name
			&& r.version == meta.version)
			self = true;
		if (r.kind == 2 && r.op == 2 && r.name == "kanso_base"
			&& release_ok(r.version))
			base = true;
	}
	if (!self || !base)
		return KPAC_ERR_META;
	return KPAC_OK;
}

kpac_status
read_regular(const std::string &full, std::vector<uint8_t> &data)
{
	/* A symlink is its own member. Opening it would pack the target. */
	int fd = open(full.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return errno == ELOOP ? KPAC_ERR_FORMAT : KPAC_ERR_IO;
	struct stat st;
	if (fstat(fd, &st) != 0) {
		close(fd);
		return KPAC_ERR_IO;
	}
	if (!S_ISREG(st.st_mode)) {
		close(fd);
		return KPAC_ERR_FORMAT;
	}
	if ((uint64_t)st.st_size > kKpacMaxRaw) {
		close(fd);
		return KPAC_ERR_FORMAT;
	}
	data.resize((size_t)st.st_size);
	size_t off = 0;
	while (off < data.size()) {
		ssize_t n = read(fd, data.data() + off, data.size() - off);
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
walk_stage(const std::string &root, const std::string &rel, dev_t dev,
	std::vector<KpacMember> &out, uint64_t &raw_sum)
{
	std::string full = rel.empty() ? root : root + "/" + rel;
	DIR *dir = opendir(full.c_str());
	if (dir == nullptr)
		return KPAC_ERR_IO;
	struct dirent *de;
	errno = 0;
	while ((de = readdir(dir)) != nullptr) {
		std::string name = de->d_name;
		if (name == "." || name == "..")
			continue;
		std::string child = rel.empty() ? name : rel + "/" + name;
		std::string child_full = root + "/" + child;
		struct stat st;
		if (lstat(child_full.c_str(), &st) != 0) {
			closedir(dir);
			return KPAC_ERR_IO;
		}
		if (st.st_dev != dev) {
			closedir(dir);
			return KPAC_ERR_FORMAT;
		}
		if (st.st_mode & (S_ISUID | S_ISGID | S_ISVTX)) {
			closedir(dir);
			return KPAC_ERR_FORMAT;
		}
		if (!kpac_path_ok(child)) {
			closedir(dir);
			return KPAC_ERR_FORMAT;
		}
		if (out.size() >= kKpacMaxToc) {
			closedir(dir);
			return KPAC_ERR_FORMAT;
		}
		KpacMember m;
		memset(m.sha256, 0, sizeof(m.sha256));
		m.path = child;
		m.mode = (uint32_t)(st.st_mode & 0777);
		m.entry_compression = 0;
		m.raw_size = 0;
		m.payload_offset = 0;
		m.payload_size = 0;
		if (S_ISLNK(st.st_mode)) {
			char buf[kKpacMaxPath + 1];
			ssize_t n = readlink(child_full.c_str(), buf, sizeof(buf));
			if (n < 0) {
				closedir(dir);
				return KPAC_ERR_IO;
			}
			if (n == 0 || (size_t)n > kKpacMaxPath) {
				closedir(dir);
				return KPAC_ERR_FORMAT;
			}
			m.kind = 3;
			m.link_target.assign(buf, (size_t)n);
		} else if (S_ISDIR(st.st_mode)) {
			m.kind = 1;
			out.push_back(m);
			kpac_status stt = walk_stage(root, child, dev, out, raw_sum);
			if (stt != KPAC_OK) {
				closedir(dir);
				return stt;
			}
			continue;
		} else if (S_ISREG(st.st_mode)) {
			m.kind = 2;
			kpac_status stt = read_regular(child_full, m.raw);
			if (stt != KPAC_OK) {
				closedir(dir);
				return stt;
			}
			if (!kpac_add_u64(raw_sum, m.raw.size()) || raw_sum > kKpacMaxRawSum) {
				closedir(dir);
				return KPAC_ERR_FORMAT;
			}
		} else {
			closedir(dir);
			return KPAC_ERR_FORMAT;
		}
		out.push_back(std::move(m));
	}
	if (errno != 0) {
		closedir(dir);
		return KPAC_ERR_IO;
	}
	closedir(dir);
	return KPAC_OK;
}

kpac_status
add_fetch_members(std::vector<KpacMember> &members, const Meta &meta)
{
	std::map<std::string, uint8_t> kinds;
	for (size_t i = 0; i < members.size(); i++)
		kinds[members[i].path] = members[i].kind;
	for (size_t f = 0; f < meta.fetches.size(); f++) {
		const KpacMember &fetch = meta.fetches[f];
		if (kinds.count(fetch.path))
			return KPAC_ERR_META;
		std::string acc;
		size_t i = 0;
		while (i < fetch.path.size()) {
			size_t slash = fetch.path.find('/', i);
			if (slash == std::string::npos)
				break;
			std::string comp = fetch.path.substr(i, slash - i);
			acc = acc.empty() ? comp : acc + "/" + comp;
			std::map<std::string, uint8_t>::iterator it = kinds.find(acc);
			if (it == kinds.end()) {
				if (members.size() >= kKpacMaxToc)
					return KPAC_ERR_FORMAT;
				KpacMember dir;
				memset(dir.sha256, 0, sizeof(dir.sha256));
				dir.path = acc;
				dir.kind = 1;
				dir.entry_compression = 0;
				dir.mode = 0755;
				dir.raw_size = 0;
				dir.payload_offset = 0;
				dir.payload_size = 0;
				members.push_back(dir);
				kinds[acc] = 1;
			} else if (it->second != 1)
				return KPAC_ERR_META;
			i = slash + 1;
		}
		if (members.size() >= kKpacMaxToc)
			return KPAC_ERR_FORMAT;
		members.push_back(fetch);
		kinds[fetch.path] = 4;
	}
	return KPAC_OK;
}

bool
member_less(const KpacMember &a, const KpacMember &b)
{
	return strcmp(a.path.c_str(), b.path.c_str()) < 0;
}

kpac_status
finish_members(std::vector<KpacMember> &members)
{
	std::sort(members.begin(), members.end(), member_less);
	std::map<std::string, size_t> index;
	for (size_t i = 0; i < members.size(); i++) {
		if (index.count(members[i].path))
			return KPAC_ERR_FORMAT;
		size_t slash = members[i].path.rfind('/');
		if (slash != std::string::npos) {
			std::string parent = members[i].path.substr(0, slash);
			std::map<std::string, size_t>::iterator it = index.find(parent);
			if (it == index.end() || members[it->second].kind != 1)
				return KPAC_ERR_FORMAT;
		}
		index[members[i].path] = i;
	}
	for (size_t i = 0; i < members.size(); i++) {
		if (members[i].kind != 3)
			continue;
		std::string resolved;
		if (!kpac_resolve_link(members[i].path, members[i].link_target,
				resolved))
			return KPAC_ERR_FORMAT;
		if (index.find(resolved) == index.end())
			return KPAC_ERR_FORMAT;
	}
	return KPAC_OK;
}

void
encode_identity(const Meta &meta, bool v2, std::vector<uint8_t> &out)
{
	kpac_put_u16(out, (uint16_t)meta.name.size());
	kpac_put_u16(out, (uint16_t)meta.version.size());
	kpac_put_u16(out, (uint16_t)meta.architecture.size());
	kpac_put_u16(out, (uint16_t)meta.summary.size());
	kpac_put_bytes(out, meta.name.data(), meta.name.size());
	kpac_put_bytes(out, meta.version.data(), meta.version.size());
	kpac_put_bytes(out, meta.architecture.data(), meta.architecture.size());
	kpac_put_bytes(out, meta.summary.data(), meta.summary.size());
	// Older readers stop at the summary. An app package stays the old
	// identity. cli and lib are both three bytes, so a reader that
	// knows one still refuses the other. A fetched member adds the
	// launch tail after the kind word, and the archive version is 2.
	if (meta.cli || meta.lib || v2) {
		const char *word = meta.lib ? "lib" : "cli";
		kpac_put_u16(out, 3);
		kpac_put_bytes(out, word, 3);
	}
	if (!v2)
		return;
	out.push_back(meta.cpu_level);
	kpac_put_u16(out, (uint16_t)meta.launches.size());
	kpac_put_u16(out, (uint16_t)meta.launch_env.size());
	for (size_t i = 0; i < meta.launches.size(); i++) {
		const KpacLaunch &launch = meta.launches[i];
		kpac_put_u16(out, (uint16_t)launch.command.size());
		kpac_put_u16(out, (uint16_t)launch.exec_path.size());
		kpac_put_u16(out, (uint16_t)launch.state.size());
		kpac_put_bytes(out, launch.command.data(), launch.command.size());
		kpac_put_bytes(out, launch.exec_path.data(), launch.exec_path.size());
		kpac_put_bytes(out, launch.state.data(), launch.state.size());
	}
	for (size_t i = 0; i < meta.launch_env.size(); i++) {
		kpac_put_u16(out, (uint16_t)meta.launch_env[i].size());
		kpac_put_bytes(out, meta.launch_env[i].data(),
			meta.launch_env[i].size());
	}
}

void
encode_resolvables(const Meta &meta, std::vector<uint8_t> &out)
{
	for (size_t i = 0; i < meta.resolvables.size(); i++) {
		const KpacResolvable &r = meta.resolvables[i];
		out.push_back(r.kind);
		out.push_back(r.op);
		kpac_put_u16(out, (uint16_t)r.name.size());
		kpac_put_u16(out, (uint16_t)r.version.size());
		kpac_put_u16(out, 0);
		kpac_put_bytes(out, r.name.data(), r.name.size());
		kpac_put_bytes(out, r.version.data(), r.version.size());
	}
}

void
encode_applets(const Meta &meta, std::vector<uint8_t> &out)
{
	for (size_t i = 0; i < meta.applets.size(); i++) {
		const KpacApplet &a = meta.applets[i];
		kpac_put_u16(out, (uint16_t)a.section.size());
		kpac_put_u16(out, (uint16_t)a.menu_name.size());
		kpac_put_u16(out, (uint16_t)a.exec_path.size());
		kpac_put_u16(out, 0);
		kpac_put_bytes(out, a.section.data(), a.section.size());
		kpac_put_bytes(out, a.menu_name.data(), a.menu_name.size());
		kpac_put_bytes(out, a.exec_path.data(), a.exec_path.size());
	}
}

size_t
toc_entry_size(const KpacMember &m)
{
	size_t n = 70 + m.path.size() + m.link_target.size();
	for (size_t i = 0; i < m.attrs.size(); i++)
		n += 12 + m.attrs[i].name.size() + m.attrs[i].value.size();
	return n;
}

void
encode_toc(const std::vector<KpacMember> &members, std::vector<uint8_t> &out)
{
	for (size_t i = 0; i < members.size(); i++) {
		const KpacMember &m = members[i];
		kpac_put_u16(out, (uint16_t)m.path.size());
		out.push_back(m.kind);
		out.push_back(m.entry_compression);
		kpac_put_u32(out, m.mode);
		kpac_put_u64(out, m.raw_size);
		kpac_put_u64(out, m.payload_offset);
		kpac_put_u64(out, m.payload_size);
		kpac_put_u32(out, (uint32_t)m.attrs.size());
		kpac_put_u16(out, (uint16_t)m.link_target.size());
		kpac_put_bytes(out, m.sha256, 32);
		kpac_put_bytes(out, m.path.data(), m.path.size());
		if (!m.link_target.empty())
			kpac_put_bytes(out, m.link_target.data(), m.link_target.size());
		for (size_t a = 0; a < m.attrs.size(); a++) {
			const KpacAttr &attr = m.attrs[a];
			kpac_put_u16(out, (uint16_t)attr.name.size());
			kpac_put_u16(out, 0);
			kpac_put_u32(out, attr.type_code);
			kpac_put_u32(out, (uint32_t)attr.value.size());
			kpac_put_bytes(out, attr.name.data(), attr.name.size());
			if (!attr.value.empty())
				kpac_put_bytes(out, attr.value.data(), attr.value.size());
		}
	}
}

kpac_status
build_archive(const Meta &meta, std::vector<KpacMember> &members,
	std::vector<uint8_t> &file)
{
	bool any_frame = false;
	bool any_fetch = false;
	uint64_t payload_bytes = 0;
	for (size_t i = 0; i < members.size(); i++) {
		KpacMember &m = members[i];
		if (m.kind == 4) {
			any_fetch = true;
			m.entry_compression = 0;
			m.payload_size = 0;
			m.payload_offset = 0;
			m.payload.clear();
			continue;
		}
		if (m.kind != 2) {
			m.entry_compression = 0;
			m.raw_size = 0;
			m.payload_size = 0;
			m.payload.clear();
			memset(m.sha256, 0, 32);
			continue;
		}
		m.raw_size = m.raw.size();
		if (!kpac_sha256(m.raw.data(), m.raw.size(), m.sha256))
			return KPAC_ERR_IO;
		if (m.raw.empty()) {
			m.entry_compression = 0;
			m.payload_size = 0;
			m.payload.clear();
			continue;
		}
		if (!kpac_zstd_compress(m.raw.data(), m.raw.size(), m.payload))
			return KPAC_ERR_IO;
		m.entry_compression = 1;
		m.payload_size = m.payload.size();
		any_frame = true;
		if (!kpac_add_u64(payload_bytes, m.payload_size))
			return KPAC_ERR_FORMAT;
	}

	std::vector<uint8_t> identity;
	std::vector<uint8_t> resolvables;
	std::vector<uint8_t> applets;
	encode_identity(meta, any_fetch, identity);
	encode_resolvables(meta, resolvables);
	encode_applets(meta, applets);
	if (identity.empty())
		return KPAC_ERR_FORMAT;

	uint64_t toc_bytes = 0;
	for (size_t i = 0; i < members.size(); i++) {
		if (!kpac_add_u64(toc_bytes, toc_entry_size(members[i])))
			return KPAC_ERR_FORMAT;
	}

	uint64_t cursor = kKpacHeaderSize;
	uint64_t identity_off = cursor;
	if (!kpac_add_u64(cursor, identity.size()))
		return KPAC_ERR_FORMAT;
	uint64_t toc_off = 0;
	if (!members.empty()) {
		toc_off = cursor;
		if (!kpac_add_u64(cursor, toc_bytes))
			return KPAC_ERR_FORMAT;
	} else
		toc_bytes = 0;
	uint64_t res_off = 0;
	uint64_t res_bytes = resolvables.size();
	if (!meta.resolvables.empty()) {
		res_off = cursor;
		if (!kpac_add_u64(cursor, res_bytes))
			return KPAC_ERR_FORMAT;
	} else
		res_bytes = 0;
	uint64_t applet_off = 0;
	uint64_t applet_bytes = applets.size();
	if (!meta.applets.empty()) {
		applet_off = cursor;
		if (!kpac_add_u64(cursor, applet_bytes))
			return KPAC_ERR_FORMAT;
	} else
		applet_bytes = 0;
	for (size_t i = 0; i < members.size(); i++) {
		if (members[i].payload_size > 0) {
			members[i].payload_offset = cursor;
			if (!kpac_add_u64(cursor, members[i].payload_size))
				return KPAC_ERR_FORMAT;
		} else
			members[i].payload_offset = 0;
	}
	if (cursor > kKpacMaxFile)
		return KPAC_ERR_FORMAT;

	std::vector<uint8_t> toc;
	encode_toc(members, toc);
	if (toc.size() != toc_bytes)
		return KPAC_ERR_FORMAT;

	std::vector<uint8_t> body;
	body.reserve((size_t)(cursor - kKpacHeaderSize));
	kpac_put_bytes(body, identity.data(), identity.size());
	kpac_put_bytes(body, toc.data(), toc.size());
	kpac_put_bytes(body, resolvables.data(), resolvables.size());
	kpac_put_bytes(body, applets.data(), applets.size());
	for (size_t i = 0; i < members.size(); i++) {
		if (members[i].payload_size == 0)
			continue;
		kpac_put_bytes(body, members[i].payload.data(),
			members[i].payload.size());
	}
	if (kKpacHeaderSize + body.size() != cursor)
		return KPAC_ERR_FORMAT;

	uint8_t body_sha[32];
	if (!kpac_sha256(body.data(), body.size(), body_sha))
		return KPAC_ERR_IO;

	uint8_t header[kKpacHeaderSize];
	memset(header, 0, sizeof(header));
	memcpy(header + kOffMagic, "KPAC", 4);
	kpac_store_u16(header + kOffVersion, any_fetch ? 2 : 1);
	kpac_store_u16(header + kOffHeaderSize, (uint16_t)kKpacHeaderSize);
	kpac_store_u32(header + kOffFlags, 0);
	kpac_store_u32(header + kOffTocCount, (uint32_t)members.size());
	kpac_store_u64(header + kOffTocOff, toc_off);
	kpac_store_u64(header + kOffTocBytes, toc_bytes);
	kpac_store_u32(header + kOffResCount, (uint32_t)meta.resolvables.size());
	kpac_store_u32(header + kOffAppCount, (uint32_t)meta.applets.size());
	kpac_store_u64(header + kOffResOff, res_off);
	kpac_store_u64(header + kOffResBytes, res_bytes);
	kpac_store_u64(header + kOffAppletOff, applet_off);
	kpac_store_u64(header + kOffAppletBytes, applet_bytes);
	kpac_store_u64(header + kOffIdOff, identity_off);
	kpac_store_u64(header + kOffIdBytes, identity.size());
	kpac_store_u64(header + kOffSigOff, 0);
	kpac_store_u64(header + kOffPayloadBytes, payload_bytes);
	kpac_store_u16(header + kOffCompression, any_frame ? 1 : 0);
	kpac_store_u16(header + kOffNet, meta.net);

	uint8_t header_sha[32];
	if (!kpac_sha256(header, sizeof(header), header_sha))
		return KPAC_ERR_IO;
	memcpy(header + kOffHeaderSha, header_sha, 32);
	memcpy(header + kOffBodySha, body_sha, 32);

	file.assign(header, header + sizeof(header));
	file.insert(file.end(), body.begin(), body.end());
	return KPAC_OK;
}

kpac_status
kpac_create_impl(const char *stage_dir, const char *meta_path,
	const char *output_path)
{
	if (stage_dir == nullptr || meta_path == nullptr || output_path == nullptr)
		return KPAC_ERR_USAGE;
	std::vector<uint8_t> meta_bytes;
	kpac_status st = kpac_read_whole(meta_path, meta_bytes, kKpacMaxFile,
		KPAC_ERR_META);
	if (st != KPAC_OK)
		return st;
	Meta meta;
	st = parse_meta(meta_bytes, meta);
	if (st != KPAC_OK)
		return st;

	struct stat root_st;
	if (lstat(stage_dir, &root_st) != 0)
		return KPAC_ERR_IO;
	if (!S_ISDIR(root_st.st_mode))
		return KPAC_ERR_IO;

	std::vector<KpacMember> members;
	uint64_t raw_sum = 0;
	st = walk_stage(stage_dir, "", root_st.st_dev, members, raw_sum);
	if (st != KPAC_OK)
		return st;
	st = add_fetch_members(members, meta);
	if (st != KPAC_OK)
		return st;
	st = finish_members(members);
	if (st != KPAC_OK)
		return st;
	for (size_t i = 0; i < members.size(); i++) {
		const KpacMember &m = members[i];
		if (meta.lib) {
			bool ok = m.kind == 1
				? kpac_lib_dir_ok(meta.name, m.path)
				: kpac_lib_file_ok(meta.name, m.path);
			if (!ok)
				return KPAC_ERR_META;
		} else if (kpac_in_lib_tree(m.path)
			&& !(m.kind == 1 && m.path == "usr/lib/kanso/lib")) {
			return KPAC_ERR_META;
		}
	}
	if (meta.cli) {
		if (!kpac_cli_pkg_ok(meta.name))
			return KPAC_ERR_META;
		if (!meta.launches.empty()) {
			for (size_t n = 0; n < meta.launches.size(); n++) {
				bool found = false;
				for (size_t i = 0; i < members.size(); i++) {
					if (kpac_launch_member_ok(meta.launches[n].exec_path,
							members[i].path, members[i].kind,
							members[i].mode))
						found = true;
				}
				if (!found)
					return KPAC_ERR_META;
			}
		} else {
			std::vector<std::string> commands;
			for (size_t i = 0; i < members.size(); i++) {
				const KpacMember &m = members[i];
				std::string leaf;
				if (!kpac_cli_bindir(m.path, &leaf))
					continue;
				if (m.kind != 2 || (m.mode & 0111) == 0)
					continue;
				if (!kpac_cli_cmd_ok(leaf))
					return KPAC_ERR_META;
				for (size_t c = 0; c < commands.size(); c++) {
					if (commands[c] == leaf)
						return KPAC_ERR_META;
				}
				commands.push_back(leaf);
			}
			if (commands.empty())
				return KPAC_ERR_META;
		}
	}

	std::map<std::string, size_t> index;
	for (size_t i = 0; i < members.size(); i++)
		index[members[i].path] = i;

	for (size_t i = 0; i < meta.attrs.size(); i++) {
		std::map<std::string, size_t>::iterator it = index.find(meta.attrs[i].path);
		if (it == index.end())
			return KPAC_ERR_META;
		KpacMember &m = members[it->second];
		if (m.attrs.size() >= kKpacMaxAttr)
			return KPAC_ERR_FORMAT;
		m.attrs.push_back(meta.attrs[i].attr);
	}

	for (size_t i = 0; i < meta.applets.size(); i++) {
		bool found = false;
		for (size_t n = 0; n < members.size(); n++) {
			if (kpac_is_exec_member(meta.applets[i].exec_path,
					members[n].path, members[n].kind, members[n].mode))
				found = true;
		}
		if (!found)
			return KPAC_ERR_META;
	}

	std::vector<uint8_t> file;
	st = build_archive(meta, members, file);
	if (st != KPAC_OK)
		return st;
	return kpac_write_file(output_path, file.data(), file.size());
}

}

extern "C" kpac_status
kpac_create(const char *stage_dir, const char *meta_path, const char *output_path)
{
	try {
		return kpac_create_impl(stage_dir, meta_path, output_path);
	} catch (const std::bad_alloc &) {
		return KPAC_ERR_IO;
	}
}
