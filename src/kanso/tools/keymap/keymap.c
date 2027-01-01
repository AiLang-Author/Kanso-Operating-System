/*
 * Compile a Haiku text keymap into the binary key_map BKeymap::SetTo reads.
 * The bytes match src/bin/keymap on Haiku: big-endian key_map, then a
 * big-endian chars size, then the chars blob (length byte, then bytes).
 *
 * Quoted characters follow that tool's sscanf("'%s'") rules. A quoted
 * space is stored as ASCII 32. '\'', '\\' and 0xNNNN UTF-8 stay as they
 * are. Dead-key tables only accept Haiku's exact names, so
 * "CapsLock-Shift-Option" is left unset the same way the original is.
 *
 * Usage:
 *   keymap -c <text.keymap> -o <binary.keymap>
 *   keymap -n <binary.keymap> <haiku-key>   (prints normal and shift)
 */
#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHARS_MAX 10000
#define KEYMAP_WORDS 1331
#define KEYMAP_BYTES (KEYMAP_WORDS * 4)

enum {
	MAP_NORMAL = 0,
	MAP_SHIFT,
	MAP_CONTROL,
	MAP_OPTION,
	MAP_OPTION_SHIFT,
	MAP_CAPS,
	MAP_CAPS_SHIFT,
	MAP_OPTION_CAPS,
	MAP_OPTION_CAPS_SHIFT,
	MAP_COUNT
};

enum {
	DEAD_ACUTE = 0,
	DEAD_GRAVE,
	DEAD_CIRCUMFLEX,
	DEAD_DIERESIS,
	DEAD_TILDE,
	DEAD_COUNT
};

static const int kMapBase[MAP_COUNT] = {
	14 + 8 * 128, /* normal */
	14 + 7 * 128, /* shift */
	14 + 0 * 128, /* control */
	14 + 4 * 128, /* option */
	14 + 3 * 128, /* option_shift */
	14 + 6 * 128, /* caps */
	14 + 5 * 128, /* caps_shift */
	14 + 2 * 128, /* option_caps */
	14 + 1 * 128  /* option_caps_shift */
};

static const int kDeadBase[DEAD_COUNT] = {
	14 + 9 * 128,             /* acute */
	14 + 9 * 128 + 32,        /* grave */
	14 + 9 * 128 + 64,        /* circumflex */
	14 + 9 * 128 + 96,        /* dieresis */
	14 + 9 * 128 + 128        /* tilde */
};

static const int kTableWord[DEAD_COUNT] = {
	1326, 1327, 1328, 1329, 1330
};

enum {
	B_CONTROL_TABLE = 0x00000001,
	B_OPTION_CAPS_SHIFT_TABLE = 0x00000002,
	B_OPTION_CAPS_TABLE = 0x00000004,
	B_OPTION_SHIFT_TABLE = 0x00000008,
	B_OPTION_TABLE = 0x00000010,
	B_CAPS_SHIFT_TABLE = 0x00000020,
	B_CAPS_TABLE = 0x00000040,
	B_SHIFT_TABLE = 0x00000080,
	B_NORMAL_TABLE = 0x00000100,
	B_CAPS_LOCK = 0x00000008,
	B_SCROLL_LOCK = 0x00000010,
	B_NUM_LOCK = 0x00000020
};

struct keymap {
	uint32_t words[KEYMAP_WORDS];
	char chars[CHARS_MAX];
	int offset;
	int dead_n[DEAD_COUNT];
};

static void
die(const char *msg)
{
	fprintf(stderr, "keymap: %s\n", msg);
	exit(1);
}

static int
next_token(const char **pp, char *out, size_t cap)
{
	const char *p = *pp;
	while (*p != '\0' && isspace((unsigned char)*p))
		p++;
	if (*p == '\0') {
		*pp = p;
		return 0;
	}
	const char *start = p;
	if (*p == '\'') {
		p++;
		while (*p != '\0') {
			if (*p == '\\' && p[1] != '\0') {
				p += 2;
				continue;
			}
			if (*p == '\'') {
				p++;
				break;
			}
			p++;
		}
	} else {
		while (*p != '\0' && !isspace((unsigned char)*p))
			p++;
	}
	size_t n = (size_t)(p - start);
	if (n + 1 > cap)
		die("token too long");
	memcpy(out, start, n);
	out[n] = '\0';
	*pp = p;
	return 1;
}

static int
parse_u32(const char *tok, uint32_t *out)
{
	char *end = NULL;
	unsigned long v;
	if (tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X'))
		v = strtoul(tok, &end, 16);
	else
		v = strtoul(tok, &end, 10);
	if (end == tok || *end != '\0')
		return 0;
	*out = (uint32_t)v;
	return 1;
}

/* Haiku keymap _ComputeChars, including the sscanf("'%s'") space rule. */
static void
compute_chars(struct keymap *map, const char *tok)
{
	if (map->offset + 8 >= CHARS_MAX)
		die("chars table full");
	char *dest = &map->chars[map->offset + 1];
	uint32_t length = 0;
	if (strcmp(tok, "''") == 0) {
		length = 0;
	} else if (tok[0] == '\'') {
		const char *s = tok + 1;
		while (*s == ' ' || *s == '\t')
			s++;
		if (*s == '\0') {
			length = 0;
		} else if (*s == '\\' && s[1] != '\0') {
			dest[0] = s[1];
			length = 1;
		} else if (*s == '\'') {
			dest[0] = ' ';
			length = 1;
		} else {
			dest[0] = *s;
			length = 1;
		}
	} else if (tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X')) {
		const char *hex = tok + 2;
		size_t hexlen = 0;
		while (isxdigit((unsigned char)hex[hexlen]))
			hexlen++;
		length = (uint32_t)(hexlen / 2);
		if (map->offset + 1 + (int)length >= CHARS_MAX)
			die("chars table full");
		for (uint32_t j = 0; j < length; j++) {
			unsigned int byte = 0;
			if (sscanf(hex + 2 * j, "%02x", &byte) != 1)
				die("bad hex character");
			dest[j] = (char)byte;
		}
	}
	map->chars[map->offset] = (char)length;
	map->offset += (int)length + 1;
}

static uint32_t
table_bit(const char *name)
{
	if (strcmp(name, "Normal") == 0)
		return B_NORMAL_TABLE;
	if (strcmp(name, "Shift") == 0)
		return B_SHIFT_TABLE;
	if (strcmp(name, "Control") == 0)
		return B_CONTROL_TABLE;
	if (strcmp(name, "Option") == 0)
		return B_OPTION_TABLE;
	if (strcmp(name, "Option-Shift") == 0)
		return B_OPTION_SHIFT_TABLE;
	if (strcmp(name, "CapsLock") == 0)
		return B_CAPS_TABLE;
	if (strcmp(name, "CapsLock-Shift") == 0)
		return B_CAPS_SHIFT_TABLE;
	if (strcmp(name, "CapsLock-Option") == 0)
		return B_OPTION_CAPS_TABLE;
	if (strcmp(name, "CapsLock-Option-Shift") == 0)
		return B_OPTION_CAPS_SHIFT_TABLE;
	return 0;
}

static int
dead_index(const char *word)
{
	if (strcmp(word, "Acute") == 0)
		return DEAD_ACUTE;
	if (strcmp(word, "Grave") == 0)
		return DEAD_GRAVE;
	if (strcmp(word, "Circumflex") == 0)
		return DEAD_CIRCUMFLEX;
	if (strcmp(word, "Diaeresis") == 0)
		return DEAD_DIERESIS;
	if (strcmp(word, "Tilde") == 0)
		return DEAD_TILDE;
	return -1;
}

static void
set_modifier(struct keymap *map, const char *name, uint32_t value)
{
	int slot = -1;
	if (strcmp(name, "Version") == 0)
		slot = 0;
	else if (strcmp(name, "CapsLock") == 0)
		slot = 1;
	else if (strcmp(name, "ScrollLock") == 0)
		slot = 2;
	else if (strcmp(name, "NumLock") == 0)
		slot = 3;
	else if (strcmp(name, "LShift") == 0)
		slot = 4;
	else if (strcmp(name, "RShift") == 0)
		slot = 5;
	else if (strcmp(name, "LCommand") == 0)
		slot = 6;
	else if (strcmp(name, "RCommand") == 0)
		slot = 7;
	else if (strcmp(name, "LControl") == 0)
		slot = 8;
	else if (strcmp(name, "RControl") == 0)
		slot = 9;
	else if (strcmp(name, "LOption") == 0)
		slot = 10;
	else if (strcmp(name, "ROption") == 0)
		slot = 11;
	else if (strcmp(name, "Menu") == 0)
		slot = 12;
	if (slot >= 0)
		map->words[slot] = value;
}

static void
add_lock(struct keymap *map, const char *name)
{
	if (strcmp(name, "CapsLock") == 0)
		map->words[13] |= B_CAPS_LOCK;
	else if (strcmp(name, "NumLock") == 0)
		map->words[13] |= B_NUM_LOCK;
	else if (strcmp(name, "ScrollLock") == 0)
		map->words[13] |= B_SCROLL_LOCK;
}

static void
parse_line(struct keymap *map, const char *line)
{
	char tok[128];
	const char *p = line;
	if (!next_token(&p, tok, sizeof(tok)))
		return;
	if (tok[0] == '#')
		return;
	if (strcmp(tok, "=") == 0)
		return;

	if (strcmp(tok, "Key") == 0) {
		char keytok[128];
		if (!next_token(&p, keytok, sizeof(keytok)))
			die("Key line has no code");
		uint32_t key = 0;
		if (!parse_u32(keytok, &key) || key > 127)
			die("Key code out of range");
		if (!next_token(&p, tok, sizeof(tok)) || strcmp(tok, "=") != 0)
			die("Key line has no =");
		/* Haiku's matcher wants nine separated columns. A glued token
		   such as 0xccb1ccb1'H' fails that match and the line is skipped. */
		char cols[MAP_COUNT][128];
		int got = 0;
		while (got < MAP_COUNT && next_token(&p, cols[got], sizeof(cols[got])))
			got++;
		if (got < MAP_COUNT) {
			fprintf(stderr, "keymap: skipping short Key 0x%02x line\n", key);
			return;
		}
		for (int col = 0; col < MAP_COUNT; col++) {
			map->words[kMapBase[col] + (int)key] = (uint32_t)map->offset;
			compute_chars(map, cols[col]);
		}
		return;
	}

	size_t tlen = strlen(tok);
	if (tlen > 3 && strcmp(tok + tlen - 3, "Tab") == 0) {
		char kind[128];
		memcpy(kind, tok, tlen - 3);
		kind[tlen - 3] = '\0';
		int dead = dead_index(kind);
		if (dead < 0)
			return;
		if (next_token(&p, tok, sizeof(tok)) && strcmp(tok, "=") != 0)
			die("dead-key table has no =");
		while (next_token(&p, tok, sizeof(tok)))
			map->words[kTableWord[dead]] |= table_bit(tok);
		return;
	}

	int dead = dead_index(tok);
	if (dead >= 0) {
		if (!next_token(&p, tok, sizeof(tok)))
			die("dead-key line is short");
		char second[128];
		if (strcmp(tok, "=") == 0) {
			if (!next_token(&p, second, sizeof(second)))
				die("dead-key line is short");
		} else {
			memcpy(second, tok, strlen(tok) + 1);
			if (!next_token(&p, tok, sizeof(tok)) || strcmp(tok, "=") != 0)
				die("dead-key line has no =");
			if (!next_token(&p, tok, sizeof(tok)))
				die("dead-key line is short");
			/* first token was the left side; tok is now the right side */
			char right[128];
			memcpy(right, tok, strlen(tok) + 1);
			memcpy(tok, second, strlen(second) + 1);
			memcpy(second, right, strlen(right) + 1);
		}
		if (map->dead_n[dead] + 2 > 32)
			die("too many dead keys");
		map->words[kDeadBase[dead] + map->dead_n[dead]++] = (uint32_t)map->offset;
		compute_chars(map, tok);
		map->words[kDeadBase[dead] + map->dead_n[dead]++] = (uint32_t)map->offset;
		compute_chars(map, second);
		return;
	}

	if (strcmp(tok, "LockSettings") == 0) {
		if (!next_token(&p, tok, sizeof(tok)) || strcmp(tok, "=") != 0)
			die("LockSettings has no =");
		map->words[13] = 0;
		while (next_token(&p, tok, sizeof(tok)))
			add_lock(map, tok);
		return;
	}

	char name[128];
	memcpy(name, tok, strlen(tok) + 1);
	if (!next_token(&p, tok, sizeof(tok)) || strcmp(tok, "=") != 0)
		return;
	if (!next_token(&p, tok, sizeof(tok)))
		return;
	uint32_t value = 0;
	if (!parse_u32(tok, &value))
		return;
	set_modifier(map, name, value);
}

static void
compile_file(struct keymap *map, FILE *in)
{
	char line[2048];
	memset(map, 0, sizeof(*map));
	while (fgets(line, sizeof(line), in) != NULL) {
		size_t n = strlen(line);
		while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
			line[--n] = '\0';
		if (line[0] == '#' || line[0] == '\0')
			continue;
		parse_line(map, line);
	}
	if (map->words[0] != 3)
		die("keymap version is not 3");
}

static void
write_be32(FILE *out, uint32_t value)
{
	unsigned char b[4];
	b[0] = (unsigned char)(value >> 24);
	b[1] = (unsigned char)(value >> 16);
	b[2] = (unsigned char)(value >> 8);
	b[3] = (unsigned char)value;
	if (fwrite(b, 1, 4, out) != 4)
		die("write failed");
}

static void
write_binary(const struct keymap *map, FILE *out)
{
	for (int i = 0; i < KEYMAP_WORDS; i++)
		write_be32(out, map->words[i]);
	write_be32(out, (uint32_t)map->offset);
	if (map->offset > 0 && fwrite(map->chars, 1, (size_t)map->offset, out)
		!= (size_t)map->offset)
		die("write failed");
}

static uint32_t
read_be32(const unsigned char *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
		| ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void
show_key(const char *path, uint32_t key)
{
	FILE *f = fopen(path, "rb");
	if (f == NULL)
		die(strerror(errno));
	if (fseek(f, 0, SEEK_END) != 0)
		die("seek failed");
	long sz = ftell(f);
	if (sz < KEYMAP_BYTES + 4)
		die("file is too small");
	if (fseek(f, 0, SEEK_SET) != 0)
		die("seek failed");
	unsigned char *buf = malloc((size_t)sz);
	if (buf == NULL)
		die("out of memory");
	if (fread(buf, 1, (size_t)sz, f) != (size_t)sz)
		die("read failed");
	fclose(f);
	if (read_be32(buf) != 3)
		die("keymap version is not 3");
	uint32_t chars_size = read_be32(buf + KEYMAP_BYTES);
	if (KEYMAP_BYTES + 4 + chars_size > (uint32_t)sz)
		die("chars size runs past the file");
	const unsigned char *chars = buf + KEYMAP_BYTES + 4;
	const int bases[2] = { kMapBase[MAP_NORMAL], kMapBase[MAP_SHIFT] };
	const char *names[2] = { "normal", "shift" };
	for (int i = 0; i < 2; i++) {
		uint32_t off = read_be32(buf + (bases[i] + (int)key) * 4);
		printf("%s off=%u", names[i], off);
		if (off < chars_size) {
			unsigned n = chars[off];
			printf(" len=%u ", n);
			for (unsigned j = 0; j < n && off + 1 + j < chars_size; j++) {
				unsigned char c = chars[off + 1 + j];
				if (c >= 32 && c < 127)
					printf("%c", c);
				else
					printf("\\x%02x", c);
			}
		}
		printf("\n");
	}
	free(buf);
}

static void
usage(void)
{
	fprintf(stderr,
		"usage: keymap -c <text> -o <binary>\n"
		"       keymap -n <binary> <haiku-key>\n");
	exit(2);
}

/*
 * The Haiku sources make Alt the shortcut key (Command). Kanso ships with
 * Ctrl, as on Windows and Linux: what the Keymap panel's "Switch shortcut
 * keys" does. Words 6 to 9 are left and right Command, left and right
 * Control. An Alt that the layout uses as AltGr is Option and stays so.
 */
static void
use_ctrl_shortcuts(struct keymap *map)
{
	uint32_t left = map->words[6];
	uint32_t right = map->words[7];
	map->words[6] = map->words[8];
	map->words[7] = map->words[9];
	map->words[8] = left;
	map->words[9] = right;
}

int
main(int argc, char **argv)
{
	if (argc >= 2 && strcmp(argv[1], "-c") == 0) {
		const char *in_path = NULL;
		const char *out_path = NULL;
		for (int i = 2; i < argc; i++) {
			if (strcmp(argv[i], "-o") == 0 && i + 1 < argc)
				out_path = argv[++i];
			else if (in_path == NULL)
				in_path = argv[i];
			else
				usage();
		}
		if (in_path == NULL || out_path == NULL)
			usage();
		FILE *in = fopen(in_path, "r");
		if (in == NULL)
			die(strerror(errno));
		struct keymap map;
		compile_file(&map, in);
		fclose(in);
		use_ctrl_shortcuts(&map);
		FILE *out = fopen(out_path, "wb");
		if (out == NULL)
			die(strerror(errno));
		write_binary(&map, out);
		if (fclose(out) != 0)
			die("write failed");
		return 0;
	}
	if (argc == 4 && strcmp(argv[1], "-n") == 0) {
		uint32_t key = 0;
		if (!parse_u32(argv[3], &key) || key > 127)
			die("haiku key out of range");
		show_key(argv[2], key);
		return 0;
	}
	usage();
	return 2;
}
