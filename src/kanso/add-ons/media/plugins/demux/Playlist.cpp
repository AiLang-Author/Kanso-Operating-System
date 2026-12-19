#include "Playlist.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <new>
#include <string>
#include <utility>
#include <vector>

namespace {

const off_t kPlaylistCap = 1024 * 1024;

struct Piece {
	std::string path;
	off_t offset;
	off_t length;
};

std::string trim_copy(const std::string& in)
{
	size_t begin = 0;
	while (begin < in.size()
		&& (in[begin] == ' ' || in[begin] == '\t' || in[begin] == '\r'))
		begin++;
	size_t end = in.size();
	while (end > begin
		&& (in[end - 1] == ' ' || in[end - 1] == '\t' || in[end - 1] == '\r'))
		end--;
	return in.substr(begin, end - begin);
}

std::vector<std::string> split_lines(const std::string& text)
{
	std::vector<std::string> lines;
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find('\n', at);
		if (end == std::string::npos)
			end = text.size();
		lines.push_back(trim_copy(text.substr(at, end - at)));
		if (end == text.size())
			break;
		at = end + 1;
	}
	return lines;
}

std::string directory_of(const std::string& path)
{
	size_t slash = path.rfind('/');
	if (slash == std::string::npos)
		return std::string();
	return path.substr(0, slash + 1);
}

bool quoted_attr(const std::string& line, const char* key, std::string* value)
{
	std::string pat = std::string(key) + "=\"";
	size_t at = line.find(pat);
	if (at == std::string::npos)
		return false;
	at += pat.size();
	size_t end = line.find('"', at);
	if (end == std::string::npos)
		return false;
	*value = line.substr(at, end - at);
	return true;
}

// "length@offset". An omitted offset would continue the previous range.
// These playlists always include the offset, and guessing the continuation
// is how a segment gets sliced at the wrong byte.
bool parse_range(const std::string& spec, off_t* length, off_t* offset)
{
	char* end = NULL;
	long long n = strtoll(spec.c_str(), &end, 10);
	if (end == spec.c_str() || n < 0)
		return false;
	if (*end != '@')
		return false;
	char* end2 = NULL;
	long long o = strtoll(end + 1, &end2, 10);
	if (end2 == end + 1 || o < 0 || *end2 != '\0')
		return false;
	*length = static_cast<off_t>(n);
	*offset = static_cast<off_t>(o);
	return true;
}

bool resolve_uri(const std::string& playlist_path, const std::string& uri_in,
	std::string* out, std::string* error)
{
	std::string uri = trim_copy(uri_in);
	if (uri.empty()) {
		*error = "empty segment uri";
		return false;
	}
	if (uri.compare(0, 7, "file://") == 0) {
		std::string rest = uri.substr(7);
		if (rest.compare(0, 10, "localhost/") == 0)
			rest = rest.substr(9);
		if (rest.empty() || rest[0] != '/') {
			*error = "unsupported file uri " + uri;
			return false;
		}
		*out = rest;
		return true;
	}
	if (uri.find("://") != std::string::npos) {
		*error = "remote uri " + uri;
		return false;
	}
	if (uri[0] == '/')
		*out = uri;
	else
		*out = directory_of(playlist_path) + uri;
	return true;
}

bool read_file_cap(const std::string& path, std::string* out)
{
	int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
		::close(fd);
		return false;
	}
	off_t n = st.st_size;
	if (n > kPlaylistCap)
		n = kPlaylistCap;
	out->assign(static_cast<size_t>(n), '\0');
	size_t filled = 0;
	while (filled < static_cast<size_t>(n)) {
		ssize_t got = ::read(fd, &(*out)[filled],
			static_cast<size_t>(n) - filled);
		if (got < 0) {
			::close(fd);
			return false;
		}
		if (got == 0)
			break;
		filled += static_cast<size_t>(got);
	}
	::close(fd);
	out->resize(filled);
	return true;
}

bool parse_media(const std::vector<std::string>& lines,
	const std::string& playlist_path, std::vector<Piece>* pieces,
	std::string* error)
{
	std::string map_path;
	off_t map_off = 0;
	off_t map_len = -1;
	bool map_pending = false;
	bool have_range = false;
	off_t range_off = 0;
	off_t range_len = -1;

	for (size_t i = 0; i < lines.size(); i++) {
		const std::string& line = lines[i];
		if (line.empty())
			continue;
		if (line.compare(0, 11, "#EXT-X-KEY:") == 0) {
			if (line.find("METHOD=NONE") == std::string::npos) {
				*error = "encrypted playlist";
				return false;
			}
			continue;
		}
		if (line.compare(0, 11, "#EXT-X-MAP:") == 0) {
			std::string uri;
			if (!quoted_attr(line, "URI", &uri)) {
				*error = "map missing URI";
				return false;
			}
			if (!resolve_uri(playlist_path, uri, &map_path, error))
				return false;
			map_off = 0;
			map_len = -1;
			std::string range;
			if (quoted_attr(line, "BYTERANGE", &range)
				&& !parse_range(range, &map_len, &map_off)) {
				*error = "bad map byterange";
				return false;
			}
			map_pending = true;
			continue;
		}
		if (line.compare(0, 17, "#EXT-X-BYTERANGE:") == 0) {
			if (!parse_range(line.substr(17), &range_len, &range_off)) {
				*error = "bad byterange";
				return false;
			}
			have_range = true;
			continue;
		}
		if (line[0] == '#')
			continue;
		std::string resolved;
		if (!resolve_uri(playlist_path, line, &resolved, error))
			return false;
		if (map_pending) {
			Piece map;
			map.path = map_path;
			map.offset = map_off;
			map.length = map_len;
			pieces->push_back(map);
			map_pending = false;
		}
		Piece seg;
		seg.path = resolved;
		if (have_range) {
			seg.offset = range_off;
			seg.length = range_len;
			have_range = false;
		} else {
			seg.offset = 0;
			seg.length = -1;
		}
		pieces->push_back(seg);
	}
	if (pieces->empty()) {
		*error = "playlist has no segments";
		return false;
	}
	return true;
}

bool load_playlist(const std::string& text, const std::string& playlist_path,
	bool allow_master, std::vector<Piece>* pieces, std::string* error)
{
	std::vector<std::string> lines = split_lines(text);
	bool stream_inf = false;
	bool extinf = false;
	for (size_t i = 0; i < lines.size(); i++) {
		if (lines[i].compare(0, 17, "#EXT-X-STREAM-INF") == 0)
			stream_inf = true;
		if (lines[i].compare(0, 7, "#EXTINF") == 0)
			extinf = true;
	}
	if (allow_master && stream_inf && !extinf) {
		bool want = false;
		for (size_t i = 0; i < lines.size(); i++) {
			if (lines[i].compare(0, 17, "#EXT-X-STREAM-INF") == 0) {
				want = true;
				continue;
			}
			if (!want || lines[i].empty() || lines[i][0] == '#')
				continue;
			std::string variant;
			if (!resolve_uri(playlist_path, lines[i], &variant, error))
				return false;
			std::string nested;
			if (!read_file_cap(variant, &nested)) {
				*error = "cannot read variant " + variant;
				return false;
			}
			return load_playlist(nested, variant, false, pieces, error);
		}
		*error = "master playlist has no variant";
		return false;
	}
	return parse_media(lines, playlist_path, pieces, error);
}

class ConcatIO : public BPositionIO {
public:
	ConcatIO()
		:
		total(0),
		pos(0)
	{
	}

	virtual ~ConcatIO()
	{
		for (size_t i = 0; i < maps.size(); i++) {
			if (maps[i].data != NULL && maps[i].size > 0)
				munmap(maps[i].data, maps[i].size);
		}
	}

	bool add(const std::string& path, off_t offset, off_t length,
		std::string* error)
	{
		int index = -1;
		for (size_t i = 0; i < map_paths.size(); i++) {
			if (map_paths[i] == path) {
				index = static_cast<int>(i);
				break;
			}
		}
		if (index < 0) {
			Map map;
			map.data = NULL;
			map.size = 0;
			if (!map_file(path, &map, error))
				return false;
			maps.push_back(map);
			map_paths.push_back(path);
			index = static_cast<int>(maps.size() - 1);
		}
		Map& map = maps[static_cast<size_t>(index)];
		if (offset < 0 || static_cast<size_t>(offset) > map.size) {
			*error = "range past end of " + path;
			return false;
		}
		size_t avail = map.size - static_cast<size_t>(offset);
		size_t n = avail;
		if (length >= 0) {
			if (static_cast<size_t>(length) > avail) {
				*error = "range past end of " + path;
				return false;
			}
			n = static_cast<size_t>(length);
		}
		if (n == 0)
			return true;
		Span span;
		span.data = map.data + offset;
		span.size = n;
		span.start = total;
		spans.push_back(span);
		total += static_cast<off_t>(n);
		return true;
	}

	off_t Total() const
	{
		return total;
	}

	virtual ssize_t ReadAt(off_t position, void* buffer, size_t size)
	{
		if (buffer == NULL || position < 0)
			return B_BAD_VALUE;
		if (position >= total || size == 0)
			return 0;
		uint8* out = static_cast<uint8*>(buffer);
		size_t filled = 0;
		for (size_t i = 0; i < spans.size() && filled < size; i++) {
			off_t span_end = spans[i].start + static_cast<off_t>(spans[i].size);
			if (position >= span_end)
				continue;
			if (position < spans[i].start)
				break;
			size_t local = static_cast<size_t>(position - spans[i].start);
			size_t n = spans[i].size - local;
			if (n > size - filled)
				n = size - filled;
			memcpy(out + filled, spans[i].data + local, n);
			filled += n;
			position += static_cast<off_t>(n);
		}
		return static_cast<ssize_t>(filled);
	}

	virtual ssize_t WriteAt(off_t position, const void* buffer, size_t size)
	{
		(void)position;
		(void)buffer;
		(void)size;
		return B_NOT_ALLOWED;
	}

	virtual off_t Seek(off_t position, uint32 seekMode)
	{
		off_t next = pos;
		if (seekMode == SEEK_SET)
			next = position;
		else if (seekMode == SEEK_CUR)
			next = pos + position;
		else if (seekMode == SEEK_END)
			next = total + position;
		else
			return B_BAD_VALUE;
		pos = next;
		return pos;
	}

	virtual off_t Position() const
	{
		return pos;
	}

	virtual status_t GetSize(off_t* size) const
	{
		if (size == NULL)
			return B_BAD_VALUE;
		*size = total;
		return B_OK;
	}

private:
	struct Map {
		uint8* data;
		size_t size;
	};
	struct Span {
		const uint8* data;
		size_t size;
		off_t start;
	};

	static bool map_file(const std::string& path, Map* map, std::string* error)
	{
		int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
		if (fd < 0) {
			*error = "cannot open " + path;
			return false;
		}
		struct stat st;
		if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
			::close(fd);
			*error = "cannot stat " + path;
			return false;
		}
		map->size = static_cast<size_t>(st.st_size);
		map->data = NULL;
		if (map->size == 0) {
			::close(fd);
			return true;
		}
		void* mapped = mmap(NULL, map->size, PROT_READ, MAP_PRIVATE, fd, 0);
		::close(fd);
		if (mapped == MAP_FAILED) {
			*error = "cannot map " + path;
			map->data = NULL;
			map->size = 0;
			return false;
		}
		map->data = static_cast<uint8*>(mapped);
		return true;
	}

	std::vector<Map> maps;
	std::vector<std::string> map_paths;
	std::vector<Span> spans;
	off_t total;
	off_t pos;
};

bool starts_playlist(const uint8* bytes, ssize_t n)
{
	ssize_t at = 0;
	if (n >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf)
		at = 3;
	const char* sig = "#EXTM3U";
	if (n - at < 7)
		return false;
	return memcmp(bytes + at, sig, 7) == 0;
}

}

BPositionIO* kanso_open_playlist(BPositionIO* source, const char* path,
	status_t* error)
{
	if (error == NULL)
		return NULL;
	*error = B_OK;
	if (source == NULL)
		return NULL;
	uint8 head[16];
	ssize_t n = source->ReadAt(0, head, sizeof(head));
	if (n < 7 || !starts_playlist(head, n))
		return NULL;

	off_t size = 0;
	if (source->GetSize(&size) != B_OK || size < 7) {
		*error = B_ERROR;
		return NULL;
	}
	if (size > kPlaylistCap)
		size = kPlaylistCap;
	std::string text(static_cast<size_t>(size), '\0');
	ssize_t got = source->ReadAt(0, &text[0], static_cast<size_t>(size));
	if (got < 7) {
		*error = B_ERROR;
		return NULL;
	}
	text.resize(static_cast<size_t>(got));
	if (text.find("#EXT-X-") == std::string::npos
		&& text.find("#EXTINF") == std::string::npos)
		return NULL;
	if (path == NULL || path[0] == '\0') {
		fprintf(stderr, "kanso demux: playlist has no file path\n");
		*error = B_ERROR;
		return NULL;
	}

	std::vector<Piece> pieces;
	std::string why;
	if (!load_playlist(text, path, true, &pieces, &why)) {
		fprintf(stderr, "kanso demux: playlist %s: %s\n", path, why.c_str());
		*error = B_ERROR;
		return NULL;
	}
	ConcatIO* io = new(std::nothrow) ConcatIO();
	if (io == NULL) {
		*error = B_NO_MEMORY;
		return NULL;
	}
	for (size_t i = 0; i < pieces.size(); i++) {
		if (!io->add(pieces[i].path, pieces[i].offset, pieces[i].length, &why)) {
			fprintf(stderr, "kanso demux: playlist %s: %s\n", path, why.c_str());
			delete io;
			*error = B_ERROR;
			return NULL;
		}
	}
	if (io->Total() <= 0) {
		delete io;
		fprintf(stderr, "kanso demux: playlist %s: empty\n", path);
		*error = B_ERROR;
		return NULL;
	}
	fprintf(stderr, "kanso demux: playlist %zu pieces, %lld bytes\n",
		pieces.size(), static_cast<long long>(io->Total()));
	return io;
}
