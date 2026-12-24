#include "cli_launch.h"

#include "../kpac_internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/stat.h>

namespace {

const char kRunner[] = "/usr/bin/kpac-cli";

std::string
env_dir(const char *key, const char *fallback)
{
	const char *env = getenv(key);
	std::string s = (env == nullptr || env[0] == '\0') ? fallback : env;
	while (s.size() > 1 && s.back() == '/')
		s.pop_back();
	if (s.empty() || s[0] != '/')
		return std::string();
	if (s.find("/../") != std::string::npos || s.find("/./") != std::string::npos)
		return std::string();
	if (s.size() >= 3 && s.compare(s.size() - 3, 3, "/..") == 0)
		return std::string();
	if (s == "/." || s == "/..")
		return std::string();
	return s;
}

kpac_status
mkdir_p(const std::string &path)
{
	if (path.empty() || path[0] != '/')
		return KPAC_ERR_IO;
	std::string cur;
	for (size_t i = 1; i <= path.size(); i++) {
		if (i != path.size() && path[i] != '/')
			continue;
		cur = path.substr(0, i);
		if (mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST)
			return KPAC_ERR_IO;
	}
	return KPAC_OK;
}

kpac_status
write_file(const std::string &path, const std::string &body)
{
	int fd = open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0644);
	if (fd < 0)
		return KPAC_ERR_IO;
	size_t off = 0;
	while (off < body.size()) {
		ssize_t n = write(fd, body.data() + off, body.size() - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			unlink(path.c_str());
			return KPAC_ERR_IO;
		}
		if (n == 0) {
			close(fd);
			unlink(path.c_str());
			return KPAC_ERR_IO;
		}
		off += (size_t)n;
	}
	if (fsync(fd) != 0 || close(fd) != 0) {
		unlink(path.c_str());
		return KPAC_ERR_IO;
	}
	return KPAC_OK;
}

std::string
read_file(const std::string &path)
{
	FILE *f = fopen(path.c_str(), "re");
	if (f == nullptr)
		return std::string();
	std::string out;
	char buf[512];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
		out.append(buf, n);
	fclose(f);
	return out;
}

std::string
index_package(const std::string &text)
{
	const char *key = "package ";
	if (text.compare(0, 8, key) != 0)
		return std::string();
	size_t nl = text.find('\n');
	if (nl == std::string::npos)
		return text.substr(8);
	return text.substr(8, nl - 8);
}

int
member_index(const kpac *pkg, const KpacLaunch &launch)
{
	for (size_t i = 0; i < pkg->members.size(); i++) {
		if (kpac_launch_member_ok(launch.exec_path, pkg->members[i].path,
				pkg->members[i].kind, pkg->members[i].mode))
			return (int)i;
	}
	return -1;
}

std::string
index_text(const kpac *pkg, const KpacLaunch &launch, const std::string &rel,
	const std::string &uuid)
{
	std::string text;
	text += "package ";
	text += pkg->name;
	text += "\nexec ";
	text += rel;
	text += "\nblob ";
	text += uuid;
	text += "\nstate ";
	text += launch.state;
	text += "\nnet ";
	text += pkg->net == 1 ? "no" : "yes";
	text += "\ncpu ";
	text += std::to_string((unsigned)pkg->cpu_level);
	text += "\n";
	for (size_t i = 0; i < pkg->launch_env.size(); i++) {
		text += "env ";
		text += pkg->launch_env[i];
		text += "\n";
	}
	return text;
}

}

kpac_status
kpac_launch_stage(const kpac *pkg, const std::vector<std::string> &blob_uuids,
	KpacLaunchStage *out)
{
	if (pkg == nullptr || out == nullptr)
		return KPAC_ERR_USAGE;
	out->temps.clear();
	out->renames.clear();
	out->retire.clear();
	if (pkg->launches.empty())
		return KPAC_OK;
	if (blob_uuids.size() != pkg->members.size())
		return KPAC_ERR_IO;
	std::string bin = env_dir("KANSO_CLI_BIN", "/usr/lib/kanso/cli-bin");
	std::string index = env_dir("KANSO_CLI_LAUNCH",
		"/var/lib/kanso/cli-launch/by-name");
	if (bin.empty() || index.empty())
		return KPAC_ERR_USAGE;
	kpac_status st = mkdir_p(bin);
	if (st != KPAC_OK)
		return st;
	st = mkdir_p(index);
	if (st != KPAC_OK)
		return st;

	for (size_t i = 0; i < pkg->launches.size(); i++) {
		const std::string &command = pkg->launches[i].command;
		std::string live = index + "/" + command;
		struct stat stbuf;
		if (lstat(live.c_str(), &stbuf) != 0) {
			if (errno != ENOENT)
				return KPAC_ERR_IO;
			continue;
		}
		std::string owner = index_package(read_file(live));
		if (owner != pkg->name)
			return KPAC_ERR_META;
	}

	DIR *dir = opendir(index.c_str());
	if (dir == nullptr)
		return KPAC_ERR_IO;
	struct dirent *de;
	while ((de = readdir(dir)) != nullptr) {
		std::string name = de->d_name;
		if (name == "." || name == ".." || !kpac_cli_cmd_ok(name))
			continue;
		bool keep = false;
		for (size_t i = 0; i < pkg->launches.size(); i++) {
			if (pkg->launches[i].command == name)
				keep = true;
		}
		if (keep)
			continue;
		std::string live = index + "/" + name;
		if (index_package(read_file(live)) != pkg->name)
			continue;
		out->retire.push_back(live);
		out->retire.push_back(bin + "/" + name);
	}
	closedir(dir);

	for (size_t i = 0; i < pkg->launches.size(); i++) {
		const KpacLaunch &launch = pkg->launches[i];
		int mi = member_index(pkg, launch);
		if (mi < 0 || blob_uuids[(size_t)mi].empty()) {
			for (size_t t = 0; t < out->temps.size(); t++)
				unlink(out->temps[t].c_str());
			out->temps.clear();
			return KPAC_ERR_IO;
		}
		std::string rel = launch.exec_path.substr(1);
		std::string body = index_text(pkg, launch, rel, blob_uuids[(size_t)mi]);
		std::string idx_tmp = index + "/" + launch.command + ".kpac-new";
		std::string link_tmp = bin + "/" + launch.command + ".kpac-new";
		st = write_file(idx_tmp, body);
		if (st != KPAC_OK) {
			for (size_t t = 0; t < out->temps.size(); t++)
				unlink(out->temps[t].c_str());
			out->temps.clear();
			return st;
		}
		out->temps.push_back(idx_tmp);
		if (unlink(link_tmp.c_str()) != 0 && errno != ENOENT) {
			for (size_t t = 0; t < out->temps.size(); t++)
				unlink(out->temps[t].c_str());
			out->temps.clear();
			return KPAC_ERR_IO;
		}
		if (symlink(kRunner, link_tmp.c_str()) != 0) {
			for (size_t t = 0; t < out->temps.size(); t++)
				unlink(out->temps[t].c_str());
			out->temps.clear();
			return KPAC_ERR_IO;
		}
		out->temps.push_back(link_tmp);
		out->renames.push_back(std::make_pair(idx_tmp,
			index + "/" + launch.command));
		out->renames.push_back(std::make_pair(link_tmp,
			bin + "/" + launch.command));
	}
	return KPAC_OK;
}

kpac_status
kpac_launch_publish(const KpacLaunchStage *stage)
{
	if (stage == nullptr)
		return KPAC_ERR_USAGE;
	for (size_t i = 0; i < stage->renames.size(); i++) {
		if (rename(stage->renames[i].first.c_str(),
				stage->renames[i].second.c_str()) != 0) {
			unlink(stage->renames[i].first.c_str());
			return KPAC_ERR_IO;
		}
	}
	for (size_t i = 0; i < stage->retire.size(); i++)
		unlink(stage->retire[i].c_str());
	return KPAC_OK;
}

kpac_status
kpac_launch_retire(const char *package)
{
	if (package == nullptr || package[0] == '\0')
		return KPAC_ERR_USAGE;
	if (!kpac_cli_pkg_ok(package))
		return KPAC_ERR_META;
	std::string bin = env_dir("KANSO_CLI_BIN", "/usr/lib/kanso/cli-bin");
	std::string index = env_dir("KANSO_CLI_LAUNCH",
		"/var/lib/kanso/cli-launch/by-name");
	if (bin.empty() || index.empty())
		return KPAC_OK;
	DIR *dir = opendir(index.c_str());
	if (dir == nullptr)
		return errno == ENOENT ? KPAC_OK : KPAC_ERR_IO;
	struct dirent *de;
	while ((de = readdir(dir)) != nullptr) {
		std::string name = de->d_name;
		if (!kpac_cli_cmd_ok(name))
			continue;
		std::string live = index + "/" + name;
		if (index_package(read_file(live)) != package)
			continue;
		unlink(live.c_str());
		unlink((bin + "/" + name).c_str());
	}
	closedir(dir);
	return KPAC_OK;
}
