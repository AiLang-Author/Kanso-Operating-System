// Client for the \0kanso/filetree socket. The rules are in vfs_session.h.
//
//   - each thread keeps one connection open (gKept) and reuses it; a stale
//     socket triggers one re-dial. The server loops with a short poll, so
//     bursts share one accept.
//   - buffered reads (4 KB recv buffer per exchange).
//   - gCacheMutex held only around cache lookup/store, never across the wire.
//   - SETATTR/DELATTR clears only that node's cached entries.
//   - gRpc held only for multi-step write sequences.
#include "fs/vfs_session.h"

#include "fs/app_list.h"
#include "fs/node_monitor.h"
#include "fs/path_cache.h"
#include "fs/posix_status.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <limits.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <cstdlib>
#include <mutex>
#include <unordered_map>
#include <utility>

#include <NodeMonitor.h>
#include <StorageDefs.h>

namespace kanso {
namespace fs {

namespace {

// Serialises multi-step write operations (rename, write_attr, etc.) so
// that two threads cannot read-modify-write the same node concurrently.
// Not held for pure reads or single-shot writes.
std::mutex gRpc;

// Protects gAnswers and gAnswersAt. Held briefly — never across the wire.
std::mutex gCacheMutex;

struct Socket {
	int fd = -1;

	Socket() = default;
	Socket(const Socket&) = delete;
	Socket& operator=(const Socket&) = delete;

	Socket(Socket&& other) noexcept
		: fd(other.fd)
	{
		other.fd = -1;
	}

	Socket& operator=(Socket&& other) noexcept
	{
		if (this != &other) {
			if (fd >= 0)
				::close(fd);
			fd = other.fd;
			other.fd = -1;
		}
		return *this;
	}

	~Socket()
	{
		if (fd >= 0)
			::close(fd);
	}
};

enum class Body {
	None,
	Bytes,
	Lines
};

struct Reply {
	int err = 0;
	bool answered = false;
	std::string line;
	std::vector<std::string> lines;
	std::vector<char> bytes;
};

struct NodeInfo {
	bool is_dir = false;
	bool is_link = false;
	int64_t size = 0;
	int64_t parent = 0;
	int64_t modified = 0;
	int64_t created = 0;
};

struct Listed {
	bool is_dir = false;
	int64_t id = 0;
	std::string name;
};

constexpr int kVfsLinkHops = 40;
constexpr size_t kVfsLinkMax = 4095;

// ---- recv buffer -------------------------------------------------------
// One per exchange_wire call. The server sends at most a few KB per
// request, so a 4 KB buffer collapses thousands of one-byte recvs into
// a handful of reads.

struct ReadBuf {
	char data[4096];
	size_t pos = 0;
	size_t len = 0;
};

// Per-thread kept connection to the FileTree server.
struct ThreadSocket {
	int fd = -1;
	~ThreadSocket() { if (fd >= 0) ::close(fd); }
};

static thread_local ThreadSocket gKept;

static void
keep_fd(int fd)
{
	if (gKept.fd >= 0 && gKept.fd != fd)
		::close(gKept.fd);
	gKept.fd = fd;
}

static int
take_fd()
{
	int fd = gKept.fd;
	gKept.fd = -1;
	return fd;
}

// ---- helpers -----------------------------------------------------------

static int
fail_fd(int err)
{
	errno = err;
	return posix_status(err);
}

static status_t
fail_status(int err)
{
	errno = err;
	return posix_status(err);
}

static bool
plain_name(const std::string& name)
{
	if (name.empty() || name.size() >= B_FILE_NAME_LENGTH)
		return false;
	return name.find('\n') == std::string::npos
		&& name.find('\r') == std::string::npos;
}

static bool
attr_name_ok(const char* name)
{
	if (name == nullptr || name[0] == '\0') {
		errno = EINVAL;
		return false;
	}
	if (strlen(name) >= B_FILE_NAME_LENGTH) {
		errno = ENAMETOOLONG;
		return false;
	}
	if (strchr(name, '\n') != nullptr || strchr(name, '\r') != nullptr) {
		errno = EINVAL;
		return false;
	}
	return true;
}

static std::string
leaf_of(const std::string& path)
{
	std::string::size_type pos = path.find_last_of('/');
	if (pos == std::string::npos)
		return path;
	return path.substr(pos + 1);
}

static bool
take_word(const std::string& line, size_t* at, std::string* word)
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

static bool
take_i64(const std::string& line, size_t* at, int64_t* out)
{
	std::string word;
	if (!take_word(line, at, &word))
		return false;
	errno = 0;
	char* end = nullptr;
	long long value = strtoll(word.c_str(), &end, 10);
	if (end == word.c_str() || *end != '\0' || errno != 0)
		return false;
	*out = static_cast<int64_t>(value);
	return true;
}

static std::string
rest_at(const std::string& line, size_t at)
{
	while (at < line.size() && line[at] == ' ')
		++at;
	return line.substr(at);
}

static bool
last_number(const std::string& line, int64_t* out)
{
	size_t at = 0;
	bool any = false;
	int64_t value = 0;
	while (at < line.size()) {
		size_t saved = at;
		int64_t number = 0;
		if (take_i64(line, &at, &number)) {
			value = number;
			any = true;
			continue;
		}
		at = saved;
		std::string word;
		if (!take_word(line, &at, &word))
			break;
	}
	if (!any)
		return false;
	*out = value;
	return true;
}

static int
errno_of_err_line(const std::string& line, int plain)
{
	if (line == "ERR")
		return plain;
	if (line.compare(0, 4, "ERR ") == 0) {
		if (line.find("permission") != std::string::npos)
			return EPERM;
		if (line.find("missing") != std::string::npos)
			return ENOENT;
		return EIO;
	}
	return plain;
}

// ---- wire I/O ----------------------------------------------------------

static bool
write_all(int fd, const void* data, size_t size)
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

static bool
read_exact(int fd, ReadBuf* buf, void* data, size_t size)
{
	char* bytes = static_cast<char*>(data);
	size_t done = 0;
	while (done < size) {
		if (buf->pos < buf->len) {
			size_t avail = buf->len - buf->pos;
			size_t chunk = avail < (size - done) ? avail : (size - done);
			memcpy(bytes + done, buf->data + buf->pos, chunk);
			buf->pos += chunk;
			done += chunk;
			continue;
		}
		size_t remaining = size - done;
		if (remaining >= sizeof(buf->data)) {
			ssize_t n = ::recv(fd, bytes + done, remaining, 0);
			if (n < 0) {
				if (errno == EINTR)
					continue;
				return false;
			}
			if (n == 0)
				return false;
			done += static_cast<size_t>(n);
		} else {
			ssize_t n = ::recv(fd, buf->data, sizeof(buf->data), 0);
			if (n < 0) {
				if (errno == EINTR)
					continue;
				return false;
			}
			if (n == 0)
				return false;
			buf->pos = 0;
			buf->len = static_cast<size_t>(n);
		}
	}
	return true;
}

static bool
read_line(int fd, ReadBuf* buf, std::string* line)
{
	line->clear();
	while (line->size() < 8192) {
		if (buf->pos < buf->len) {
			char ch = buf->data[buf->pos++];
			if (ch == '\n') {
				if (!line->empty() && line->back() == '\r')
					line->pop_back();
				return true;
			}
			line->push_back(ch);
			continue;
		}
		ssize_t n = ::recv(fd, buf->data, sizeof(buf->data), 0);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		if (n == 0)
			return false;
		buf->pos = 0;
		buf->len = static_cast<size_t>(n);
	}
	return false;
}

// ---- connect -----------------------------------------------------------

static Socket
dial()
{
	Socket socket;
	socket.fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (socket.fd < 0)
		return socket;
	struct timeval tv;
	tv.tv_sec = 5;
	tv.tv_usec = 0;
	setsockopt(socket.fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(socket.fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	addr.sun_path[0] = '\0';
	memcpy(addr.sun_path + 1, "kanso/filetree", 14);
	socklen_t len = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + 1 + 14);
	if (connect(socket.fd, reinterpret_cast<struct sockaddr*>(&addr), len) != 0) {
		::close(socket.fd);
		socket.fd = -1;
	}
	return socket;
}

// ---- wire exchange (no lock held) --------------------------------------

// Returns true when the exchange completed (even if the server said ERR).
// Returns false only on a network-level failure (broken socket).
static bool
do_exchange(int fd, const std::string& request, const void* payload,
	size_t payloadLen, Body body, int plain, Reply* out)
{
	ReadBuf rbuf;
	rbuf.pos = 0;
	rbuf.len = 0;

	std::string line = request;
	line.push_back('\n');
	if (!write_all(fd, line.data(), line.size()))
		return false;
	if (payloadLen > 0 && payload != nullptr) {
		if (!write_all(fd, payload, payloadLen))
			return false;
	}
	if (!read_line(fd, &rbuf, &out->line))
		return false;
	if (out->line == "ERR" || out->line.compare(0, 4, "ERR ") == 0) {
		out->err = errno_of_err_line(out->line, plain);
		out->answered = true;
		return true;
	}
	if (body == Body::Bytes) {
		int64_t count = 0;
		if (!last_number(out->line, &count) || count < 0 || count > kVfsIoCap) {
			out->err = EIO;
			return true;
		}
		out->bytes.resize(static_cast<size_t>(count));
		if (count > 0
			&& !read_exact(fd, &rbuf, out->bytes.data(), static_cast<size_t>(count)))
			return false;
		out->answered = true;
		return true;
	}
	if (body == Body::Lines) {
		std::string current = out->line;
		while (current != "END") {
			out->lines.push_back(current);
			if (out->lines.size() > 4096) {
				out->err = EIO;
				return true;
			}
			if (!read_line(fd, &rbuf, &current))
				return false;
			if (current == "ERR" || current.compare(0, 4, "ERR ") == 0) {
				out->err = errno_of_err_line(current, plain);
				out->answered = true;
				return true;
			}
		}
		out->answered = true;
		return true;
	}
	out->answered = true;
	return true;
}

static int
exchange_wire(const std::string& request, const void* payload, size_t payloadLen,
	Body body, int plain, Reply* out)
{
	int fd = take_fd();
	bool reused = fd >= 0;
	if (fd < 0) {
		Socket s = dial();
		fd = s.fd;
		s.fd = -1;
	}
	if (fd < 0) {
		out->err = EIO;
		return EIO;
	}

	if (do_exchange(fd, request, payload, payloadLen, body, plain, out)) {
		keep_fd(fd);
		return out->err;
	}

	::close(fd);
	if (!reused) {
		out->err = EIO;
		return EIO;
	}

	*out = Reply{};
	Socket s = dial();
	fd = s.fd;
	s.fd = -1;
	if (fd < 0) {
		out->err = EIO;
		return EIO;
	}

	if (do_exchange(fd, request, payload, payloadLen, body, plain, out)) {
		keep_fd(fd);
		return out->err;
	}

	::close(fd);
	out->err = EIO;
	return EIO;
}

// ---- generation counter ------------------------------------------------
// FileTree's change counter (init/FileTreeNotice.ailang, FtG): one page,
// u64 slot 0 for the socket server, slot 1 for the kernel view. Each
// server bumps its slot before it replies to a request that may change
// the tree. KANSO_FTGEN names another page, for tests.

struct Generation {
	uint64_t socket = 0;
	uint64_t view = 0;

	bool operator==(const Generation& other) const
	{
		return socket == other.socket && view == other.view;
	}
};

static const uint64_t* gGenPage = nullptr;
static std::string gGenPath;

static std::string
generation_path()
{
	const char* path = getenv("KANSO_FTGEN");
	if (path == nullptr || path[0] == '\0')
		return "/run/kanso/filetree.gen";
	return path;
}

// Caller holds gCacheMutex. false when the page cannot be read.
static bool
read_generation(Generation* out)
{
	std::string path = generation_path();
	if (gGenPage != nullptr && path != gGenPath) {
		munmap(const_cast<uint64_t*>(gGenPage), 4096);
		gGenPage = nullptr;
	}
	if (gGenPage == nullptr) {
		int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
		if (fd < 0)
			return false;
		void* page = mmap(nullptr, 4096, PROT_READ, MAP_SHARED, fd, 0);
		::close(fd);
		if (page == MAP_FAILED)
			return false;
		gGenPage = static_cast<const uint64_t*>(page);
		gGenPath = path;
	}
	out->socket = __atomic_load_n(&gGenPage[0], __ATOMIC_ACQUIRE);
	out->view = __atomic_load_n(&gGenPage[1], __ATOMIC_ACQUIRE);
	return true;
}

// ---- answer cache ------------------------------------------------------

static bool
keeps_answer(const std::string& request)
{
	if (request == "APPS")
		return true;
	static const char* const kVerbs[] = {"RESOLVE ", "WALK ", "STAT ", "STATATTR ",
		"READLINK ", "GETATTR ", "LIST ", "LISTATTR "};
	for (const char* verb : kVerbs) {
		if (request.compare(0, strlen(verb), verb) == 0)
			return true;
	}
	return false;
}

static bool
reads_only(const std::string& request)
{
	return request.compare(0, 5, "READ ") == 0 || request.compare(0, 6, "QUERY ") == 0;
}

constexpr size_t kAnswerLimit = 65536;
constexpr size_t kAnswerBytesLimit = 256 * 1024;

static std::unordered_map<std::string, Reply> gAnswers;
static Generation gAnswersAt;

// Extract the first numeric id from a request ("VERB id ...").
static int64_t
extract_first_id(const std::string& request)
{
	size_t at = 0;
	std::string word;
	if (!take_word(request, &at, &word))
		return -1;
	int64_t id = 0;
	if (!take_i64(request, &at, &id))
		return -1;
	return id;
}

// Caller holds gCacheMutex. For SETATTR and DELATTR, only the changed
// node's STAT, STATATTR, GETATTR and LISTATTR entries are dropped.
// Every other write verb clears the whole cache.
static void
invalidate_for_write(const std::string& request)
{
	bool attr_verb = request.compare(0, 8, "SETATTR ") == 0
		|| request.compare(0, 8, "DELATTR ") == 0;
	if (!attr_verb) {
		gAnswers.clear();
		return;
	}
	int64_t id = extract_first_id(request);
	if (id <= 0) {
		gAnswers.clear();
		return;
	}
	std::string id_str = std::to_string(id);
	static const char* const kNodeVerbs[] = {
		"STAT ", "STATATTR ", "GETATTR ", "LISTATTR "
	};
	auto it = gAnswers.begin();
	while (it != gAnswers.end()) {
		const std::string& key = it->first;
		bool erase = false;
		for (const char* verb : kNodeVerbs) {
			size_t vlen = strlen(verb);
			if (key.size() >= vlen + id_str.size()
				&& key.compare(0, vlen, verb) == 0
				&& key.compare(vlen, id_str.size(), id_str) == 0
				&& (vlen + id_str.size() == key.size()
					|| key[vlen + id_str.size()] == ' ')) {
				erase = true;
				break;
			}
		}
		if (erase)
			it = gAnswers.erase(it);
		else
			++it;
	}
}

// The main cache-aware exchange. No mutex is required from the caller.
// gCacheMutex is taken briefly for the cache check and store.
// exchange_wire runs with no lock held.
static int
exchange(const std::string& request, const void* payload, size_t payloadLen,
	Body body, int plain, Reply* out)
{
	bool keep = payloadLen == 0 && keeps_answer(request);

	if (!keep) {
		if (!reads_only(request)) {
			std::lock_guard<std::mutex> cache(gCacheMutex);
			invalidate_for_write(request);
		}
		int err = exchange_wire(request, payload, payloadLen, body, plain, out);
		if (!reads_only(request)) {
			std::lock_guard<std::mutex> cache(gCacheMutex);
			Generation now;
			if (read_generation(&now))
				gAnswersAt = now;
		}
		return err;
	}

	// Keepable read-only request: check the cache first.
	{
		std::lock_guard<std::mutex> cache(gCacheMutex);
		Generation now;
		if (read_generation(&now)) {
			if (!(now == gAnswersAt)) {
				gAnswers.clear();
				gAnswersAt = now;
			}
			auto kept = gAnswers.find(request);
			if (kept != gAnswers.end()) {
				*out = kept->second;
				return out->err;
			}
		}
	}

	int err = exchange_wire(request, payload, payloadLen, body, plain, out);

	if (out->answered && out->bytes.size() <= kAnswerBytesLimit) {
		std::lock_guard<std::mutex> cache(gCacheMutex);
		Generation now;
		if (read_generation(&now)) {
			if (!(now == gAnswersAt)) {
				gAnswers.clear();
				gAnswersAt = now;
			}
			if (gAnswers.size() >= kAnswerLimit)
				gAnswers.clear();
			gAnswers.emplace(request, *out);
		}
	}
	return err;
}

// ---- parsing helpers used by the operations ----------------------------

static bool
parse_id(const std::string& line, int64_t* id)
{
	size_t at = 0;
	std::string word;
	if (!take_word(line, &at, &word) || word != "ID")
		return false;
	return take_i64(line, &at, id) && *id >= 0;
}

// ---- single-request operations (no caller lock needed) -----------------

static int
resolve_op(const std::string& path, int64_t* id)
{
	Reply reply;
	int err = exchange("RESOLVE " + path, nullptr, 0, Body::None, EIO, &reply);
	if (err != 0)
		return err;
	if (!parse_id(reply.line, id))
		return EIO;
	return 0;
}

static int
stat_op(int64_t id, NodeInfo* info)
{
	Reply reply;
	int err = exchange("STAT " + std::to_string(id), nullptr, 0, Body::None, EIO, &reply);
	if (err != 0)
		return err;
	size_t at = 0;
	std::string word;
	if (!take_word(reply.line, &at, &word) || word != "STAT")
		return EIO;
	if (!take_word(reply.line, &at, &word))
		return EIO;
	info->is_dir = word == "dir";
	info->is_link = word == "link";
	if (!info->is_dir && !info->is_link && word != "file")
		return EIO;
	if (!take_i64(reply.line, &at, &info->size) || !take_i64(reply.line, &at, &info->parent))
		return EIO;
	if (info->size < 0)
		return EIO;
	int64_t modified = 0;
	int64_t created = 0;
	if (take_i64(reply.line, &at, &modified)) {
		if (!take_i64(reply.line, &at, &created))
			return EIO;
	}
	if (modified < 0 || created < 0)
		return EIO;
	info->modified = modified;
	info->created = created;
	return 0;
}

static int
set_mtime_op(int64_t id, int64_t seconds)
{
	Reply reply;
	std::string request = "SETTIME " + std::to_string(id) + " "
		+ std::to_string(seconds);
	return exchange(request, nullptr, 0, Body::None, EIO, &reply);
}

static int
create_op(int64_t parent, const std::string& name, int64_t* id)
{
	Reply reply;
	std::string request = "CREATE " + std::to_string(parent) + " 0 " + name;
	int err = exchange(request, nullptr, 0, Body::None, EIO, &reply);
	if (err != 0)
		return err;
	if (!parse_id(reply.line, id))
		return EIO;
	return 0;
}

static int
mkdir_op(int64_t parent, const std::string& name, int64_t* id)
{
	Reply reply;
	std::string request = "MKDIR " + std::to_string(parent) + " " + name;
	int err = exchange(request, nullptr, 0, Body::None, EIO, &reply);
	if (err != 0)
		return err;
	if (!parse_id(reply.line, id))
		return EIO;
	return 0;
}

static int
write_op(int64_t id, const void* data, int64_t size)
{
	if (size < 0 || size > kVfsIoCap)
		return EFBIG;
	Reply reply;
	std::string request = "WRITE " + std::to_string(id) + " " + std::to_string(size);
	int err = exchange(request, size > 0 ? data : nullptr,
		size > 0 ? static_cast<size_t>(size) : 0, Body::None, EIO, &reply);
	if (err != 0)
		return err;
	if (reply.line != "OK")
		return EIO;
	return 0;
}

static int
read_op(int64_t id, int64_t offset, int64_t len, std::vector<char>* out)
{
	if (offset < 0 || len < 0 || offset > kVfsIoCap || len > kVfsIoCap
		|| offset + len > kVfsIoCap) {
		return EFBIG;
	}
	Reply reply;
	std::string request = "READ " + std::to_string(id) + " " + std::to_string(offset)
		+ " " + std::to_string(len);
	int err = exchange(request, nullptr, 0, Body::Bytes, EIO, &reply);
	if (err != 0)
		return err;
	if (reply.line.compare(0, 5, "DATA ") != 0)
		return EIO;
	*out = std::move(reply.bytes);
	return 0;
}

static int
delete_op(int64_t id)
{
	Reply reply;
	int err = exchange("DELETE " + std::to_string(id), nullptr, 0, Body::None, EIO, &reply);
	if (err != 0)
		return err;
	if (reply.line != "OK")
		return EIO;
	return 0;
}

static int
move_op(int64_t id, int64_t parent, const std::string& name)
{
	Reply reply;
	std::string request = "RENAME " + std::to_string(id) + " " + std::to_string(parent)
		+ " " + name;
	int err = exchange(request, nullptr, 0, Body::None, EIO, &reply);
	if (err != 0)
		return err;
	if (reply.line != "OK")
		return EIO;
	return 0;
}

// ---- hex decode for LISTFULL attribute data ----------------------------

static int
hex_nibble(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static bool
hex_decode(const std::string& hex, std::vector<char>* out)
{
	if (hex.size() % 2 != 0) {
		out->clear();
		return false;
	}
	out->resize(hex.size() / 2);
	for (size_t i = 0; i < hex.size(); i += 2) {
		int hi = hex_nibble(hex[i]);
		int lo = hex_nibble(hex[i + 1]);
		if (hi < 0 || lo < 0) {
			out->clear();
			return false;
		}
		(*out)[i / 2] = static_cast<char>((hi << 4) | lo);
	}
	return true;
}

// ---- LISTFULL: batch directory listing with stat + attributes ----------
// Sends one request and pre-populates gAnswers so subsequent per-file
// STAT, WALK, STATATTR, GETATTR, LISTATTR, and LIST calls are cache hits.

static int
listfull_op(int64_t dir_id, std::vector<Listed>* out)
{
	int fd = take_fd();
	bool reused = fd >= 0;
	if (fd < 0) {
		Socket s = dial();
		fd = s.fd;
		s.fd = -1;
	}
	if (fd < 0)
		return EIO;

	ReadBuf rbuf;
	rbuf.pos = 0;
	rbuf.len = 0;
	std::string request = "LISTFULL " + std::to_string(dir_id) + "\n";
	if (!write_all(fd, request.data(), request.size())) {
		::close(fd);
		if (!reused)
			return EIO;
		Socket s = dial();
		fd = s.fd;
		s.fd = -1;
		if (fd < 0)
			return EIO;
		rbuf.pos = 0;
		rbuf.len = 0;
		if (!write_all(fd, request.data(), request.size())) {
			::close(fd);
			return EIO;
		}
	}

	std::string line;
	if (!read_line(fd, &rbuf, &line)) {
		::close(fd);
		return EIO;
	}
	if (line == "ERR" || line.compare(0, 4, "ERR ") == 0) {
		keep_fd(fd);
		return ENOTSUP;
	}

	struct AttrEntry {
		std::string name;
		int64_t type_code = 0;
		int64_t data_len = 0;
		std::vector<char> data;
	};
	struct ChildEntry {
		int64_t id = 0;
		std::string kind;
		bool is_dir = false;
		int64_t size = 0;
		int64_t parent = 0;
		int64_t modified = 0;
		int64_t created = 0;
		std::string name;
		std::vector<AttrEntry> attrs;
	};

	std::vector<ChildEntry> children;
	ChildEntry* cur = nullptr;

	while (true) {
		if (!read_line(fd, &rbuf, &line)) {
			::close(fd);
			return EIO;
		}
		if (line == "END")
			break;

		if (line.compare(0, 4, "ENT ") == 0) {
			if (children.size() >= 8192)
				break;
			children.emplace_back();
			cur = &children.back();
			size_t at = 0;
			std::string word;
			take_word(line, &at, &word); // ENT
			take_word(line, &at, &word); // kind
			cur->kind = word;
			cur->is_dir = (word == "dir");
			take_i64(line, &at, &cur->id);
			take_i64(line, &at, &cur->size);
			take_i64(line, &at, &cur->parent);
			take_i64(line, &at, &cur->modified);
			take_i64(line, &at, &cur->created);
			cur->name = rest_at(line, at);
		} else if (line.compare(0, 5, "ATTR ") == 0 && cur != nullptr) {
			AttrEntry ae;
			size_t at = 0;
			std::string word;
			take_word(line, &at, &word); // ATTR
			take_i64(line, &at, &ae.type_code);
			take_i64(line, &at, &ae.data_len);
			ae.name = rest_at(line, at);

			std::string hexline;
			if (!read_line(fd, &rbuf, &hexline)) {
				::close(fd);
				return EIO;
			}
			if (!hexline.empty() && ae.data_len > 0)
				hex_decode(hexline, &ae.data);

			cur->attrs.push_back(std::move(ae));
		}
		// COUNT and other lines are skipped.
	}

	keep_fd(fd);

	out->clear();
	for (const auto& ch : children) {
		if (plain_name(ch.name) && out->size() < 4096)
			out->push_back(Listed{ch.is_dir, ch.id, ch.name});
	}

	// Pre-populate the answer cache.
	{
		std::lock_guard<std::mutex> cache(gCacheMutex);
		Generation now;
		if (read_generation(&now)) {
			if (!(now == gAnswersAt)) {
				gAnswers.clear();
				gAnswersAt = now;
			}

			std::string did = std::to_string(dir_id);

			// LIST <dir_id>
			{
				Reply r;
				r.answered = true;
				r.lines.push_back("COUNT " + std::to_string(children.size()));
				for (const auto& ch : children)
					r.lines.push_back("ENT " + ch.kind + " "
						+ std::to_string(ch.id) + " " + ch.name);
				gAnswers["LIST " + did] = std::move(r);
			}

			for (const auto& ch : children) {
				std::string cid = std::to_string(ch.id);

				// STAT <id>
				{
					Reply r;
					r.answered = true;
					r.line = "STAT " + ch.kind + " "
						+ std::to_string(ch.size) + " "
						+ std::to_string(ch.parent) + " "
						+ std::to_string(ch.modified) + " "
						+ std::to_string(ch.created);
					gAnswers["STAT " + cid] = r;
				}

				// WALK <parent_id> <name>
				{
					Reply r;
					r.answered = true;
					r.line = "ID " + cid;
					gAnswers["WALK " + did + " " + ch.name] = r;
				}

				// LISTATTR <id>
				{
					Reply r;
					r.answered = true;
					for (const auto& a : ch.attrs) {
						r.lines.push_back("NAME "
							+ std::to_string(a.type_code) + " "
							+ std::to_string(a.data_len) + " "
							+ a.name);
					}
					gAnswers["LISTATTR " + cid] = std::move(r);
				}

				for (const auto& a : ch.attrs) {
					std::string tc = std::to_string(a.type_code);
					std::string dl = std::to_string(a.data_len);

					// STATATTR <id> <name>
					{
						Reply r;
						r.answered = true;
						r.line = "ATTR " + tc + " " + dl;
						gAnswers["STATATTR " + cid + " " + a.name] = r;
					}

					// GETATTR <id> <name> (only when data was inlined)
					if (!a.data.empty() || a.data_len == 0) {
						Reply r;
						r.answered = true;
						r.line = "ATTR " + tc + " " + dl;
						r.bytes = a.data;
						gAnswers["GETATTR " + cid + " " + a.name] = std::move(r);
					}
				}
			}
		}
	}

	return 0;
}

static int
list_op(int64_t id, std::vector<Listed>* out)
{
	int err = listfull_op(id, out);
	if (err == 0)
		return 0;

	Reply reply;
	err = exchange("LIST " + std::to_string(id), nullptr, 0, Body::Lines, EIO, &reply);
	if (err != 0)
		return err;
	out->clear();
	for (const std::string& line : reply.lines) {
		if (line.compare(0, 4, "ENT ") != 0)
			continue;
		size_t at = 0;
		std::string word;
		if (!take_word(line, &at, &word) || word != "ENT")
			continue;
		if (!take_word(line, &at, &word))
			continue;
		bool isDir = word == "dir";
		if (!isDir && word != "file" && word != "link")
			continue;
		int64_t child = 0;
		if (!take_i64(line, &at, &child) || child <= 0)
			continue;
		std::string name = rest_at(line, at);
		if (!plain_name(name) || out->size() >= 4096)
			continue;
		out->push_back(Listed{isDir, child, name});
	}
	return 0;
}

static int
getattr_op(int64_t id, const std::string& name, uint32* type,
	std::vector<char>* bytes)
{
	Reply reply;
	int err = exchange("GETATTR " + std::to_string(id) + " " + name, nullptr, 0,
		Body::Bytes, ENOENT, &reply);
	if (err != 0)
		return err;
	size_t at = 0;
	std::string word;
	int64_t typeCode = 0;
	int64_t count = 0;
	if (!take_word(reply.line, &at, &word) || word != "ATTR"
		|| !take_i64(reply.line, &at, &typeCode) || !take_i64(reply.line, &at, &count)) {
		return EIO;
	}
	if (count < 0 || static_cast<int64_t>(reply.bytes.size()) != count)
		return EIO;
	*type = static_cast<uint32>(typeCode);
	*bytes = std::move(reply.bytes);
	return 0;
}

static int
setattr_op(int64_t id, const std::string& name, uint32 type,
	const void* data, int64_t size)
{
	if (size < 0 || size > kVfsIoCap)
		return EFBIG;
	Reply reply;
	std::string request = "SETATTR " + std::to_string(id) + " "
		+ std::to_string(static_cast<int64_t>(type)) + " " + std::to_string(size)
		+ " " + name;
	int err = exchange(request, size > 0 ? data : nullptr,
		size > 0 ? static_cast<size_t>(size) : 0, Body::None, EIO, &reply);
	if (err != 0)
		return err;
	if (reply.line != "OK")
		return EIO;
	return 0;
}

static int
statattr_op(int64_t id, const std::string& name, uint32* type, int64_t* size)
{
	Reply reply;
	int err = exchange("STATATTR " + std::to_string(id) + " " + name, nullptr, 0,
		Body::None, ENOENT, &reply);
	if (err != 0)
		return err;
	size_t at = 0;
	std::string word;
	int64_t typeCode = 0;
	int64_t count = 0;
	if (!take_word(reply.line, &at, &word) || word != "ATTR"
		|| !take_i64(reply.line, &at, &typeCode) || !take_i64(reply.line, &at, &count)
		|| count < 0) {
		return EIO;
	}
	*type = static_cast<uint32>(typeCode);
	*size = count;
	return 0;
}

static int
listattr_op(int64_t id, std::string* names)
{
	Reply reply;
	int err = exchange("LISTATTR " + std::to_string(id), nullptr, 0, Body::Lines,
		ENOENT, &reply);
	if (err != 0)
		return err;
	names->clear();
	size_t count = 0;
	for (const std::string& line : reply.lines) {
		if (line.compare(0, 5, "NAME ") != 0)
			continue;
		size_t at = 0;
		std::string word;
		int64_t typeCode = 0;
		int64_t size = 0;
		if (!take_word(line, &at, &word) || word != "NAME")
			continue;
		if (!take_i64(line, &at, &typeCode) || !take_i64(line, &at, &size))
			continue;
		std::string name = rest_at(line, at);
		if (!plain_name(name) || count >= 4096)
			continue;
		names->append(name);
		names->push_back('\0');
		count++;
	}
	return 0;
}

static int
delattr_op(int64_t id, const std::string& name)
{
	Reply reply;
	int err = exchange("DELATTR " + std::to_string(id) + " " + name, nullptr, 0,
		Body::None, ENOENT, &reply);
	if (err != 0)
		return err;
	if (reply.line != "OK")
		return EIO;
	return 0;
}

// ---- compound helpers (caller holds gRpc when mutating) ----------------

static int
resize_locked(int64_t id, int64_t newSize)
{
	if (newSize < 0 || newSize > kVfsIoCap)
		return EFBIG;
	NodeInfo info;
	int err = stat_op(id, &info);
	if (err != 0)
		return err;
	if (info.is_dir)
		return EISDIR;
	if (info.is_link)
		return EINVAL;
	if (info.size > kVfsIoCap)
		return EFBIG;
	std::vector<char> bytes;
	if (info.size > 0) {
		err = read_op(id, 0, info.size, &bytes);
		if (err != 0)
			return err;
	}
	bytes.resize(static_cast<size_t>(newSize), 0);
	return write_op(id, bytes.empty() ? nullptr : bytes.data(), newSize);
}

static void
fill_node_stat(struct stat* st, int64_t id, const NodeInfo& info)
{
	memset(st, 0, sizeof(*st));
	st->st_dev = vfs_node_dev();
	st->st_ino = static_cast<ino_t>(id);
	st->st_mode = static_cast<mode_t>(S_IFREG | 0644);
	if (info.is_dir)
		st->st_mode = static_cast<mode_t>(S_IFDIR | 0755);
	if (info.is_link)
		st->st_mode = static_cast<mode_t>(S_IFLNK | 0777);
	st->st_nlink = info.is_dir ? 2 : 1;
	int64_t size = info.size;
	st->st_size = static_cast<off_t>(size);
	st->st_blksize = 4096;
	if (size > 0)
		st->st_blocks = static_cast<blkcnt_t>((size + 511) / 512);
	time_t modified = static_cast<time_t>(info.modified);
	time_t created = info.created > 0 ? static_cast<time_t>(info.created) : modified;
	st->st_atime = modified;
	st->st_mtime = modified;
	st->st_ctime = modified;
	st->st_crtime = created;
}

static std::string
listing_text(int64_t self, const std::vector<Listed>& kids)
{
	std::string text = "D " + std::to_string(self) + " .\nD 0 ..\n";
	for (const Listed& kid : kids) {
		text += kid.is_dir ? "D " : "F ";
		text += std::to_string(kid.id);
		text += " ";
		text += kid.name;
		text += "\n";
	}
	return text;
}

static size_t
dirent_fit(size_t nameLen, size_t bufferLeft, size_t* used)
{
	size_t raw = offsetof(struct dirent, d_name) + nameLen + 1;
	size_t aligned = (raw + 7) & ~size_t{7};
	if (raw > bufferLeft)
		return 0;
	*used = aligned <= bufferLeft ? aligned : raw;
	return *used;
}

static ssize_t
emit_dir_locked(Descriptor& descriptor, struct dirent* buffer, size_t bufferSize,
	uint32 maxCount)
{
	if (buffer == nullptr)
		return B_BAD_VALUE;
	ssize_t produced = 0;
	char* out = reinterpret_cast<char*>(buffer);
	size_t left = bufferSize;
	size_t cursor = descriptor.pos < 0 ? 0 : static_cast<size_t>(descriptor.pos);
	if (cursor > descriptor.listing.size())
		cursor = descriptor.listing.size();

	while (static_cast<uint32>(produced) < maxCount && cursor < descriptor.listing.size()) {
		size_t end = descriptor.listing.find('\n', cursor);
		size_t next = end == std::string::npos ? descriptor.listing.size() : end + 1;
		std::string line = descriptor.listing.substr(cursor,
			end == std::string::npos ? std::string::npos : end - cursor);
		size_t at = 0;
		std::string word;
		if (!take_word(line, &at, &word) || (word != "D" && word != "F")) {
			cursor = next;
			continue;
		}
		int64_t id = 0;
		if (!take_i64(line, &at, &id)) {
			cursor = next;
			continue;
		}
		std::string name = rest_at(line, at);
		if (!plain_name(name) && name != "." && name != "..") {
			cursor = next;
			continue;
		}
		size_t used = 0;
		if (dirent_fit(name.size(), left, &used) == 0) {
			if (produced == 0)
				return B_BUFFER_OVERFLOW;
			break;
		}
		auto* entry = reinterpret_cast<struct dirent*>(out);
		memset(entry, 0, used);
		entry->d_dev = id == 0 ? static_cast<dev_t>(0) : vfs_node_dev();
		entry->d_pdev = descriptor.dev;
		entry->d_ino = static_cast<ino_t>(id);
		entry->d_pino = descriptor.ino;
		entry->d_reclen = static_cast<unsigned short>(used);
		memcpy(entry->d_name, name.data(), name.size() + 1);
		if (id > 0 && name != "." && name != "..") {
			std::string child = descriptor.path == "/"
				? "/" + name
				: descriptor.path + "/" + name;
			remember_node(vfs_node_dev(), static_cast<ino_t>(id), child);
		}
		out += used;
		left -= used;
		produced++;
		cursor = next;
	}
	descriptor.pos = static_cast<off_t>(cursor);
	return produced;
}

static bool
blob_document(const std::string& path)
{
	if (path.size() >= 6 && path.compare(0, 6, "/users") == 0
		&& (path.size() == 6 || path[6] == '/')) {
		return true;
	}
	if (path.size() >= 7 && path.compare(0, 7, "/shared") == 0
		&& (path.size() == 7 || path[7] == '/')) {
		return true;
	}
	return false;
}

// OPENFD's reply is "OK\n" plus one fd. A bare "ERR" is an init that
// does not know the verb. "ERR …" is a refusal and carries no fd.
// Caller holds gRpc.
static int
open_blob(Descriptor& descriptor, bool write)
{
	if (descriptor.blob_fd >= 0) {
		if (!write || descriptor.blob_writable)
			return 0;
		::close(descriptor.blob_fd);
		descriptor.blob_fd = -1;
		descriptor.blob_writable = false;
	}
	Socket socket = dial();
	if (socket.fd < 0)
		return EIO;
	std::string line = "OPENFD " + std::to_string(descriptor.vfs_file_id);
	line += write ? " rw\n" : " r\n";
	if (!write_all(socket.fd, line.data(), line.size()))
		return EIO;
	char buf[64];
	struct iovec iov;
	iov.iov_base = buf;
	iov.iov_len = sizeof(buf);
	alignas(struct cmsghdr) char control[CMSG_SPACE(sizeof(int))];
	struct msghdr msg;
	memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	msg.msg_controllen = sizeof(control);
	ssize_t n = -1;
	for (;;) {
		n = ::recvmsg(socket.fd, &msg, 0);
		if (n < 0 && errno == EINTR)
			continue;
		break;
	}
	if (n < 3)
		return EIO;
	std::string reply(buf, buf + static_cast<size_t>(n));
	while (!reply.empty() && (reply.back() == '\n' || reply.back() == '\r'))
		reply.pop_back();
	if (reply == "ERR") {
		fprintf(stderr, "kanso filetree: OPENFD: init is too old\n");
		return EFBIG;
	}
	if (reply.compare(0, 4, "ERR ") == 0)
		return errno_of_err_line(reply, EIO);
	if (reply != "OK")
		return EIO;
	int got = -1;
	for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr;
		cmsg = CMSG_NXTHDR(&msg, cmsg)) {
		if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS)
			continue;
		if (cmsg->cmsg_len < CMSG_LEN(sizeof(int)))
			continue;
		memcpy(&got, CMSG_DATA(cmsg), sizeof(got));
		break;
	}
	if (got < 0)
		return EIO;
	descriptor.blob_fd = got;
	descriptor.blob_writable = write;
	return 0;
}

// Caller holds gRpc. stat + read/write through the socket or blob fd.
static int
io_locked(Descriptor& descriptor, off_t at, bool write, void* buffer,
	size_t size, ssize_t* transferred)
{
	*transferred = 0;
	if (at < 0)
		return EFBIG;
	int64_t id = descriptor.vfs_file_id;
	NodeInfo info;
	int err = stat_op(id, &info);
	if (err != 0)
		return err;
	if (info.is_dir)
		return EISDIR;
	bool exceeds = static_cast<int64_t>(at) > kVfsIoCap
		|| size > static_cast<size_t>(kVfsIoCap)
		|| static_cast<int64_t>(at) + static_cast<int64_t>(size) > kVfsIoCap
		|| info.size > kVfsIoCap;
	if (exceeds) {
		if (!blob_document(descriptor.path))
			return EFBIG;
		err = open_blob(descriptor, write);
		if (err != 0)
			return err;
		ssize_t n = write
			? ::pwrite(descriptor.blob_fd, buffer, size, at)
			: ::pread(descriptor.blob_fd, buffer, size, at);
		if (n < 0)
			return errno != 0 ? errno : EIO;
		if (write && n > 0)
			descriptor.blob_dirty = true;
		*transferred = n;
		return 0;
	}
	if (!write) {
		if (at >= info.size)
			return 0;
		int64_t want = static_cast<int64_t>(size);
		if (at + want > info.size)
			want = info.size - at;
		std::vector<char> bytes;
		err = read_op(id, at, want, &bytes);
		if (err != 0)
			return err;
		if (!bytes.empty())
			memcpy(buffer, bytes.data(), bytes.size());
		*transferred = static_cast<ssize_t>(bytes.size());
		return 0;
	}
	if (info.size > kVfsIoCap)
		return EFBIG;
	std::vector<char> bytes;
	if (info.size > 0) {
		err = read_op(id, 0, info.size, &bytes);
		if (err != 0)
			return err;
	}
	int64_t end = static_cast<int64_t>(at) + static_cast<int64_t>(size);
	if (end > kVfsIoCap)
		return EFBIG;
	if (static_cast<int64_t>(bytes.size()) < end)
		bytes.resize(static_cast<size_t>(end), 0);
	if (size > 0)
		memcpy(bytes.data() + at, buffer, size);
	err = write_op(id, bytes.empty() ? nullptr : bytes.data(),
		static_cast<int64_t>(bytes.size()));
	if (err != 0)
		return err;
	*transferred = static_cast<ssize_t>(size);
	return 0;
}

int
query_op(const std::string& op, const std::string& attr,
	const std::string& value, std::vector<QueryHit>* hits)
{
	hits->clear();
	if (op.empty() || attr.empty() || value.empty())
		return EINVAL;
	if (op.find(' ') != std::string::npos || attr.find(' ') != std::string::npos)
		return EINVAL;
	if (value.find('\n') != std::string::npos || value.find('\r') != std::string::npos)
		return EINVAL;
	Reply reply;
	std::string request = "QUERY " + op + " " + attr + " " + value;
	int err = exchange(request, nullptr, 0, Body::Lines, EIO, &reply);
	if (err != 0)
		return err;
	for (const std::string& line : reply.lines) {
		if (line.compare(0, 4, "HIT ") != 0)
			continue;
		size_t at = 4;
		int64_t id = 0;
		int64_t parent = 0;
		if (!take_i64(line, &at, &id) || !take_i64(line, &at, &parent))
			continue;
		if (id <= 0 || parent <= 0)
			continue;
		std::string path = rest_at(line, at);
		if (path.size() < 2 || path[0] != '/')
			continue;
		size_t slash = path.find_last_of('/');
		if (slash == std::string::npos || slash + 1 >= path.size())
			continue;
		std::string name = path.substr(slash + 1);
		if (!plain_name(name))
			continue;
		std::string parentPath = slash == 0 ? std::string("/") : path.substr(0, slash);
		remember_node(vfs_node_dev(), static_cast<ino_t>(parent), parentPath);
		QueryHit hit;
		hit.dev = vfs_node_dev();
		hit.pdev = vfs_node_dev();
		hit.ino = static_cast<ino_t>(id);
		hit.pino = static_cast<ino_t>(parent);
		hit.name = std::move(name);
		if (hits->size() >= 4096)
			break;
		hits->push_back(std::move(hit));
	}
	return 0;
}

static int
walk_op(const std::string& path, bool followLast, int64_t* id,
	size_t* prefix, std::string* target)
{
	Reply reply;
	std::string request = std::string("WALK ") + (followLast ? "1 " : "0 ") + path;
	int err = exchange(request, nullptr, 0, Body::None, EIO, &reply);
	if (err != 0)
		return err;
	*id = 0;
	target->clear();
	if (reply.line.compare(0, 3, "ID ") == 0)
		return parse_id(reply.line, id) ? 0 : EIO;
	size_t at = 0;
	std::string word;
	int64_t length = 0;
	if (!take_word(reply.line, &at, &word) || word != "LINK"
		|| !take_i64(reply.line, &at, &length)) {
		return EIO;
	}
	if (length <= 0 || static_cast<size_t>(length) > path.size()
		|| at >= reply.line.size() || reply.line[at] != ' ') {
		return EIO;
	}
	*prefix = static_cast<size_t>(length);
	*target = reply.line.substr(at + 1);
	if (target->empty() || target->size() > kVfsLinkMax)
		return EIO;
	return 0;
}

static std::string
splice_link(const std::string& path, size_t prefix, const std::string& target)
{
	std::string rest = path.substr(prefix);
	if (target[0] == '/')
		return normalize_path(target + rest);
	std::string folder = parent_path(path.substr(0, prefix));
	return normalize_path(folder + "/" + target + rest);
}

static int
route_op(const std::string& path, bool followLast, std::string* out)
{
	std::string current = path;
	for (int hop = 0; hop <= kVfsLinkHops; hop++) {
		if (!vfs_document_path(current)) {
			*out = current;
			return 0;
		}
		int64_t id = 0;
		size_t prefix = 0;
		std::string target;
		int err = walk_op(current, followLast, &id, &prefix, &target);
		if (err != 0)
			return err;
		if (target.empty()) {
			*out = current;
			return 0;
		}
		current = splice_link(current, prefix, target);
	}
	return ELOOP;
}

static int
readlink_op(int64_t id, std::string* target)
{
	Reply reply;
	int err = exchange("READLINK " + std::to_string(id), nullptr, 0, Body::None, EINVAL,
		&reply);
	if (err != 0)
		return err;
	if (reply.line.compare(0, 7, "TARGET ") != 0 || reply.line.size() <= 7)
		return EIO;
	*target = reply.line.substr(7);
	return 0;
}

static int
symlink_op(int64_t parent, const std::string& name, const std::string& target,
	int64_t* id)
{
	Reply reply;
	std::string request = "SYMLINK " + std::to_string(parent) + " "
		+ std::to_string(target.size()) + " " + name;
	int err = exchange(request, target.data(), target.size(), Body::None, EIO, &reply);
	if (err != 0)
		return err;
	if (!parse_id(reply.line, id))
		return EIO;
	return 0;
}

static status_t
copy_link_target(const std::string& target, char* buffer, size_t* bufferSize)
{
	size_t capacity = *bufferSize;
	*bufferSize = target.size();
	if (buffer == nullptr || capacity == 0)
		return B_OK;
	size_t n = target.size() < capacity ? target.size() : capacity;
	memcpy(buffer, target.data(), n);
	if (n < capacity)
		buffer[n] = '\0';
	return B_OK;
}

}  // namespace

// ---- public API --------------------------------------------------------

void
vfs_release_document(Descriptor& descriptor)
{
	if (descriptor.blob_fd < 0)
		return;
	int fd = descriptor.blob_fd;
	bool dirty = descriptor.blob_dirty;
	int64_t id = descriptor.vfs_file_id;
	descriptor.blob_fd = -1;
	descriptor.blob_dirty = false;
	descriptor.blob_writable = false;
	if (dirty && id > 0) {
		std::lock_guard<std::mutex> rpc(gRpc);
		Reply reply;
		exchange("CLOSED " + std::to_string(id), nullptr, 0, Body::None, EIO,
			&reply);
		if (reply.err != 0) {
			fprintf(stderr, "kanso filetree: close %lld: %s\n",
				static_cast<long long>(id), strerror(reply.err));
		}
	}
	::close(fd);
}

status_t
vfs_map_document(Descriptor& descriptor, off_t offset, size_t length,
	bool write, void** address)
{
	if (address == nullptr || length == 0 || offset < 0)
		return B_BAD_VALUE;
	if (descriptor.kind != Kind::File || descriptor.vfs_file_id == 0)
		return B_BAD_VALUE;
	if (!blob_document(descriptor.path))
		return posix_status(EFBIG);
	std::lock_guard<std::mutex> rpc(gRpc);
	NodeInfo info;
	int err = stat_op(descriptor.vfs_file_id, &info);
	if (err != 0)
		return fail_status(err);
	bool exceeds = info.size > kVfsIoCap
		|| static_cast<int64_t>(offset) > kVfsIoCap
		|| length > static_cast<size_t>(kVfsIoCap)
		|| static_cast<int64_t>(offset) + static_cast<int64_t>(length) > kVfsIoCap;
	if (!exceeds)
		return posix_status(EFBIG);
	err = open_blob(descriptor, write);
	if (err != 0)
		return fail_status(err);
	int prot = PROT_READ;
	if (write)
		prot |= PROT_WRITE;
	void* mapped = ::mmap(nullptr, length, prot, MAP_SHARED, descriptor.blob_fd,
		offset);
	if (mapped == MAP_FAILED)
		return posix_status(errno != 0 ? errno : EIO);
	if (write)
		descriptor.blob_dirty = true;
	*address = mapped;
	return B_OK;
}

status_t
vfs_route(const std::string& path, bool followLast, std::string* routed)
{
	if (routed == nullptr)
		return B_BAD_VALUE;
	std::string normal = normalize_path(path);
	if (!vfs_document_path(normal)) {
		*routed = normal;
		return B_OK;
	}
	int err = route_op(normal, followLast, routed);
	if (err != 0)
		return fail_status(err);
	return B_OK;
}

status_t
vfs_read_link_node(const Descriptor& descriptor, char* buffer, size_t* bufferSize)
{
	if (bufferSize == nullptr)
		return B_BAD_VALUE;
	if (descriptor.kind != Kind::Symlink)
		return fail_status(EINVAL);
	std::string target;
	int err = readlink_op(descriptor.vfs_file_id, &target);
	if (err != 0)
		return fail_status(err);
	return copy_link_target(target, buffer, bufferSize);
}

status_t
vfs_read_link(const std::string& path, char* buffer, size_t* bufferSize)
{
	if (bufferSize == nullptr)
		return B_BAD_VALUE;
	std::string normal = normalize_path(path);
	int64_t id = 0;
	int err = resolve_op(normal, &id);
	if (err != 0)
		return fail_status(err);
	if (id <= 0)
		return fail_status(ENOENT);
	std::string target;
	err = readlink_op(id, &target);
	if (err != 0)
		return fail_status(err);
	return copy_link_target(target, buffer, bufferSize);
}

status_t
vfs_create_symlink(const std::string& path, const std::string& target)
{
	std::string normal = normalize_path(path);
	if (!vfs_document_path(normal))
		return fail_status(EIO);
	std::string name = leaf_of(normal);
	if (!plain_name(name))
		return fail_status(EINVAL);
	if (target.empty())
		return fail_status(ENOENT);
	if (target.size() > kVfsLinkMax)
		return fail_status(ENAMETOOLONG);
	if (target.find('\n') != std::string::npos || target.find('\0') != std::string::npos)
		return fail_status(EINVAL);
	std::lock_guard<std::mutex> rpc(gRpc);
	int64_t existing = 0;
	int err = resolve_op(normal, &existing);
	if (err != 0)
		return fail_status(err);
	if (existing > 0)
		return fail_status(EEXIST);
	int64_t parent = 0;
	err = resolve_op(parent_path(normal), &parent);
	if (err != 0)
		return fail_status(err);
	if (parent <= 0)
		return fail_status(ENOENT);
	int64_t id = 0;
	err = symlink_op(parent, name, target, &id);
	if (err != 0)
		return fail_status(err);
	if (id <= 0)
		return fail_status(EACCES);
	remember_node(vfs_node_dev(), static_cast<ino_t>(id), normal);
	return B_OK;
}

bool
vfs_document_path(const std::string& path)
{
	std::string normal = normalize_path(path);
	static const char* kPrefixes[] = {"/users", "/shared", "/sandboxes"};
	for (const char* prefix : kPrefixes) {
		size_t len = strlen(prefix);
		if (normal == prefix)
			return true;
		if (normal.size() > len && normal.compare(0, len, prefix) == 0
			&& normal[len] == '/') {
			return true;
		}
	}
	return false;
}

static bool
parse_app_list(const std::vector<char>& body, std::vector<AppListEntry>* entries)
{
	size_t at = 0;
	while (at < body.size()) {
		size_t end = at;
		while (end < body.size() && body[end] != '\n')
			++end;
		if (end >= body.size())
			return false;
		std::string line(body.data() + at, end - at);
		at = end + 1;
		std::string field[5];
		size_t from = 0;
		for (int i = 0; i < 5; i++) {
			size_t tab = i < 4 ? line.find('\t', from) : line.size();
			if (tab == std::string::npos)
				return false;
			field[i] = line.substr(from, tab - from);
			from = tab + 1;
		}
		char* tail = nullptr;
		errno = 0;
		unsigned long long size = strtoull(field[4].c_str(), &tail, 10);
		if (field[4].empty() || *tail != '\0' || errno != 0
			|| size > body.size() - at) {
			return false;
		}
		AppListEntry entry;
		entry.section = field[0];
		entry.name = field[1];
		entry.path = field[2];
		entry.signature = field[3];
		entry.icon.assign(body.begin() + at, body.begin() + at + size);
		at += size;
		entries->push_back(std::move(entry));
	}
	return true;
}

status_t
app_list(std::vector<AppListEntry>* entries)
{
	if (entries == nullptr)
		return B_BAD_VALUE;
	entries->clear();
	Reply reply;
	exchange("APPS", nullptr, 0, Body::Bytes, EIO, &reply);
	if (reply.err != 0)
		return posix_status(reply.err);
	if (reply.line.compare(0, 5, "APPS ") != 0
		|| !parse_app_list(reply.bytes, entries)) {
		entries->clear();
		return posix_status(EIO);
	}
	return B_OK;
}

status_t
vfs_collect_document_query(const std::string& op, const std::string& attr,
	const std::string& value, std::vector<QueryHit>* hits)
{
	if (hits == nullptr)
		return B_BAD_VALUE;
	int err = query_op(op, attr, value, hits);
	if (err != 0) {
		hits->clear();
		return posix_status(err);
	}
	return B_OK;
}

int
vfs_open_document(const std::string& path, int openMode, bool knownDir)
{
	std::string normal = normalize_path(path);
	if (!vfs_document_path(normal))
		return fail_fd(EIO);
	std::lock_guard<std::mutex> rpc(gRpc);
	int64_t id = 0;
	int err = resolve_op(normal, &id);
	if (err != 0)
		return fail_fd(err);
	bool created = false;
	if (id == 0) {
		if (knownDir || (openMode & O_CREAT) == 0 || (openMode & O_DIRECTORY) != 0)
			return fail_fd(ENOENT);
		std::string name = leaf_of(normal);
		if (!plain_name(name))
			return fail_fd(EINVAL);
		int64_t parent = 0;
		err = resolve_op(parent_path(normal), &parent);
		if (err != 0)
			return fail_fd(err);
		if (parent <= 0)
			return fail_fd(ENOENT);
		err = create_op(parent, name, &id);
		if (err != 0)
			return fail_fd(err);
		if (id <= 0)
			return fail_fd(EIO);
		created = true;
	}
	NodeInfo info;
	err = stat_op(id, &info);
	if (err != 0)
		return fail_fd(err);
	if ((openMode & O_CREAT) != 0 && (openMode & O_EXCL) != 0 && !created)
		return fail_fd(EEXIST);
	if (info.is_link) {
		if ((openMode & kVfsNoTraverse) == 0 || knownDir)
			return fail_fd(ELOOP);
		int linkFd = add_vfs_node(Kind::Symlink, normal, vfs_node_dev(), id);
		if (linkFd >= 0)
			remember_node(vfs_node_dev(), static_cast<ino_t>(id), normal);
		return linkFd;
	}
	if (knownDir && !info.is_dir)
		return B_NOT_A_DIRECTORY;
	if ((openMode & O_DIRECTORY) != 0 && !info.is_dir)
		return fail_fd(ENOTDIR);
	if ((openMode & O_TRUNC) != 0) {
		if (info.is_dir)
			return fail_fd(EISDIR);
		err = write_op(id, nullptr, 0);
		if (err != 0)
			return fail_fd(err);
		info.size = 0;
	}
	Kind kind = info.is_dir ? Kind::Dir : Kind::File;
	int fd = add_vfs_node(kind, normal, vfs_node_dev(), id);
	if (fd < 0)
		return fd;
	remember_node(vfs_node_dev(), static_cast<ino_t>(id), normal);
	if ((openMode & O_APPEND) != 0 && !info.is_dir) {
		if (std::shared_ptr<Descriptor> descriptor = lookup(fd)) {
			std::lock_guard<std::mutex> pos(descriptor->pos_lock);
			descriptor->pos = static_cast<off_t>(info.size);
		}
	}
	return fd;
}

ssize_t
vfs_positioned_io(Descriptor& descriptor, off_t pos, bool write, void* buffer,
	size_t size)
{
	if (pos < -1)
		return B_BAD_VALUE;
	if (descriptor.kind != Kind::File)
		return fail_fd(EISDIR);
	if (size == 0)
		return 0;
	if (write && buffer == nullptr)
		return B_BAD_VALUE;
	if (!write && buffer == nullptr)
		return B_BAD_VALUE;
	std::lock_guard<std::mutex> rpc(gRpc);
	off_t at = pos;
	ssize_t transferred = 0;
	if (pos == -1) {
		std::lock_guard<std::mutex> guard(descriptor.pos_lock);
		at = descriptor.pos;
		int err = io_locked(descriptor, at, write, buffer, size, &transferred);
		if (err != 0)
			return fail_fd(err);
		descriptor.pos = at + transferred;
		return transferred;
	}
	int err = io_locked(descriptor, at, write, buffer, size, &transferred);
	if (err != 0)
		return fail_fd(err);
	return transferred;
}

ssize_t
vfs_read_directory(Descriptor& descriptor, struct dirent* buffer, size_t bufferSize,
	uint32 maxCount)
{
	if (descriptor.kind != Kind::Dir)
		return B_FILE_ERROR;
	if (maxCount == 0)
		return 0;
	bool need = false;
	{
		std::lock_guard<std::mutex> pos(descriptor.pos_lock);
		need = !descriptor.listing_plain;
	}
	if (need) {
		std::vector<Listed> kids;
		int err = list_op(descriptor.vfs_file_id, &kids);
		if (err != 0)
			return fail_fd(err);
		std::string text = listing_text(descriptor.vfs_file_id, kids);
		std::lock_guard<std::mutex> pos(descriptor.pos_lock);
		if (!descriptor.listing_plain) {
			descriptor.listing = std::move(text);
			descriptor.listing_plain = true;
			descriptor.listing_valid = true;
			descriptor.listing_index = 0;
		}
		return emit_dir_locked(descriptor, buffer, bufferSize, maxCount);
	}
	std::lock_guard<std::mutex> pos(descriptor.pos_lock);
	return emit_dir_locked(descriptor, buffer, bufferSize, maxCount);
}

off_t
vfs_seek(Descriptor& descriptor, off_t pos, int seekType)
{
	if (seekType != SEEK_SET && seekType != SEEK_CUR && seekType != SEEK_END)
		return B_BAD_VALUE;
	off_t endBase = 0;
	if (seekType == SEEK_END && descriptor.kind == Kind::File) {
		NodeInfo info;
		int err = stat_op(descriptor.vfs_file_id, &info);
		if (err != 0)
			return fail_status(err);
		endBase = static_cast<off_t>(info.size);
		std::lock_guard<std::mutex> guard(descriptor.pos_lock);
		off_t next = endBase + pos;
		if (next < 0)
			return B_BAD_VALUE;
		descriptor.pos = next;
		return next;
	}
	std::lock_guard<std::mutex> guard(descriptor.pos_lock);
	off_t base = 0;
	if (seekType == SEEK_CUR)
		base = descriptor.pos;
	else if (seekType == SEEK_END)
		base = static_cast<off_t>(descriptor.listing.size());
	off_t next = base + pos;
	if (next < 0)
		return B_BAD_VALUE;
	descriptor.pos = next;
	return next;
}

status_t
vfs_stat_node(const Descriptor& descriptor, struct stat* stat)
{
	if (stat == nullptr)
		return B_BAD_VALUE;
	NodeInfo info;
	int err = stat_op(descriptor.vfs_file_id, &info);
	if (err != 0)
		return fail_status(err);
	fill_node_stat(stat, descriptor.vfs_file_id, info);
	return B_OK;
}

status_t
vfs_stat_path(const std::string& path, struct stat* stat)
{
	if (stat == nullptr)
		return B_BAD_VALUE;
	std::string normal = normalize_path(path);
	int64_t id = 0;
	int err = resolve_op(normal, &id);
	if (err != 0)
		return fail_status(err);
	if (id <= 0)
		return fail_status(ENOENT);
	NodeInfo info;
	err = stat_op(id, &info);
	if (err != 0)
		return fail_status(err);
	fill_node_stat(stat, id, info);
	remember_node(vfs_node_dev(), static_cast<ino_t>(id), normal);
	return B_OK;
}

status_t
vfs_write_stat_node(Descriptor& descriptor, const struct stat* stat, int statMask)
{
	if (stat == nullptr)
		return B_BAD_VALUE;
	const int allowed = B_STAT_SIZE | B_STAT_MODIFICATION_TIME | B_STAT_ACCESS_TIME;
	if ((statMask & ~allowed) != 0)
		return B_NOT_SUPPORTED;
	if ((statMask & (B_STAT_SIZE | B_STAT_MODIFICATION_TIME)) == 0)
		return B_OK;
	if ((statMask & B_STAT_SIZE) != 0 && stat->st_size < 0)
		return B_BAD_VALUE;
	std::lock_guard<std::mutex> rpc(gRpc);
	if ((statMask & B_STAT_SIZE) != 0) {
		int err = resize_locked(descriptor.vfs_file_id, stat->st_size);
		if (err != 0)
			return fail_status(err);
	}
	if ((statMask & B_STAT_MODIFICATION_TIME) != 0) {
		int err = set_mtime_op(descriptor.vfs_file_id,
			static_cast<int64_t>(stat->st_mtime));
		if (err != 0)
			return fail_status(err);
	}
	return B_OK;
}

status_t
vfs_write_stat_path(const std::string& path, const struct stat* stat, int statMask)
{
	if (stat == nullptr)
		return B_BAD_VALUE;
	const int allowed = B_STAT_SIZE | B_STAT_MODIFICATION_TIME | B_STAT_ACCESS_TIME;
	if ((statMask & ~allowed) != 0)
		return B_NOT_SUPPORTED;
	if ((statMask & (B_STAT_SIZE | B_STAT_MODIFICATION_TIME)) == 0)
		return B_OK;
	if ((statMask & B_STAT_SIZE) != 0 && stat->st_size < 0)
		return B_BAD_VALUE;
	std::string normal = normalize_path(path);
	std::lock_guard<std::mutex> rpc(gRpc);
	int64_t id = 0;
	int err = resolve_op(normal, &id);
	if (err != 0)
		return fail_status(err);
	if (id <= 0)
		return fail_status(ENOENT);
	if ((statMask & B_STAT_SIZE) != 0) {
		err = resize_locked(id, stat->st_size);
		if (err != 0)
			return fail_status(err);
	}
	if ((statMask & B_STAT_MODIFICATION_TIME) != 0) {
		err = set_mtime_op(id, static_cast<int64_t>(stat->st_mtime));
		if (err != 0)
			return fail_status(err);
	}
	return B_OK;
}

status_t
vfs_mkdir(const std::string& path)
{
	std::string normal = normalize_path(path);
	if (!vfs_document_path(normal))
		return fail_status(EIO);
	std::string name = leaf_of(normal);
	if (!plain_name(name))
		return fail_status(EINVAL);
	std::lock_guard<std::mutex> rpc(gRpc);
	int64_t existing = 0;
	int err = resolve_op(normal, &existing);
	if (err != 0)
		return fail_status(err);
	if (existing > 0)
		return fail_status(EEXIST);
	int64_t parent = 0;
	err = resolve_op(parent_path(normal), &parent);
	if (err != 0)
		return fail_status(err);
	if (parent <= 0)
		return fail_status(ENOENT);
	int64_t id = 0;
	err = mkdir_op(parent, name, &id);
	if (err != 0)
		return fail_status(err);
	if (id <= 0)
		return fail_status(EIO);
	remember_node(vfs_node_dev(), static_cast<ino_t>(id), normal);
	return B_OK;
}

status_t
vfs_unlink(const std::string& path, bool directory)
{
	std::string normal = normalize_path(path);
	std::lock_guard<std::mutex> rpc(gRpc);
	int64_t id = 0;
	int err = resolve_op(normal, &id);
	if (err != 0)
		return fail_status(err);
	if (id <= 0)
		return fail_status(ENOENT);
	NodeInfo info;
	err = stat_op(id, &info);
	if (err != 0)
		return fail_status(err);
	if (directory && !info.is_dir)
		return fail_status(ENOTDIR);
	if (!directory && info.is_dir)
		return fail_status(EISDIR);
	if (directory) {
		std::vector<Listed> kids;
		err = list_op(id, &kids);
		if (err != 0)
			return fail_status(err);
		if (!kids.empty())
			return fail_status(ENOTEMPTY);
	}
	err = delete_op(id);
	if (err != 0)
		return fail_status(err);
	forget_path(normal);
	return B_OK;
}

status_t
vfs_list_path(const std::string& path, std::vector<VfsEntry>* out)
{
	if (out == nullptr)
		return B_BAD_VALUE;
	std::string normal = normalize_path(path);
	if (!vfs_document_path(normal))
		return fail_status(EXDEV);
	int64_t id = 0;
	int err = resolve_op(normal, &id);
	if (err != 0)
		return fail_status(err);
	if (id <= 0)
		return fail_status(ENOENT);
	std::vector<Listed> kids;
	err = list_op(id, &kids);
	if (err != 0)
		return fail_status(err);
	out->clear();
	out->reserve(kids.size());
	for (const Listed& kid : kids)
		out->push_back(VfsEntry{kid.id, kid.is_dir, kid.name});
	return B_OK;
}

bool
vfs_change_count(uint64_t* count)
{
	if (count == nullptr)
		return false;
	std::lock_guard<std::mutex> cache(gCacheMutex);
	Generation now;
	if (!read_generation(&now))
		return false;
	*count = now.socket + now.view;
	return true;
}

status_t
vfs_rename(const std::string& from, const std::string& to)
{
	std::string src = normalize_path(from);
	std::string dst = normalize_path(to);
	if (vfs_document_path(src) != vfs_document_path(dst) || !vfs_document_path(src))
		return fail_status(EXDEV);
	std::string name = leaf_of(dst);
	if (!plain_name(name))
		return fail_status(EINVAL);
	std::lock_guard<std::mutex> rpc(gRpc);
	int64_t srcId = 0;
	int err = resolve_op(src, &srcId);
	if (err != 0)
		return fail_status(err);
	if (srcId <= 0)
		return fail_status(ENOENT);
	NodeInfo srcInfo;
	err = stat_op(srcId, &srcInfo);
	if (err != 0)
		return fail_status(err);
	int64_t dstId = 0;
	err = resolve_op(dst, &dstId);
	if (err != 0)
		return fail_status(err);
	if (dstId == srcId) {
		note_rename(src, dst);
		retarget_descriptor_paths(src, dst);
		return B_OK;
	}
	if (dstId > 0) {
		NodeInfo dstInfo;
		err = stat_op(dstId, &dstInfo);
		if (err != 0)
			return fail_status(err);
		if (srcInfo.is_dir && !dstInfo.is_dir)
			return fail_status(ENOTDIR);
		if (!srcInfo.is_dir && dstInfo.is_dir)
			return fail_status(EISDIR);
		if (dstInfo.is_dir) {
			std::vector<Listed> kids;
			err = list_op(dstId, &kids);
			if (err != 0)
				return fail_status(err);
			if (!kids.empty())
				return fail_status(ENOTEMPTY);
		}
		err = delete_op(dstId);
		if (err != 0)
			return fail_status(err);
		forget_path(dst);
	}
	int64_t parent = 0;
	err = resolve_op(parent_path(dst), &parent);
	if (err != 0)
		return fail_status(err);
	if (parent <= 0)
		return fail_status(ENOENT);
	err = move_op(srcId, parent, name);
	if (err != 0)
		return fail_status(err);
	note_rename(src, dst);
	retarget_descriptor_paths(src, dst);
	return B_OK;
}

ssize_t
vfs_session_read_attr(const Descriptor& descriptor, const char* name, off_t pos,
	void* buffer, size_t size)
{
	if (!attr_name_ok(name))
		return -1;
	if (pos < 0 || buffer == nullptr) {
		errno = EINVAL;
		return -1;
	}
	uint32 type = 0;
	std::vector<char> bytes;
	int err = getattr_op(descriptor.vfs_file_id, name, &type, &bytes);
	if (err != 0) {
		errno = err;
		return -1;
	}
	if (static_cast<uint64_t>(pos) > bytes.size()) {
		errno = EINVAL;
		return -1;
	}
	size_t available = bytes.size() - static_cast<size_t>(pos);
	size_t copy = available < size ? available : size;
	if (copy > 0)
		memcpy(buffer, bytes.data() + pos, copy);
	return static_cast<ssize_t>(copy);
}

ssize_t
vfs_session_write_attr(const Descriptor& descriptor, const char* name, uint32 type,
	off_t pos, const void* buffer, size_t size)
{
	if (!attr_name_ok(name))
		return -1;
	if (pos < 0 || (size > 0 && buffer == nullptr)) {
		errno = EINVAL;
		return -1;
	}
	int64_t id = descriptor.vfs_file_id;
	{
		std::lock_guard<std::mutex> rpc(gRpc);
		uint32 oldType = 0;
		std::vector<char> bytes;
		int err = getattr_op(id, name, &oldType, &bytes);
		if (err == ENOENT) {
			bytes.clear();
			err = 0;
		}
		if (err != 0) {
			errno = err;
			return -1;
		}
		size_t end = static_cast<size_t>(pos) + size;
		if (end > static_cast<size_t>(kVfsIoCap)) {
			errno = EFBIG;
			return -1;
		}
		if (bytes.size() < end)
			bytes.resize(end, 0);
		if (size > 0)
			memcpy(bytes.data() + pos, buffer, size);
		err = setattr_op(id, name, type,
			bytes.empty() ? nullptr : bytes.data(), static_cast<int64_t>(bytes.size()));
		if (err != 0) {
			errno = err;
			return -1;
		}
	}
	note_local_attr(vfs_node_dev(), static_cast<ino_t>(id), name, B_ATTR_CHANGED);
	return static_cast<ssize_t>(size);
}

int
vfs_session_remove_attr(const Descriptor& descriptor, const char* name)
{
	if (!attr_name_ok(name))
		return -1;
	int64_t id = descriptor.vfs_file_id;
	int err = delattr_op(id, name);
	if (err != 0) {
		errno = err;
		return -1;
	}
	note_local_attr(vfs_node_dev(), static_cast<ino_t>(id), name, B_ATTR_REMOVED);
	return 0;
}

int
vfs_session_stat_attr(const Descriptor& descriptor, const char* name,
	struct attr_info* info)
{
	if (!attr_name_ok(name) || info == nullptr) {
		if (info == nullptr)
			errno = EINVAL;
		return -1;
	}
	uint32 type = 0;
	int64_t size = 0;
	int err = statattr_op(descriptor.vfs_file_id, name, &type, &size);
	if (err != 0) {
		errno = err;
		return -1;
	}
	info->type = type;
	info->size = static_cast<off_t>(size);
	return 0;
}

status_t
vfs_session_list_attr_names(int64_t fileId, std::string* names)
{
	if (names == nullptr)
		return B_BAD_VALUE;
	int err = listattr_op(fileId, names);
	if (err != 0)
		return fail_status(err);
	return B_OK;
}

int
vfs_session_open_attr_dir(const Descriptor& descriptor)
{
	int id = add_attr_dir(-1, descriptor.path, descriptor.dev, descriptor.ino);
	if (id >= 0)
		set_descriptor_vfs_file(id, descriptor.vfs_file_id);
	return id;
}

int
vfs_session_open_attr_path(const std::string& path)
{
	std::string normal = normalize_path(path);
	int64_t id = 0;
	int err = resolve_op(normal, &id);
	if (err != 0)
		return fail_fd(err);
	if (id <= 0)
		return fail_fd(ENOENT);
	int fd = add_attr_dir(-1, normal, vfs_node_dev(), static_cast<ino_t>(id));
	if (fd >= 0)
		set_descriptor_vfs_file(fd, id);
	return fd;
}

status_t
vfs_session_copy_attrs(int srcFd, int dstFd)
{
	std::shared_ptr<Descriptor> src = lookup(srcFd);
	std::shared_ptr<Descriptor> dst = lookup(dstFd);
	if (!src || !dst || !vfs_session_node(*src) || !vfs_session_node(*dst))
		return B_FILE_ERROR;
	std::lock_guard<std::mutex> rpc(gRpc);
	std::string names;
	int err = listattr_op(src->vfs_file_id, &names);
	if (err != 0)
		return fail_status(err);
	for (size_t at = 0; at < names.size();) {
		size_t end = names.find('\0', at);
		if (end == std::string::npos)
			break;
		std::string name = names.substr(at, end - at);
		at = end + 1;
		uint32 type = 0;
		std::vector<char> bytes;
		err = getattr_op(src->vfs_file_id, name, &type, &bytes);
		if (err != 0)
			return fail_status(err);
		err = setattr_op(dst->vfs_file_id, name, type,
			bytes.empty() ? nullptr : bytes.data(), static_cast<int64_t>(bytes.size()));
		if (err != 0)
			return fail_status(err);
	}
	return B_OK;
}

status_t
vfs_session_load_attr(const Descriptor& descriptor, const char* name, uint32* type,
	std::vector<char>* bytes)
{
	if (!attr_name_ok(name) || type == nullptr || bytes == nullptr)
		return B_BAD_VALUE;
	int err = getattr_op(descriptor.vfs_file_id, name, type, bytes);
	if (err != 0)
		return fail_status(err);
	return B_OK;
}

status_t
vfs_session_store_attr(const Descriptor& descriptor, const char* name, uint32 type,
	const std::vector<char>& bytes)
{
	if (!attr_name_ok(name))
		return posix_status();
	int err = setattr_op(descriptor.vfs_file_id, name, type,
		bytes.empty() ? nullptr : bytes.data(), static_cast<int64_t>(bytes.size()));
	if (err != 0)
		return fail_status(err);
	return B_OK;
}

}  // namespace fs
}  // namespace kanso
