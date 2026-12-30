// Scan a volume (or a test directory) for nodes whose typed xattrs match
// a Kanso query string. Indexes are not created. The first _kern_read_dir
// starts the walk; open and close alone do not.
#include "fs/query_scan.h"

#include "core/session_user.h"
#include "fs/descriptors.h"
#include "fs/desktop_volume.h"
#include "fs/fs_attr_xattr.h"
#include "fs/path_cache.h"
#include "fs/document_query.h"
#include "fs/vfs_session.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/xattr.h>

#include <cctype>
#include <cstdlib>
#include <mutex>
#include <utility>
#include <vector>

#include <TypeConstants.h>

namespace kanso {
namespace fs {

namespace {

std::mutex gRootLock;
bool gRootSet = false;
std::string gScanRoot;

struct Expr {
	enum class Kind { Cmp, And, Or, Not };
	enum class Cmp { Eq, Ne, Lt, Le, Gt, Ge };

	Kind kind = Kind::Cmp;
	Cmp cmp = Cmp::Eq;
	std::string attr;
	std::string text;
	int64_t number = 0;
	bool textual = true;
	std::unique_ptr<Expr> left;
	std::unique_ptr<Expr> right;
};

struct LinuxDirent {
	uint64_t ino;
	uint16_t reclen;
	const char* name;
};

bool
parse_linux_dirent(const char* p, const char* end, LinuxDirent* out)
{
	if (static_cast<size_t>(end - p) < 19)
		return false;
	memcpy(&out->ino, p, 8);
	memcpy(&out->reclen, p + 16, 2);
	if (out->reclen < 19 || p + out->reclen > end)
		return false;
	out->name = p + 19;
	return true;
}

std::string
mangle_attribute(const char* name)
{
	std::string mangled = kAttributeNamespace;
	for (int i = 0; name[i] != '\0'; i++) {
		char c = name[i];
		if (c == '/')
			mangled += "%\\";
		else if (c == '%')
			mangled += "%%";
		else
			mangled += c;
	}
	return mangled;
}

std::string
payload_text(const std::string& raw)
{
	size_t n = raw.size();
	size_t i = 0;
	while (i < n && raw[i] != '\0')
		i++;
	return raw.substr(0, i);
}

bool
read_xattr(const std::string& path, const std::string& attr, uint32* type,
	std::string* payload)
{
	if (attr.size() > kXattrNameMax)
		return false;
	ssize_t length = lgetxattr(path.c_str(), attr.c_str(), nullptr, 0);
	if (length < static_cast<ssize_t>(sizeof(uint32)))
		return false;
	std::string raw(static_cast<size_t>(length), '\0');
	ssize_t got = lgetxattr(path.c_str(), attr.c_str(), raw.data(), raw.size());
	if (got < static_cast<ssize_t>(sizeof(uint32)))
		return false;
	raw.resize(static_cast<size_t>(got));
	memcpy(type, raw.data(), sizeof(uint32));
	*payload = raw.substr(sizeof(uint32));
	return true;
}

bool
integer_payload(uint32 type, const std::string& payload, int64_t* out)
{
	if (type == B_BOOL_TYPE || type == B_INT8_TYPE) {
		if (payload.size() < 1)
			return false;
		*out = static_cast<int8_t>(payload[0]);
		return true;
	}
	if (type == B_UINT8_TYPE) {
		if (payload.size() < 1)
			return false;
		*out = static_cast<uint8_t>(payload[0]);
		return true;
	}
	if (type == B_INT16_TYPE) {
		if (payload.size() < 2)
			return false;
		int16_t value = 0;
		memcpy(&value, payload.data(), 2);
		*out = value;
		return true;
	}
	if (type == B_UINT16_TYPE) {
		if (payload.size() < 2)
			return false;
		uint16_t value = 0;
		memcpy(&value, payload.data(), 2);
		*out = value;
		return true;
	}
	if (type == B_TIME_TYPE && payload.size() >= 8) {
		int64_t value = 0;
		memcpy(&value, payload.data(), 8);
		*out = value;
		return true;
	}
	if (type == B_INT32_TYPE || type == B_TIME_TYPE) {
		if (payload.size() < 4)
			return false;
		int32_t value = 0;
		memcpy(&value, payload.data(), 4);
		*out = value;
		return true;
	}
	if (type == B_UINT32_TYPE) {
		if (payload.size() < 4)
			return false;
		uint32_t value = 0;
		memcpy(&value, payload.data(), 4);
		*out = value;
		return true;
	}
	if (type == B_INT64_TYPE || type == B_UINT64_TYPE || type == B_OFF_T_TYPE) {
		if (payload.size() < 8)
			return false;
		int64_t value = 0;
		memcpy(&value, payload.data(), 8);
		*out = value;
		return true;
	}
	return false;
}

bool
glob_match(const char* pattern, const char* text)
{
	if (pattern[0] == '\0')
		return text[0] == '\0';
	if (pattern[0] == '*') {
		while (pattern[0] == '*')
			pattern++;
		if (pattern[0] == '\0')
			return true;
		for (const char* cursor = text;; cursor++) {
			if (glob_match(pattern, cursor))
				return true;
			if (cursor[0] == '\0')
				return false;
		}
	}
	if (pattern[0] == '?') {
		if (text[0] == '\0')
			return false;
		return glob_match(pattern + 1, text + 1);
	}
	if (pattern[0] == '[') {
		const char* end = strchr(pattern, ']');
		if (end != nullptr && end > pattern + 1) {
			if (text[0] == '\0')
				return false;
			bool found = false;
			for (const char* item = pattern + 1; item < end; item++) {
				if (item[0] == text[0])
					found = true;
			}
			if (!found)
				return false;
			return glob_match(end + 1, text + 1);
		}
	}
	if (pattern[0] != text[0])
		return false;
	return glob_match(pattern + 1, text + 1);
}

bool
compare_number(Expr::Cmp cmp, int64_t left, int64_t right)
{
	switch (cmp) {
		case Expr::Cmp::Eq: return left == right;
		case Expr::Cmp::Ne: return left != right;
		case Expr::Cmp::Lt: return left < right;
		case Expr::Cmp::Le: return left <= right;
		case Expr::Cmp::Gt: return left > right;
		case Expr::Cmp::Ge: return left >= right;
	}
	return false;
}

bool
compare_text(Expr::Cmp cmp, const std::string& stored, const std::string& pattern)
{
	if (cmp == Expr::Cmp::Eq)
		return glob_match(pattern.c_str(), stored.c_str());
	if (cmp == Expr::Cmp::Ne)
		return !glob_match(pattern.c_str(), stored.c_str());
	int order = strcmp(stored.c_str(), pattern.c_str());
	return compare_number(cmp, order, 0);
}

class Parser {
public:
	Parser(const char* text, size_t length)
		: text_(text), length_(length)
	{
	}

	std::unique_ptr<Expr> Parse()
	{
		std::unique_ptr<Expr> expr = parse_or();
		skip();
		if (!ok_ || expr == nullptr || index_ < length_)
			return nullptr;
		return expr;
	}

private:
	const char* text_;
	size_t length_;
	size_t index_ = 0;
	bool ok_ = true;

	void skip()
	{
		while (index_ < length_ && isspace(static_cast<unsigned char>(text_[index_])))
			index_++;
	}

	bool starts_with(const char* token)
	{
		size_t n = strlen(token);
		if (index_ + n > length_)
			return false;
		return memcmp(text_ + index_, token, n) == 0;
	}

	bool eat(const char* token)
	{
		skip();
		if (!starts_with(token))
			return false;
		index_ += strlen(token);
		return true;
	}

	static bool is_delim(char c)
	{
		return c == '\0' || isspace(static_cast<unsigned char>(c))
			|| c == ')' || c == '&' || c == '|' || c == '!'
			|| c == '=' || c == '<' || c == '>';
	}

	std::unique_ptr<Expr> parse_or()
	{
		std::unique_ptr<Expr> left = parse_and();
		if (left == nullptr)
			return nullptr;
		while (eat("||")) {
			auto node = std::make_unique<Expr>();
			node->kind = Expr::Kind::Or;
			node->left = std::move(left);
			node->right = parse_and();
			if (node->right == nullptr)
				return nullptr;
			left = std::move(node);
		}
		return left;
	}

	std::unique_ptr<Expr> parse_and()
	{
		std::unique_ptr<Expr> left = parse_unary();
		if (left == nullptr)
			return nullptr;
		while (eat("&&")) {
			auto node = std::make_unique<Expr>();
			node->kind = Expr::Kind::And;
			node->left = std::move(left);
			node->right = parse_unary();
			if (node->right == nullptr)
				return nullptr;
			left = std::move(node);
		}
		return left;
	}

	std::unique_ptr<Expr> parse_unary()
	{
		if (eat("!")) {
			auto node = std::make_unique<Expr>();
			node->kind = Expr::Kind::Not;
			node->left = parse_unary();
			if (node->left == nullptr)
				return nullptr;
			return node;
		}
		return parse_primary();
	}

	std::unique_ptr<Expr> parse_primary()
	{
		if (eat("(")) {
			std::unique_ptr<Expr> inner = parse_or();
			if (inner == nullptr || !eat(")"))
				return nullptr;
			return inner;
		}
		return parse_comparison();
	}

	std::string parse_token()
	{
		skip();
		size_t start = index_;
		while (index_ < length_ && !is_delim(text_[index_]))
			index_++;
		if (index_ == start) {
			ok_ = false;
			return std::string();
		}
		return std::string(text_ + start, index_ - start);
	}

	bool parse_value(Expr* expr)
	{
		skip();
		if (index_ >= length_)
			return false;
		if (text_[index_] == '"') {
			index_++;
			std::string value;
			while (index_ < length_ && text_[index_] != '"') {
				if (text_[index_] == '\\' && index_ + 1 < length_)
					index_++;
				value += text_[index_++];
			}
			if (index_ >= length_ || text_[index_] != '"')
				return false;
			index_++;
			expr->textual = true;
			expr->text = std::move(value);
			return true;
		}
		size_t start = index_;
		while (index_ < length_ && !is_delim(text_[index_]))
			index_++;
		if (index_ == start)
			return false;
		std::string token(text_ + start, index_ - start);
		if (token != "*" && token.find_first_not_of("-0123456789xXabcdefABCDEF") == std::string::npos
			&& token.find_first_of("0123456789") != std::string::npos) {
			char* end = nullptr;
			errno = 0;
			long long number = strtoll(token.c_str(), &end, 0);
			if (end != token.c_str() && end[0] == '\0' && errno == 0) {
				expr->textual = false;
				expr->number = static_cast<int64_t>(number);
				return true;
			}
		}
		expr->textual = true;
		expr->text = std::move(token);
		return true;
	}

	std::unique_ptr<Expr> parse_comparison()
	{
		std::string attr = parse_token();
		if (attr.empty())
			return nullptr;
		Expr::Cmp cmp;
		if (eat("=="))
			cmp = Expr::Cmp::Eq;
		else if (eat("!="))
			cmp = Expr::Cmp::Ne;
		else if (eat("<="))
			cmp = Expr::Cmp::Le;
		else if (eat(">="))
			cmp = Expr::Cmp::Ge;
		else if (eat("<"))
			cmp = Expr::Cmp::Lt;
		else if (eat(">"))
			cmp = Expr::Cmp::Gt;
		else if (eat("="))
			cmp = Expr::Cmp::Eq;
		else
			return nullptr;
		auto node = std::make_unique<Expr>();
		node->kind = Expr::Kind::Cmp;
		node->cmp = cmp;
		node->attr = std::move(attr);
		if (!parse_value(node.get()))
			return nullptr;
		return node;
	}
};

bool
eval_expr(const Expr& expr, const std::string& path, const std::string& name,
	const struct stat& st);

bool
eval_comparison(const Expr& expr, const std::string& path, const std::string& name,
	const struct stat& st)
{
	if (expr.attr == "name")
		return compare_text(expr.cmp, name, expr.textual ? expr.text : std::to_string(expr.number));
	if (expr.attr == "size") {
		if (expr.textual)
			return false;
		return compare_number(expr.cmp, static_cast<int64_t>(st.st_size), expr.number);
	}
	if (expr.attr == "last_modified") {
		if (expr.textual)
			return false;
		return compare_number(expr.cmp, static_cast<int64_t>(st.st_mtime), expr.number);
	}

	uint32 type = 0;
	std::string payload;
	if (!read_xattr(path, mangle_attribute(expr.attr.c_str()), &type, &payload))
		return false;
	int64_t number = 0;
	bool haveNumber = integer_payload(type, payload, &number);
	if (!expr.textual && haveNumber)
		return compare_number(expr.cmp, number, expr.number);
	if (expr.textual && (type == B_STRING_TYPE || type == B_MIME_STRING_TYPE
			|| !haveNumber))
		return compare_text(expr.cmp, payload_text(payload), expr.text);
	return false;
}

bool
eval_expr(const Expr& expr, const std::string& path, const std::string& name,
	const struct stat& st)
{
	switch (expr.kind) {
		case Expr::Kind::And:
			return eval_expr(*expr.left, path, name, st)
				&& eval_expr(*expr.right, path, name, st);
		case Expr::Kind::Or:
			return eval_expr(*expr.left, path, name, st)
				|| eval_expr(*expr.right, path, name, st);
		case Expr::Kind::Not:
			return !eval_expr(*expr.left, path, name, st);
		case Expr::Kind::Cmp:
			return eval_comparison(expr, path, name, st);
	}
	return false;
}

struct Frame {
	int fd = -1;
	std::string path;
	dev_t dev = 0;
	ino_t ino = 0;
	std::vector<char> buf;
	size_t off = 0;
	size_t len = 0;

	Frame() = default;
	Frame(const Frame&) = delete;
	Frame& operator=(const Frame&) = delete;
	Frame(Frame&& other) noexcept
		: fd(other.fd), path(std::move(other.path)), dev(other.dev), ino(other.ino),
		buf(std::move(other.buf)), off(other.off), len(other.len)
	{
		other.fd = -1;
	}
	Frame& operator=(Frame&& other) noexcept
	{
		if (this != &other) {
			if (fd >= 0)
				close(fd);
			fd = other.fd;
			other.fd = -1;
			path = std::move(other.path);
			dev = other.dev;
			ino = other.ino;
			buf = std::move(other.buf);
			off = other.off;
			len = other.len;
		}
		return *this;
	}
	~Frame()
	{
		if (fd >= 0)
			close(fd);
	}
};

std::string
child_path(const std::string& parent, const std::string& name)
{
	if (parent == "/")
		return "/" + name;
	return parent + "/" + name;
}

}  // namespace

struct QueryCursor::State {
	std::string root;
	dev_t device = 0;
	dev_t rootDev = 0;
	std::unique_ptr<Expr> expr;
	std::string query;
	std::vector<Frame> stack;
	bool pending = false;
	QueryHit pendingHit;
	bool snapshot = false;
	std::vector<QueryHit> hits;
	size_t index = 0;
	std::shared_ptr<void> retained;

	void close_stack()
	{
		stack.clear();
	}

	status_t open_root()
	{
		close_stack();
		int fd = open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (fd < 0)
			return B_ENTRY_NOT_FOUND;
		struct stat st;
		if (fstat(fd, &st) != 0) {
			close(fd);
			return B_ENTRY_NOT_FOUND;
		}
		rootDev = st.st_dev;
		remember_node(st.st_dev, st.st_ino, root);
		Frame frame;
		frame.fd = fd;
		frame.path = root;
		frame.dev = st.st_dev;
		frame.ino = st.st_ino;
		stack.push_back(std::move(frame));
		return B_OK;
	}

	bool next_entry(Frame& frame, std::string* name)
	{
		for (;;) {
			if (frame.off >= frame.len) {
				frame.buf.resize(8192);
				long n = syscall(SYS_getdents64, frame.fd, frame.buf.data(),
					frame.buf.size());
				if (n < 0) {
					if (errno == EINTR)
						continue;
					return false;
				}
				if (n == 0)
					return false;
				frame.off = 0;
				frame.len = static_cast<size_t>(n);
			}
			LinuxDirent ent;
			const char* p = frame.buf.data() + frame.off;
			const char* end = frame.buf.data() + frame.len;
			if (!parse_linux_dirent(p, end, &ent)) {
				frame.off = frame.len;
				continue;
			}
			frame.off += ent.reclen;
			*name = ent.name;
			if (*name != "." && *name != "..")
				return true;
		}
	}

	bool walk(QueryHit* hit)
	{
		while (!stack.empty()) {
			Frame& frame = stack.back();
			std::string name;
			if (!next_entry(frame, &name)) {
				stack.pop_back();
				continue;
			}
			struct stat st;
			if (fstatat(frame.fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0)
				continue;
			if (st.st_dev != rootDev)
				continue;
			std::string path = child_path(frame.path, name);
			bool matched = eval_expr(*expr, path, name, st);
			dev_t parentDev = frame.dev;
			ino_t parentIno = frame.ino;
			std::string parentPath = frame.path;
			int parentFd = frame.fd;
			if (S_ISDIR(st.st_mode) && stack.size() < 64) {
				int child = openat(parentFd, name.c_str(),
					O_RDONLY | O_DIRECTORY | O_CLOEXEC);
				if (child >= 0) {
					remember_node(st.st_dev, st.st_ino, path);
					Frame next;
					next.fd = child;
					next.path = path;
					next.dev = st.st_dev;
					next.ino = st.st_ino;
					stack.push_back(std::move(next));
				}
			}
			if (!matched)
				continue;
			remember_node(parentDev, parentIno, parentPath);
			hit->dev = st.st_dev;
			hit->pdev = parentDev;
			hit->ino = st.st_ino;
			hit->pino = parentIno;
			hit->name = std::move(name);
			(void)device;
			return true;
		}
		return false;
	}
};

QueryCursor::QueryCursor()
	: state_(std::make_unique<State>())
{
}

QueryCursor::~QueryCursor() = default;

status_t
QueryCursor::Init(const std::string& root, dev_t device, const char* query,
	size_t length)
{
	if (query == nullptr || length == 0 || root.empty())
		return B_BAD_VALUE;
	Parser parser(query, length);
	std::unique_ptr<Expr> expr = parser.Parse();
	if (expr == nullptr)
		return B_BAD_VALUE;
	state_->root = root;
	state_->device = device;
	state_->expr = std::move(expr);
	state_->query.assign(query, length);
	state_->pending = false;
	state_->snapshot = false;
	state_->hits.clear();
	state_->index = 0;
	return state_->open_root();
}

status_t
QueryCursor::InitHits(dev_t device, std::vector<QueryHit> hits)
{
	state_->snapshot = true;
	state_->device = device;
	state_->hits = std::move(hits);
	state_->index = 0;
	state_->pending = false;
	state_->expr.reset();
	state_->close_stack();
	return B_OK;
}

void
QueryCursor::Retain(std::shared_ptr<void> resource)
{
	state_->retained = std::move(resource);
}

bool
QueryCursor::Next(QueryHit* hit)
{
	if (hit == nullptr)
		return false;
	if (state_->pending) {
		*hit = std::move(state_->pendingHit);
		state_->pending = false;
		return true;
	}
	if (state_->snapshot) {
		if (state_->index >= state_->hits.size())
			return false;
		*hit = state_->hits[state_->index++];
		return true;
	}
	if (state_->expr != nullptr && state_->walk(hit))
		return true;
	if (state_->index >= state_->hits.size())
		return false;
	*hit = state_->hits[state_->index++];
	return true;
}

void
QueryCursor::PushBack(QueryHit hit)
{
	state_->pendingHit = std::move(hit);
	state_->pending = true;
}

void
QueryCursor::AppendHits(std::vector<QueryHit> hits)
{
	for (QueryHit& hit : hits)
		state_->hits.push_back(std::move(hit));
}

void
QueryCursor::Rewind()
{
	state_->pending = false;
	state_->index = 0;
	if (state_->snapshot)
		return;
	if (state_->expr != nullptr)
		state_->open_root();
}

namespace {

bool
take_document_hits(const char* query, size_t length, std::vector<QueryHit>* hits)
{
	hits->clear();
	if (SessionUserName().empty())
		return false;
	DocumentQuery parts;
	if (!document_query_parts(query, length, &parts))
		return false;
	if (vfs_collect_document_query(parts.op, parts.attr, parts.value, hits) != B_OK) {
		hits->clear();
		return false;
	}
	return true;
}

}  // namespace

void
set_query_scan_root(const char* path)
{
	std::lock_guard<std::mutex> guard(gRootLock);
	if (path == nullptr) {
		gRootSet = false;
		gScanRoot.clear();
		return;
	}
	gRootSet = true;
	gScanRoot = path;
}

int
open_scanned_query(dev_t device, const char* query, size_t length)
{
	if (device == vfs_node_dev()) {
		if (query == nullptr || length == 0)
			return B_BAD_VALUE;
		std::vector<QueryHit> hits;
		take_document_hits(query, length, &hits);
		auto cursor = std::make_shared<QueryCursor>();
		cursor->InitHits(device, std::move(hits));
		return add_query(std::move(cursor), std::string(query, length), device);
	}
	std::string root;
	{
		std::lock_guard<std::mutex> guard(gRootLock);
		if (gRootSet)
			root = gScanRoot;
	}
	if (root.empty()) {
		/* Host tests set this so a query does not walk the machine's
		 * root filesystem. The guest leaves it unset and scans the volume. */
		const char* limited = getenv("KANSO_QUERY_SCAN_ROOT");
		if (limited != nullptr && limited[0] != '\0')
			root = limited;
	}
	if (root.empty()) {
		std::vector<ListedVolume> volumes;
		if (!list_unique_volumes(&volumes))
			return B_ERROR;
		for (const ListedVolume& volume : volumes) {
			if (volume.dev == device) {
				root = volume.point;
				break;
			}
		}
	}
	if (root.empty())
		return B_ENTRY_NOT_FOUND;
	auto cursor = std::make_shared<QueryCursor>();
	status_t status = cursor->Init(root, device, query, length);
	if (status != B_OK)
		return status;
	std::vector<QueryHit> extra;
	if (take_document_hits(query, length, &extra))
		cursor->AppendHits(std::move(extra));
	return add_query(std::move(cursor), root, device);
}

}  // namespace fs
}  // namespace kanso
