#include "kpac_internal.h"

#include <string.h>

#include <map>
#include <new>
#include <string>
#include <vector>

namespace {

struct IndexEnt {
	uint32_t offset;
	uint32_t size;
};

uint32_t
checksum(const uint8_t *data, size_t size)
{
	uint32_t sum = 0;
	size_t i = 0;
	while (i < size) {
		uint32_t word = 0;
		size_t n = size - i;
		if (n > 4)
			n = 4;
		for (size_t b = 0; b < n; b++)
			word = (word << 8) | data[i + b];
		sum += word;
		i += n;
	}
	return sum;
}

uint32_t
align_up(uint32_t n, uint32_t a)
{
	return ((n + a - 1) / a) * a;
}

bool
load_u32_at(const uint8_t *base, size_t size, uint32_t off, uint32_t &v)
{
	if ((uint64_t)off + 4 > size)
		return false;
	v = kpac_load_u32(base + off);
	return true;
}

bool
emitted_name(const std::string &name)
{
	return name == "BEOS:APP_SIG" || name == "BEOS:ICON"
		|| name == "BEOS:APP_FLAGS" || name == "BEOS:APP_VERSION"
		|| name == "BEOS:MINI_ICON" || name == "BEOS:L:STD_ICON"
		|| name == "BEOS:M:STD_ICON";
}

kpac_status
emit_line(FILE *out, const char *member, const std::string &name,
	uint32_t type, const std::vector<uint8_t> &value)
{
	std::string hex;
	kpac_hex_encode(value.data(), value.size(), hex);
	if (fprintf(out, "attr\t%s\t%s\t%08x\t%s\n", member, name.c_str(), type,
			hex.c_str()) < 0)
		return KPAC_ERR_IO;
	return KPAC_OK;
}

kpac_status
parse_info(const uint8_t *container, size_t csize, const uint8_t *table,
	size_t table_size, const std::vector<IndexEnt> &entries, const char *member,
	FILE *out)
{
	if (table_size < 8)
		return KPAC_ERR_FORMAT;
	uint32_t file_sum = kpac_load_u32(table + table_size - 8);
	uint32_t term = kpac_load_u32(table + table_size - 4);
	const uint8_t *data_end = table + table_size;
	if (term == 0) {
		data_end = table + table_size - 8;
		if (checksum(table, (size_t)(data_end - table)) != file_sum)
			return KPAC_ERR_FORMAT;
	}
	const uint8_t *cur = table;
	/* A prefix with no separator is not an empty table. */
	if (cur == data_end)
		return KPAC_ERR_FORMAT;
	if ((size_t)(data_end - cur) == 8
		&& kpac_load_u32(cur) == 0xffffffffu
		&& kpac_load_u32(cur + 4) == 0xffffffffu)
		return KPAC_OK;
	std::vector<char> seen(entries.size(), 0);
	std::map<std::string, int> emitted;
	while (cur < data_end) {
		if ((size_t)(data_end - cur) < 4)
			return KPAC_ERR_FORMAT;
		uint32_t type = kpac_load_u32(cur);
		cur += 4;
		for (;;) {
			if ((size_t)(data_end - cur) < 10)
				return KPAC_ERR_FORMAT;
			int32_t index = (int32_t)kpac_load_u32(cur + 4);
			uint16_t name_size = kpac_load_u16(cur + 8);
			cur += 10;
			if ((size_t)name_size > (size_t)(data_end - cur))
				return KPAC_ERR_FORMAT;
			const uint8_t *name_bytes = cur;
			cur += name_size;
			if (index < 1 || (uint32_t)index > entries.size())
				return KPAC_ERR_FORMAT;
			if (seen[(size_t)index - 1])
				return KPAC_ERR_FORMAT;
			seen[(size_t)index - 1] = 1;
			size_t len = name_size;
			if (len > 0 && name_bytes[len - 1] == 0)
				len--;
			bool skip = len == 0;
			if (!skip) {
				for (size_t i = 0; i < len; i++) {
					if (name_bytes[i] == 0)
						return KPAC_ERR_FORMAT;
				}
			}
			std::string name;
			if (!skip)
				name.assign(reinterpret_cast<const char *>(name_bytes), len);
			if ((size_t)(data_end - cur) < 8)
				return KPAC_ERR_FORMAT;
			uint32_t s1 = kpac_load_u32(cur);
			uint32_t s2 = kpac_load_u32(cur + 4);
			bool end_block = s1 == 0xffffffffu && s2 == 0xffffffffu;
			if (end_block)
				cur += 8;
			if (!skip && emitted_name(name)) {
				if (emitted.count(name))
					return KPAC_ERR_FORMAT;
				const IndexEnt &ent = entries[(size_t)index - 1];
				if ((uint64_t)ent.offset + ent.size > csize)
					return KPAC_ERR_FORMAT;
				std::vector<uint8_t> value(container + ent.offset,
					container + ent.offset + ent.size);
				if (name == "BEOS:APP_SIG" && !value.empty()
					&& value.back() == 0)
					value.pop_back();
				if (value.size() > kKpacMaxAttrValue)
					return KPAC_ERR_FORMAT;
				emitted[name] = 1;
				kpac_status st = emit_line(out, member, name, type, value);
				if (st != KPAC_OK)
					return st;
			}
			if (end_block)
				break;
		}
	}
	if (cur != data_end)
		return KPAC_ERR_FORMAT;
	return KPAC_OK;
}

kpac_status
kpac_rsrc_impl(const char *rsrc_path, const char *member, FILE *out)
{
	if (rsrc_path == nullptr || member == nullptr || out == nullptr)
		return KPAC_ERR_USAGE;
	if (!kpac_path_ok(member))
		return KPAC_ERR_USAGE;
	std::vector<uint8_t> file;
	kpac_status st = kpac_read_whole(rsrc_path, file, kKpacMaxFile,
		KPAC_ERR_FORMAT);
	if (st != KPAC_OK)
		return st;
	if (file.size() < 4)
		return KPAC_ERR_FORMAT;
	size_t base = 0;
	if (file[0] == 0x52 && file[1] == 0x53 && file[2] == 0 && file[3] == 0)
		base = 4;
	else if (!(file[0] == 0x00 && file[1] == 0x10 && file[2] == 0x4f
			&& file[3] == 0x44))
		return KPAC_ERR_FORMAT;
	if (file.size() < base)
		return KPAC_ERR_FORMAT;
	const uint8_t *container = file.data() + base;
	size_t csize = file.size() - base;
	if (csize < 68)
		return KPAC_ERR_FORMAT;
	uint32_t magic = 0;
	uint32_t count = 0;
	uint32_t index_off = 0;
	uint32_t admin = 0;
	if (!load_u32_at(container, csize, 0, magic)
		|| !load_u32_at(container, csize, 4, count)
		|| !load_u32_at(container, csize, 8, index_off)
		|| !load_u32_at(container, csize, 12, admin))
		return KPAC_ERR_FORMAT;
	if (magic != 0x444f1000)
		return KPAC_ERR_FORMAT;
	if (count > 10000)
		return KPAC_ERR_FORMAT;
	if (index_off != 0x44)
		return KPAC_ERR_FORMAT;
	uint32_t index_size = align_up(132u + 12u * count, 0x600u);
	if (admin != 0x44u + index_size)
		return KPAC_ERR_FORMAT;
	if (csize < 200)
		return KPAC_ERR_FORMAT;
	uint32_t h0 = 0;
	uint32_t h1 = 0;
	uint32_t h3 = 0;
	uint32_t h4 = 0;
	uint32_t info_off = 0;
	uint32_t info_size = 0;
	if (!load_u32_at(container, csize, 0x44, h0)
		|| !load_u32_at(container, csize, 0x48, h1)
		|| !load_u32_at(container, csize, 0x50, h3)
		|| !load_u32_at(container, csize, 0x54, h4)
		|| !load_u32_at(container, csize, 0x44 + 120, info_off)
		|| !load_u32_at(container, csize, 0x44 + 124, info_size))
		return KPAC_ERR_FORMAT;
	if (h0 != 0x44 || h1 != index_size || h3 != 0x44u + index_size
		|| h4 != 0x168)
		return KPAC_ERR_FORMAT;
	if ((uint64_t)info_off + info_size > csize)
		return KPAC_ERR_FORMAT;
	uint64_t entries_end = 200ull + 12ull * count;
	if (entries_end > csize)
		return KPAC_ERR_FORMAT;
	std::vector<IndexEnt> entries(count);
	for (uint32_t i = 0; i < count; i++) {
		uint32_t off = 200u + 12u * i;
		uint32_t data_off = 0;
		uint32_t data_size = 0;
		if (!load_u32_at(container, csize, off, data_off)
			|| !load_u32_at(container, csize, off + 4, data_size))
			return KPAC_ERR_FORMAT;
		if ((uint64_t)data_off + data_size > csize)
			return KPAC_ERR_FORMAT;
		entries[i].offset = data_off;
		entries[i].size = data_size;
	}
	return parse_info(container, csize, container + info_off, info_size,
		entries, member, out);
}

}

extern "C" kpac_status
kpac_rsrc_attrs(const char *rsrc_path, const char *member, FILE *out)
{
	try {
		return kpac_rsrc_impl(rsrc_path, member, out);
	} catch (const std::bad_alloc &) {
		return KPAC_ERR_IO;
	}
}
