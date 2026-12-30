// Document paths go to the filetree socket. With no server they fail
// closed. A host path stays a kernel fd.
#include "core/session_user.h"
#include "fs/path_cache.h"
#include "fs/query_scan.h"
#include "fs/vfs_session.h"
#include "fs/app_list.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/un.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <Errors.h>
#include <TypeConstants.h>
#include <fs_attr.h>
#include <syscalls.h>

#include <gtest/gtest.h>

namespace {

std::string
Leaf(const std::string& path)
{
	auto pos = path.find_last_of('/');
	if (pos == std::string::npos)
		return path;
	return path.substr(pos + 1);
}

bool
WriteAll(int fd, const void* data, size_t size)
{
	const char* bytes = static_cast<const char*>(data);
	size_t done = 0;
	while (done < size) {
		ssize_t n = ::send(fd, bytes + done, size - done, MSG_NOSIGNAL);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		if (n == 0)
			return false;
		done += static_cast<size_t>(n);
	}
	return true;
}

bool
ReadExact(int fd, void* data, size_t size)
{
	char* bytes = static_cast<char*>(data);
	size_t done = 0;
	while (done < size) {
		ssize_t n = ::recv(fd, bytes + done, size - done, 0);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		if (n == 0)
			return false;
		done += static_cast<size_t>(n);
	}
	return true;
}

bool
ReadLine(int fd, std::string* line)
{
	line->clear();
	while (line->size() < 8192) {
		char ch = 0;
		ssize_t n = ::recv(fd, &ch, 1, 0);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		if (n == 0)
			return false;
		if (ch == '\n')
			return true;
		line->push_back(ch);
	}
	return false;
}

bool
TakeWord(const std::string& line, size_t* at, std::string* word)
{
	while (*at < line.size() && line[*at] == ' ')
		++*at;
	if (*at >= line.size())
		return false;
	size_t start = *at;
	while (*at < line.size() && line[*at] != ' ')
		++*at;
	*word = line.substr(start, *at - start);
	return true;
}

bool
TakeI64(const std::string& line, size_t* at, int64_t* out)
{
	std::string word;
	if (!TakeWord(line, at, &word))
		return false;
	char* end = nullptr;
	long long value = strtoll(word.c_str(), &end, 10);
	if (end == word.c_str() || *end != '\0')
		return false;
	*out = static_cast<int64_t>(value);
	return true;
}

std::string
Rest(const std::string& line, size_t at)
{
	while (at < line.size() && line[at] == ' ')
		++at;
	return line.substr(at);
}

struct FakeNode {
	bool dir = false;
	int64_t parent = 0;
	std::string path;
	std::string data;
	std::string link;
};

const char*
KindWord(const FakeNode& node)
{
	if (node.dir)
		return "dir ";
	if (!node.link.empty())
		return "link ";
	return "file ";
}

// In-process stand-in for Init. No postgres. Speaks the filetree socket.
class FakeTree {
public:
	FakeTree()
	{
		nodes_[1] = FakeNode{true, 0, "/users", ""};
		by_path_["/users"] = 1;
		next_id_ = 2;
	}

	// Before Start: a folder or document at path, whose parent exists.
	int64_t Add(const std::string& path, bool dir, const std::string& data)
	{
		int64_t id = next_id_++;
		std::string parent = path.substr(0, path.find_last_of('/'));
		nodes_[id] = FakeNode{dir, by_path_[parent], path, data, ""};
		by_path_[path] = id;
		return id;
	}

	bool Has(const std::string& path) const
	{
		return by_path_.count(path) != 0;
	}

	bool Start()
	{
		listen_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
		if (listen_ < 0)
			return false;
		struct sockaddr_un addr;
		memset(&addr, 0, sizeof(addr));
		addr.sun_family = AF_UNIX;
		addr.sun_path[0] = '\0';
		memcpy(addr.sun_path + 1, "kanso/filetree", 14);
		socklen_t len = static_cast<socklen_t>(
			offsetof(struct sockaddr_un, sun_path) + 1 + 14);
		if (bind(listen_, reinterpret_cast<struct sockaddr*>(&addr), len) != 0
			|| listen(listen_, 8) != 0) {
			::close(listen_);
			listen_ = -1;
			return false;
		}
		stop_ = false;
		thread_ = std::thread([this] { Loop(); });
		return true;
	}

	void Stop()
	{
		stop_ = true;
		if (thread_.joinable())
			thread_.join();
		if (listen_ >= 0) {
			::close(listen_);
			listen_ = -1;
		}
	}

	~FakeTree()
	{
		Stop();
	}

private:
	void Loop()
	{
		while (!stop_) {
			struct pollfd pfd;
			pfd.fd = listen_;
			pfd.events = POLLIN;
			pfd.revents = 0;
			int rc = ::poll(&pfd, 1, 50);
			if (rc <= 0)
				continue;
			int client = ::accept(listen_, nullptr, nullptr);
			if (client < 0)
				continue;
			Serve(client);
			::close(client);
		}
	}

	// FileTree_Walk: stop at the first link the path passes through.
	void Walk(int fd, const std::string& line, size_t at)
	{
		int64_t follow = 0;
		if (!TakeI64(line, &at, &follow) || follow < 0 || follow > 1) {
			WriteAll(fd, "ERR\n", 4);
			return;
		}
		std::string path = Rest(line, at);
		std::string prefix;
		int64_t id = 1;
		size_t pos = 0;
		while (pos < path.size()) {
			size_t start = path.find_first_not_of('/', pos);
			if (start == std::string::npos)
				break;
			size_t end = path.find('/', start);
			if (end == std::string::npos)
				end = path.size();
			prefix += "/" + path.substr(start, end - start);
			pos = end;
			auto it = by_path_.find(prefix);
			if (it == by_path_.end()) {
				WriteAll(fd, "ID 0\n", 5);
				return;
			}
			id = it->second;
			const FakeNode& node = nodes_[id];
			bool last = path.find_first_not_of('/', end) == std::string::npos;
			if (!node.link.empty() && (!last || follow == 1)) {
				std::string reply = "LINK " + std::to_string(end) + " " + node.link + "\n";
				WriteAll(fd, reply.data(), reply.size());
				return;
			}
		}
		std::string reply = "ID " + std::to_string(id) + "\n";
		WriteAll(fd, reply.data(), reply.size());
	}

	void Serve(int fd)
	{
		std::string line;
		if (!ReadLine(fd, &line))
			return;
		served++;
		size_t at = 0;
		std::string verb;
		if (!TakeWord(line, &at, &verb)) {
			WriteAll(fd, "ERR\n", 4);
			return;
		}
		if (verb == "RESOLVE") {
			std::string path = Rest(line, at);
			int64_t id = 0;
			auto it = by_path_.find(path);
			if (it != by_path_.end())
				id = it->second;
			std::string reply = "ID " + std::to_string(id) + "\n";
			WriteAll(fd, reply.data(), reply.size());
			return;
		}
		if (verb == "WALK") {
			Walk(fd, line, at);
			return;
		}
		if (verb == "READLINK") {
			int64_t id = 0;
			auto it = nodes_.end();
			if (TakeI64(line, &at, &id))
				it = nodes_.find(id);
			if (it == nodes_.end() || it->second.link.empty()) {
				WriteAll(fd, "ERR\n", 4);
				return;
			}
			std::string reply = "TARGET " + it->second.link + "\n";
			WriteAll(fd, reply.data(), reply.size());
			return;
		}
		if (verb == "SYMLINK") {
			int64_t parent = 0;
			int64_t size = 0;
			if (!TakeI64(line, &at, &parent) || !TakeI64(line, &at, &size)
				|| size < 1 || size > 4095) {
				WriteAll(fd, "ERR\n", 4);
				return;
			}
			std::string name = Rest(line, at);
			std::string target(static_cast<size_t>(size), '\0');
			auto parentNode = nodes_.find(parent);
			if (!ReadExact(fd, target.data(), target.size()) || parentNode == nodes_.end()
				|| target.find('\n') != std::string::npos) {
				WriteAll(fd, "ERR\n", 4);
				return;
			}
			std::string path = parentNode->second.path + "/" + name;
			if (by_path_.count(path) != 0) {
				WriteAll(fd, "ID 0\n", 5);
				return;
			}
			int64_t id = next_id_++;
			nodes_[id] = FakeNode{false, parent, path, "", target};
			by_path_[path] = id;
			std::string reply = "ID " + std::to_string(id) + "\n";
			WriteAll(fd, reply.data(), reply.size());
			return;
		}
		if (verb == "STAT") {
			int64_t id = 0;
			if (!TakeI64(line, &at, &id) || nodes_.find(id) == nodes_.end()) {
				WriteAll(fd, "ERR\n", 4);
				return;
			}
			const FakeNode& node = nodes_[id];
			size_t size = node.link.empty() ? node.data.size() : node.link.size();
			std::string reply = std::string("STAT ") + KindWord(node)
				+ std::to_string(size) + " " + std::to_string(node.parent) + "\n";
			WriteAll(fd, reply.data(), reply.size());
			return;
		}
		if (verb == "LIST") {
			int64_t id = 0;
			if (!TakeI64(line, &at, &id) || nodes_.find(id) == nodes_.end()) {
				WriteAll(fd, "ERR\n", 4);
				return;
			}
			std::vector<int64_t> kids;
			for (const auto& item : nodes_) {
				if (item.second.parent == id)
					kids.push_back(item.first);
			}
			std::string reply = "COUNT " + std::to_string(kids.size()) + "\n";
			for (int64_t child : kids) {
				const FakeNode& node = nodes_[child];
				reply += "ENT ";
				reply += KindWord(node);
				reply += std::to_string(child);
				reply += " ";
				reply += Leaf(node.path);
				reply += "\n";
			}
			reply += "END\n";
			WriteAll(fd, reply.data(), reply.size());
			return;
		}
		if (verb == "CREATE") {
			int64_t parent = 0;
			int64_t size = 0;
			if (!TakeI64(line, &at, &parent) || !TakeI64(line, &at, &size)) {
				WriteAll(fd, "ERR\n", 4);
				return;
			}
			std::string name = Rest(line, at);
			std::string bytes(static_cast<size_t>(size > 0 ? size : 0), '\0');
			if (size > 0 && !ReadExact(fd, bytes.data(), static_cast<size_t>(size))) {
				WriteAll(fd, "ERR\n", 4);
				return;
			}
			auto parentNode = nodes_.find(parent);
			if (parentNode == nodes_.end()) {
				WriteAll(fd, "ID 0\n", 5);
				return;
			}
			std::string path = parentNode->second.path + "/" + name;
			if (by_path_.count(path) != 0) {
				WriteAll(fd, "ID 0\n", 5);
				return;
			}
			int64_t id = next_id_++;
			nodes_[id] = FakeNode{false, parent, path, size > 0 ? bytes : std::string()};
			by_path_[path] = id;
			std::string reply = "ID " + std::to_string(id) + "\n";
			WriteAll(fd, reply.data(), reply.size());
			return;
		}
		if (verb == "WRITE") {
			int64_t id = 0;
			int64_t size = 0;
			if (!TakeI64(line, &at, &id) || !TakeI64(line, &at, &size)
				|| nodes_.find(id) == nodes_.end()) {
				WriteAll(fd, "ERR\n", 4);
				return;
			}
			std::string bytes(static_cast<size_t>(size > 0 ? size : 0), '\0');
			if (size > 0 && !ReadExact(fd, bytes.data(), static_cast<size_t>(size))) {
				WriteAll(fd, "ERR\n", 4);
				return;
			}
			nodes_[id].data = size > 0 ? bytes : std::string();
			WriteAll(fd, "OK\n", 3);
			return;
		}
		if (verb == "QUERY") {
			std::string op;
			std::string attr;
			if (!TakeWord(line, &at, &op) || !TakeWord(line, &at, &attr)) {
				WriteAll(fd, "ERR\n", 4);
				return;
			}
			std::string value = Rest(line, at);
			if (op == "=" && attr == "BEOS:TYPE" && value == "text/plain") {
				const char* reply =
					"COUNT 1\n"
					"HIT 9 3 /users/user/Desktop/my note.txt\n"
					"END\n";
				WriteAll(fd, reply, strlen(reply));
				return;
			}
			const char* empty = "COUNT 0\nEND\n";
			WriteAll(fd, empty, strlen(empty));
			return;
		}
		if (verb == "APPS") {
			std::string header = "APPS " + std::to_string(apps.size()) + "\n";
			WriteAll(fd, header.data(), header.size());
			WriteAll(fd, apps.data(), apps.size());
			return;
		}
		if (verb == "READ") {
			int64_t id = 0;
			int64_t offset = 0;
			int64_t len = 0;
			if (!TakeI64(line, &at, &id) || !TakeI64(line, &at, &offset)
				|| !TakeI64(line, &at, &len) || nodes_.find(id) == nodes_.end()) {
				WriteAll(fd, "ERR\n", 4);
				return;
			}
			const std::string& data = nodes_[id].data;
			size_t start = offset < 0 ? 0 : static_cast<size_t>(offset);
			size_t count = 0;
			if (start < data.size()) {
				count = data.size() - start;
				if (len >= 0 && count > static_cast<size_t>(len))
					count = static_cast<size_t>(len);
			}
			std::string header = "DATA " + std::to_string(count) + "\n";
			WriteAll(fd, header.data(), header.size());
			if (count > 0)
				WriteAll(fd, data.data() + start, count);
			return;
		}
		WriteAll(fd, "ERR\n", 4);
	}

	int listen_ = -1;
	std::atomic<bool> stop_{false};
	std::thread thread_;

public:
	// Requests that reached this server.
	std::atomic<int> served{0};
	// The APPS body. Set it before Start.
	std::string apps;

private:
	std::map<int64_t, FakeNode> nodes_;
	std::map<std::string, int64_t> by_path_;
	int64_t next_id_ = 2;
};

std::vector<std::string>
DirNames(const char* buffer, ssize_t count)
{
	std::vector<std::string> names;
	const char* cursor = buffer;
	for (ssize_t i = 0; i < count; i++) {
		auto* entry = reinterpret_cast<const struct dirent*>(cursor);
		names.emplace_back(entry->d_name);
		cursor += entry->d_reclen;
	}
	return names;
}

}  // namespace

TEST(VfsSession, DocumentPrefixes)
{
	using kanso::fs::vfs_document_path;
	EXPECT_TRUE(vfs_document_path("/users"));
	EXPECT_TRUE(vfs_document_path("/users/"));
	EXPECT_TRUE(vfs_document_path("/users/a"));
	EXPECT_TRUE(vfs_document_path("/shared"));
	EXPECT_TRUE(vfs_document_path("/shared/docs"));
	EXPECT_TRUE(vfs_document_path("/sandboxes"));
	EXPECT_TRUE(vfs_document_path("/sandboxes/chrome"));
	EXPECT_FALSE(vfs_document_path("/usersomething"));
	EXPECT_FALSE(vfs_document_path("/tmp"));
	EXPECT_FALSE(vfs_document_path("/home"));
	EXPECT_FALSE(vfs_document_path("/"));
	EXPECT_FALSE(vfs_document_path("/data/sandboxes/iceweasel"));
	EXPECT_FALSE(vfs_document_path("/users/../tmp"));
	EXPECT_NE(kanso::fs::vfs_node_dev(), static_cast<dev_t>(makedev(0, 254)));
	EXPECT_NE(kanso::fs::vfs_node_dev(), static_cast<dev_t>(makedev(0, 255)));
}

TEST(VfsSession, CachedNodeSkipsHostInode)
{
	dev_t dev = kanso::fs::vfs_node_dev();
	ASSERT_EQ(kanso::fs::remember_node(dev, 77, "/users/cached-note"), B_OK);
	std::string path;
	ASSERT_EQ(kanso::fs::resolve_node(dev, 77, path), B_OK);
	EXPECT_EQ(path, "/users/cached-note");
}

TEST(VfsSession, OpenFailsClosedWithoutServer)
{
	const char* probe = "/users/kanso-session-probe";
	unlink(probe);
	errno = 0;
	int fd = _kern_open(AT_FDCWD, probe, O_RDWR | O_CREAT, 0644);
	EXPECT_LT(fd, 0);
	EXPECT_EQ(errno, EIO);
	EXPECT_EQ(fd, B_FROM_POSIX_ERROR(EIO));
	struct stat st;
	EXPECT_NE(lstat(probe, &st), 0);
	unlink(probe);

	char templ[] = "/tmp/kanso-vfs-host-XXXXXX";
	int raw = mkstemp(templ);
	ASSERT_GE(raw, 0);
	close(raw);
	int host = _kern_open(AT_FDCWD, templ, O_RDWR, 0644);
	EXPECT_GE(host, 0);
	if (host >= 0)
		_kern_close(host);
	unlink(templ);

	// ".." collapses before the socket check, so this is a host open.
	// /users is not on this machine, and the kernel does not collapse
	// the walk, so the result is ENOENT rather than EIO.
	EXPECT_FALSE(kanso::fs::vfs_document_path("/users/../tmp"));
	errno = 0;
	int collapsed = _kern_open(AT_FDCWD, "/users/../tmp", O_RDONLY, 0);
	if (collapsed >= 0)
		_kern_close(collapsed);
	else
		EXPECT_NE(errno, EIO);

	errno = 0;
	int sand = _kern_open(AT_FDCWD, "/data/sandboxes/kanso-session-not-doc", O_RDONLY, 0);
	EXPECT_LT(sand, 0);
	EXPECT_NE(errno, EIO);

	errno = 0;
	int glued = _kern_open(AT_FDCWD, "/usersomething", O_RDONLY, 0);
	EXPECT_LT(glued, 0);
	EXPECT_NE(errno, EIO);
}

TEST(VfsSession, SocketOpenListsAndReads)
{
	FakeTree tree;
	ASSERT_TRUE(tree.Start());

	int dir = _kern_open(AT_FDCWD, "/users", O_RDONLY, 0);
	ASSERT_GE(dir, 0);
	struct stat st;
	ASSERT_EQ(_kern_read_stat(dir, nullptr, false, &st, sizeof(st)), B_OK);
	EXPECT_EQ(st.st_dev, kanso::fs::vfs_node_dev());
	EXPECT_TRUE(S_ISDIR(st.st_mode));
	EXPECT_EQ(st.st_ino, static_cast<ino_t>(1));

	char buffer[4096];
	ssize_t count = _kern_read_dir(dir, reinterpret_cast<struct dirent*>(buffer),
		sizeof(buffer), 8);
	ASSERT_GE(count, 2);
	std::vector<std::string> names = DirNames(buffer, count);
	EXPECT_NE(std::find(names.begin(), names.end(), "."), names.end());
	EXPECT_NE(std::find(names.begin(), names.end(), ".."), names.end());

	char templ[] = "/tmp/kanso-vfs-live-XXXXXX";
	int raw = mkstemp(templ);
	ASSERT_GE(raw, 0);
	close(raw);
	int host = _kern_open(AT_FDCWD, templ, O_RDWR, 0644);
	EXPECT_GE(host, 0);
	if (host >= 0)
		_kern_close(host);
	unlink(templ);

	int file = _kern_open(AT_FDCWD, "/users/note", O_RDWR | O_CREAT, 0644);
	ASSERT_GE(file, 0);
	ssize_t wrote = _kern_write(file, -1, "hi", 2);
	EXPECT_EQ(wrote, 2);
	ASSERT_EQ(_kern_seek(file, 0, SEEK_SET), 0);
	char got[4] = {};
	ssize_t read = _kern_read(file, -1, got, 2);
	EXPECT_EQ(read, 2);
	EXPECT_EQ(std::string(got, got + 2), "hi");
	struct stat note;
	EXPECT_NE(lstat("/users/note", &note), 0);

	ASSERT_EQ(_kern_rewind_dir(dir), B_OK);
	count = _kern_read_dir(dir, reinterpret_cast<struct dirent*>(buffer),
		sizeof(buffer), 8);
	ASSERT_GE(count, 3);
	names = DirNames(buffer, count);
	EXPECT_NE(std::find(names.begin(), names.end(), "note"), names.end());

	_kern_close(file);
	_kern_close(dir);
	tree.Stop();
}

// Links are FileTree rows: made, read and followed through the socket,
// never through a kernel mount.
TEST(VfsSession, SocketLinksRouteThroughTree)
{
	char templ[] = "/tmp/kanso-vfs-out-XXXXXX";
	int raw = mkstemp(templ);
	ASSERT_GE(raw, 0);
	ASSERT_EQ(write(raw, "host", 4), 4);
	close(raw);

	FakeTree tree;
	tree.Add("/users/docs", true, "");
	tree.Add("/users/docs/a.txt", false, "abc");
	ASSERT_TRUE(tree.Start());
	constexpr int kNoTraverse = 0x2000;

	ASSERT_EQ(_kern_create_symlink(AT_FDCWD, "/users/l", "docs/a.txt", 0777), B_OK);
	ASSERT_EQ(_kern_create_symlink(AT_FDCWD, "/users/d", "/users/docs", 0777), B_OK);
	ASSERT_EQ(_kern_create_symlink(AT_FDCWD, "/users/out", templ, 0777), B_OK);
	ASSERT_EQ(_kern_create_symlink(AT_FDCWD, "/users/loop", "loop", 0777), B_OK);
	EXPECT_NE(_kern_create_symlink(AT_FDCWD, "/users/l", "again", 0777), B_OK);
	EXPECT_NE(_kern_create_symlink(AT_FDCWD, "/users/bad", "a\nb", 0777), B_OK);
	EXPECT_FALSE(tree.Has("/users/bad"));

	char target[64] = {};
	size_t size = sizeof(target);
	ASSERT_EQ(_kern_read_link(AT_FDCWD, "/users/l", target, &size), B_OK);
	EXPECT_EQ(std::string(target, size), "docs/a.txt");

	struct stat st;
	ASSERT_EQ(_kern_read_stat(AT_FDCWD, "/users/l", false, &st, sizeof(st)), B_OK);
	EXPECT_TRUE(S_ISLNK(st.st_mode));
	EXPECT_EQ(st.st_size, 10);
	ASSERT_EQ(_kern_read_stat(AT_FDCWD, "/users/l", true, &st, sizeof(st)), B_OK);
	EXPECT_TRUE(S_ISREG(st.st_mode));
	EXPECT_EQ(st.st_size, 3);

	char got[8] = {};
	int file = _kern_open(AT_FDCWD, "/users/l", O_RDONLY, 0);
	ASSERT_GE(file, 0);
	EXPECT_EQ(_kern_read(file, -1, got, 3), 3);
	EXPECT_EQ(std::string(got, 3), "abc");
	_kern_close(file);

	file = _kern_open(AT_FDCWD, "/users/d/a.txt", O_RDONLY, 0);
	ASSERT_GE(file, 0);
	EXPECT_EQ(_kern_read(file, -1, got, 3), 3);
	EXPECT_EQ(std::string(got, 3), "abc");
	_kern_close(file);

	int link = _kern_open(AT_FDCWD, "/users/l", O_RDONLY | kNoTraverse, 0);
	ASSERT_GE(link, 0);
	ASSERT_EQ(_kern_read_stat(link, nullptr, false, &st, sizeof(st)), B_OK);
	EXPECT_TRUE(S_ISLNK(st.st_mode));
	size = sizeof(target);
	ASSERT_EQ(_kern_read_link(link, nullptr, target, &size), B_OK);
	EXPECT_EQ(std::string(target, size), "docs/a.txt");
	_kern_close(link);

	file = _kern_open(AT_FDCWD, "/users/out", O_RDONLY, 0);
	ASSERT_GE(file, 0);
	EXPECT_EQ(_kern_read(file, -1, got, 4), 4);
	EXPECT_EQ(std::string(got, 4), "host");
	ASSERT_EQ(_kern_read_stat(file, nullptr, false, &st, sizeof(st)), B_OK);
	EXPECT_NE(st.st_dev, kanso::fs::vfs_node_dev());
	_kern_close(file);

	EXPECT_EQ(_kern_open(AT_FDCWD, "/users/loop", O_RDONLY, 0), B_LINK_LIMIT);

	file = _kern_open(AT_FDCWD, "/users/d/new.txt", O_RDWR | O_CREAT, 0644);
	ASSERT_GE(file, 0);
	_kern_close(file);
	EXPECT_TRUE(tree.Has("/users/docs/new.txt"));
	EXPECT_FALSE(tree.Has("/users/d/new.txt"));

	int dir = _kern_open(AT_FDCWD, "/users", O_RDONLY, 0);
	ASSERT_GE(dir, 0);
	char buffer[4096];
	ssize_t count = _kern_read_dir(dir, reinterpret_cast<struct dirent*>(buffer),
		sizeof(buffer), 16);
	std::vector<std::string> names = DirNames(buffer, count);
	EXPECT_NE(std::find(names.begin(), names.end(), "l"), names.end());
	EXPECT_NE(std::find(names.begin(), names.end(), "out"), names.end());
	_kern_close(dir);

	tree.Stop();
	unlink(templ);
}

// libkanso keeps read-only answers while FileTree's change counter stands
// still: a repeat, found or not, is not asked again; a counter move or a
// change this process makes sends it to the server again.
TEST(VfsSession, AnswersKeptUntilTheTreeChanges)
{
	char genPath[] = "/tmp/kanso-ftgen-XXXXXX";
	int gen = mkstemp(genPath);
	ASSERT_GE(gen, 0);
	ASSERT_EQ(ftruncate(gen, 4096), 0);
	setenv("KANSO_FTGEN", genPath, 1);

	FakeTree tree;
	tree.Add("/users/kept", false, "body");
	ASSERT_TRUE(tree.Start());
	struct stat st;

	int before = tree.served;
	ASSERT_EQ(_kern_read_stat(AT_FDCWD, "/users/kept", true, &st, sizeof(st)), B_OK);
	int first = tree.served - before;
	EXPECT_GT(first, 0);
	before = tree.served;
	ASSERT_EQ(_kern_read_stat(AT_FDCWD, "/users/kept", true, &st, sizeof(st)), B_OK);
	EXPECT_EQ(tree.served - before, 0) << "a repeat went to the server";
	EXPECT_EQ(st.st_size, 4);

	before = tree.served;
	EXPECT_NE(_kern_read_stat(AT_FDCWD, "/users/none", true, &st, sizeof(st)), B_OK);
	EXPECT_GT(tree.served - before, 0);
	before = tree.served;
	EXPECT_NE(_kern_read_stat(AT_FDCWD, "/users/none", true, &st, sizeof(st)), B_OK);
	EXPECT_EQ(tree.served - before, 0) << "a repeated miss went to the server";

	// The kernel view changed something: slot 1 moves.
	uint64_t moved = 1;
	ASSERT_EQ(pwrite(gen, &moved, sizeof(moved), 8), static_cast<ssize_t>(sizeof(moved)));
	before = tree.served;
	ASSERT_EQ(_kern_read_stat(AT_FDCWD, "/users/kept", true, &st, sizeof(st)), B_OK);
	EXPECT_EQ(tree.served - before, first) << "a counter move did not reach the server";

	// A change this process makes drops what it kept, counter or not.
	int made = _kern_open(AT_FDCWD, "/users/none", O_RDWR | O_CREAT, 0644);
	ASSERT_GE(made, 0);
	_kern_close(made);
	EXPECT_EQ(_kern_read_stat(AT_FDCWD, "/users/none", true, &st, sizeof(st)), B_OK);
	EXPECT_TRUE(S_ISREG(st.st_mode));

	tree.Stop();
	unsetenv("KANSO_FTGEN");
	close(gen);
	unlink(genPath);
}

TEST(VfsSession, AppListIsOneKeptAnswer)
{
	char genPath[] = "/tmp/kanso-ftgen-XXXXXX";
	int gen = mkstemp(genPath);
	ASSERT_GE(gen, 0);
	ASSERT_EQ(ftruncate(gen, 4096), 0);
	setenv("KANSO_FTGEN", genPath, 1);

	FakeTree tree;
	const std::string icon("ncif\t\n\0\xff", 8);
	tree.apps = "Productivity\tStyledEdit\t/usr/bin/StyledEdit\tapplication/x-vnd.Kanso-StyledEdit\t"
		+ std::to_string(icon.size()) + "\n" + icon
		+ "Preferences\tTime zone\t/usr/bin/Time\t\t0\n";
	ASSERT_TRUE(tree.Start());

	std::vector<kanso::fs::AppListEntry> entries;
	ASSERT_EQ(kanso::fs::app_list(&entries), B_OK);
	ASSERT_EQ(entries.size(), 2u);
	EXPECT_EQ(entries[0].section, "Productivity");
	EXPECT_EQ(entries[0].name, "StyledEdit");
	EXPECT_EQ(entries[0].path, "/usr/bin/StyledEdit");
	EXPECT_EQ(entries[0].signature, "application/x-vnd.Kanso-StyledEdit");
	EXPECT_EQ(std::string(entries[0].icon.begin(), entries[0].icon.end()), icon);
	EXPECT_EQ(entries[1].name, "Time zone");
	EXPECT_TRUE(entries[1].signature.empty());
	EXPECT_TRUE(entries[1].icon.empty());

	int before = tree.served;
	ASSERT_EQ(kanso::fs::app_list(&entries), B_OK);
	EXPECT_EQ(tree.served - before, 0) << "a repeat went to the server";
	EXPECT_EQ(entries.size(), 2u);

	// A body cut short is an error, with no entries.
	tree.apps = "Productivity\tBroken\t/usr/bin/x\t\t99\nshort";
	uint64_t moved = 1;
	ASSERT_EQ(pwrite(gen, &moved, sizeof(moved), 0), static_cast<ssize_t>(sizeof(moved)));
	EXPECT_NE(kanso::fs::app_list(&entries), B_OK);
	EXPECT_TRUE(entries.empty());

	tree.Stop();
	unsetenv("KANSO_FTGEN");
	close(gen);
	unlink(genPath);
}

TEST(VfsSession, DocumentQueryMergesSimpleHits)
{
	char tmpl[] = "/tmp/kanso-qmerge-XXXXXX";
	ASSERT_NE(mkdtemp(tmpl), nullptr);
	std::string root = tmpl;
	struct EnvHold {
		std::string old;
		bool had;
		EnvHold()
		{
			const char* value = getenv("KANSO_SESSION_FILE");
			had = value != nullptr;
			if (had)
				old = value;
			unsetenv("KANSO_SESSION_FILE");
			kanso::TestingReloadSessionUser();
		}
		~EnvHold()
		{
			if (had)
				setenv("KANSO_SESSION_FILE", old.c_str(), 1);
			else
				unsetenv("KANSO_SESSION_FILE");
			kanso::TestingReloadSessionUser();
		}
	} env;
	struct ScanHold {
		explicit ScanHold(const char* path)
		{
			kanso::fs::set_query_scan_root(path);
		}
		~ScanHold()
		{
			kanso::fs::set_query_scan_root(nullptr);
		}
	} scan(root.c_str());

	std::string hostPath = root + "/local.txt";
	int raw = _kern_open(AT_FDCWD, hostPath.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644);
	ASSERT_GT(raw, 0);
	const char* type = "text/plain";
	ASSERT_EQ(fs_write_attr(raw, "BEOS:TYPE", B_STRING_TYPE, 0, type, strlen(type)),
		static_cast<ssize_t>(strlen(type)));
	ASSERT_EQ(_kern_close(raw), B_OK);

	struct stat st;
	ASSERT_EQ(stat(root.c_str(), &st), 0);
	dev_t device = st.st_dev;
	const char* simple = "BEOS:TYPE==\"text/plain\"";

	auto names_of = [&](const char* predicate) {
		std::vector<std::string> names;
		int fd = _kern_open_query(device, predicate, strlen(predicate), 0, -1, 0);
		EXPECT_GT(fd, 0) << predicate;
		if (fd <= 0)
			return names;
		for (;;) {
			char storage[512];
			auto* entry = reinterpret_cast<struct dirent*>(storage);
			ssize_t n = _kern_read_dir(fd, entry, sizeof(storage), 1);
			if (n <= 0)
				break;
			names.emplace_back(entry->d_name);
			if (std::string(entry->d_name) == "my note.txt") {
				EXPECT_EQ(entry->d_dev, kanso::fs::vfs_node_dev());
				EXPECT_EQ(entry->d_pdev, kanso::fs::vfs_node_dev());
				EXPECT_EQ(entry->d_ino, static_cast<ino_t>(9));
				EXPECT_EQ(entry->d_pino, static_cast<ino_t>(3));
				std::string parent;
				EXPECT_EQ(kanso::fs::resolve_node(entry->d_pdev, entry->d_pino, parent),
					B_OK);
				EXPECT_EQ(parent, "/users/user/Desktop");
			}
		}
		EXPECT_EQ(_kern_close(fd), B_OK);
		return names;
	};

	FakeTree tree;
	ASSERT_TRUE(tree.Start());
	auto closed = names_of(simple);
	ASSERT_EQ(closed.size(), 1u);
	EXPECT_EQ(closed[0], "local.txt");

	std::string session = root + "/session-user";
	FILE* file = fopen(session.c_str(), "w");
	ASSERT_NE(file, nullptr);
	fputs("user", file);
	fclose(file);
	setenv("KANSO_SESSION_FILE", session.c_str(), 1);
	kanso::TestingReloadSessionUser();

	auto merged = names_of(simple);
	ASSERT_EQ(merged.size(), 2u);
	EXPECT_EQ(merged[0], "local.txt");
	EXPECT_EQ(merged[1], "my note.txt");

	int again = _kern_open_query(device, simple, strlen(simple), 0, -1, 0);
	ASSERT_GT(again, 0);
	int seen = 0;
	for (int pass = 0; pass < 2; pass++) {
		seen = 0;
		for (;;) {
			char storage[512];
			auto* entry = reinterpret_cast<struct dirent*>(storage);
			ssize_t n = _kern_read_dir(again, entry, sizeof(storage), 1);
			if (n <= 0)
				break;
			seen++;
		}
		EXPECT_EQ(seen, 2);
		if (pass == 0) {
			ASSERT_EQ(_kern_rewind_dir(again), B_OK);
		}
	}
	EXPECT_EQ(_kern_close(again), B_OK);

	int on253 = _kern_open_query(kanso::fs::vfs_node_dev(), simple, strlen(simple),
		0, -1, 0);
	ASSERT_GT(on253, 0);
	std::vector<std::string> only;
	for (;;) {
		char storage[512];
		auto* entry = reinterpret_cast<struct dirent*>(storage);
		ssize_t n = _kern_read_dir(on253, entry, sizeof(storage), 1);
		if (n <= 0)
			break;
		only.emplace_back(entry->d_name);
	}
	EXPECT_EQ(_kern_close(on253), B_OK);
	ASSERT_EQ(only.size(), 1u);
	EXPECT_EQ(only[0], "my note.txt");

	auto compound = names_of("(BEOS:TYPE==\"text/plain\")&&(BEOS:TYPE==\"text/plain\")");
	ASSERT_EQ(compound.size(), 1u);
	EXPECT_EQ(compound[0], "local.txt");

	tree.Stop();
	auto down = names_of(simple);
	ASSERT_EQ(down.size(), 1u);
	EXPECT_EQ(down[0], "local.txt");

	unlink(hostPath.c_str());
	unlink(session.c_str());
	rmdir(root.c_str());
}
