#include "kpac.h"
#include "transaction.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

static int
fail(kpac_status st, const char *path)
{
	const char *msg = "error";
	switch (st) {
	case KPAC_OK:
		msg = "ok";
		break;
	case KPAC_ERR_USAGE:
		msg = "usage";
		break;
	case KPAC_ERR_IO:
		msg = "io error";
		break;
	case KPAC_ERR_FORMAT:
		msg = "format error";
		break;
	case KPAC_ERR_CHECKSUM:
		msg = "checksum mismatch";
		break;
	case KPAC_ERR_NOT_FOUND:
		msg = "not found";
		break;
	case KPAC_ERR_META:
		msg = "metadata error";
		break;
	}
	if (path != nullptr && path[0] != '\0')
		fprintf(stderr, "kpac: %s: %s\n", path, msg);
	else
		fprintf(stderr, "kpac: %s\n", msg);
	return (int)st;
}

static int
usage(void)
{
	fprintf(stderr, "kpac: usage\n");
	return KPAC_ERR_USAGE;
}

static void
warn_signature(const kpac *pkg, const char *path)
{
	if (kpac_signature_present(pkg)) {
		fprintf(stderr, "kpac: %s: signature present, not enforced\n", path);
	} else {
		fprintf(stderr,
			"kpac: %s: no signature; installing anyway\n", path);
	}
}

static const char *
take_arg(int argc, char **argv, int &i)
{
	if (i + 1 >= argc)
		return nullptr;
	i++;
	return argv[i];
}

static int
cmd_create(int argc, char **argv)
{
	const char *stage = nullptr;
	const char *meta = nullptr;
	const char *output = nullptr;
	for (int i = 2; i < argc; i++) {
		if (strcmp(argv[i], "--stage") == 0) {
			stage = take_arg(argc, argv, i);
			if (stage == nullptr)
				return usage();
		} else if (strcmp(argv[i], "--meta") == 0) {
			meta = take_arg(argc, argv, i);
			if (meta == nullptr)
				return usage();
		} else if (strcmp(argv[i], "--output") == 0) {
			output = take_arg(argc, argv, i);
			if (output == nullptr)
				return usage();
		} else
			return usage();
	}
	if (stage == nullptr || meta == nullptr || output == nullptr)
		return usage();
	kpac_status st = kpac_create(stage, meta, output);
	if (st != KPAC_OK)
		return fail(st, output);
	return 0;
}

static int
cmd_rsrc(int argc, char **argv)
{
	const char *rsrc = nullptr;
	const char *member = nullptr;
	for (int i = 2; i < argc; i++) {
		if (strcmp(argv[i], "--rsrc") == 0) {
			rsrc = take_arg(argc, argv, i);
			if (rsrc == nullptr)
				return usage();
		} else if (strcmp(argv[i], "--member") == 0) {
			member = take_arg(argc, argv, i);
			if (member == nullptr)
				return usage();
		} else
			return usage();
	}
	if (rsrc == nullptr || member == nullptr)
		return usage();
	kpac_status st = kpac_rsrc_attrs(rsrc, member, stdout);
	if (st != KPAC_OK)
		return fail(st, rsrc);
	return 0;
}

static int
cmd_info(int argc, char **argv, bool list_only)
{
	bool human = false;
	const char *file = nullptr;
	for (int i = 2; i < argc; i++) {
		if (strcmp(argv[i], "--human") == 0)
			human = true;
		else if (argv[i][0] == '-')
			return usage();
		else if (file != nullptr)
			return usage();
		else
			file = argv[i];
	}
	if (file == nullptr)
		return usage();
	kpac *pkg = nullptr;
	kpac_status st = kpac_open(file, &pkg);
	if (st != KPAC_OK)
		return fail(st, file);
	if (list_only) {
		if (human)
			kpac_write_list_human(pkg, stdout);
		else
			kpac_write_list(pkg, stdout);
	} else if (human)
		kpac_write_info_human(pkg, stdout);
	else
		kpac_write_info(pkg, stdout);
	kpac_close(pkg);
	return 0;
}

static int
cmd_extract(int argc, char **argv)
{
	const char *member = nullptr;
	const char *output = nullptr;
	const char *dest = nullptr;
	const char *archive = nullptr;
	for (int i = 2; i < argc; i++) {
		if (strcmp(argv[i], "--member") == 0) {
			member = take_arg(argc, argv, i);
			if (member == nullptr)
				return usage();
		} else if (strcmp(argv[i], "--output") == 0) {
			output = take_arg(argc, argv, i);
			if (output == nullptr)
				return usage();
		} else if (strcmp(argv[i], "--dest") == 0) {
			dest = take_arg(argc, argv, i);
			if (dest == nullptr)
				return usage();
		} else if (argv[i][0] == '-')
			return usage();
		else if (archive != nullptr)
			return usage();
		else
			archive = argv[i];
	}
	if (archive == nullptr)
		return usage();
	if (member != nullptr && dest != nullptr)
		return usage();
	if (member == nullptr && dest == nullptr)
		return usage();
	if (member != nullptr && output == nullptr)
		return usage();
	if (dest != nullptr && output != nullptr)
		return usage();
	kpac *pkg = nullptr;
	kpac_status st = kpac_open(archive, &pkg);
	if (st != KPAC_OK)
		return fail(st, archive);
	if (member != nullptr)
		st = kpac_extract(pkg, member, output);
	else
		st = kpac_extract_tree(pkg, dest);
	kpac_close(pkg);
	if (st != KPAC_OK)
		return fail(st, archive);
	return 0;
}

static char g_pass[256];
static int g_pass_len = -1;

static void
wipe_pass(void)
{
	explicit_bzero(g_pass, sizeof(g_pass));
	g_pass_len = -1;
}

static int
read_passphrase(char *dst, size_t cap)
{
	if (cap < 2)
		return -1;
	int tty = isatty(STDIN_FILENO);
	struct termios saved;
	if (tty) {
		if (tcgetattr(STDIN_FILENO, &saved) != 0)
			return -1;
		struct termios quiet = saved;
		quiet.c_lflag = (quiet.c_lflag
			& ~(tcflag_t)(ECHO | ECHOE | ECHOK | ECHONL));
		if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet) != 0)
			return -1;
		const char prompt[] = "kpac: passphrase: ";
		ssize_t wrote = write(STDERR_FILENO, prompt, sizeof(prompt) - 1);
		if (wrote < 0) {
			tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved);
			return -1;
		}
	}
	size_t n = 0;
	for (;;) {
		char c;
		ssize_t got = read(STDIN_FILENO, &c, 1);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			if (tty)
				tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved);
			explicit_bzero(dst, cap);
			return -1;
		}
		if (got == 0 || c == '\n' || c == '\r')
			break;
		if (n + 1 >= cap) {
			if (tty)
				tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved);
			explicit_bzero(dst, cap);
			return -1;
		}
		dst[n++] = c;
	}
	dst[n] = '\0';
	if (tty) {
		tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved);
		const char nl = '\n';
		ssize_t nlw = write(STDERR_FILENO, &nl, 1);
		if (nlw < 0) {
			explicit_bzero(dst, cap);
			return -1;
		}
	}
	return (int)n;
}

static int
pass_cb(char *buf, int size, int rwflag, void *userdata)
{
	(void)rwflag;
	(void)userdata;
	if (g_pass_len < 0) {
		int n = read_passphrase(g_pass, sizeof(g_pass));
		if (n < 0)
			return -1;
		g_pass_len = n;
	}
	if (size <= 0 || g_pass_len >= size)
		return -1;
	memcpy(buf, g_pass, (size_t)g_pass_len);
	return g_pass_len;
}

static bool
already_signed(const char *path)
{
	kpac *pkg = nullptr;
	if (kpac_open(path, &pkg) != KPAC_OK)
		return false;
	bool present = kpac_signature_present(pkg);
	kpac_close(pkg);
	return present;
}

static int
cmd_sign(int argc, char **argv)
{
	const char *key = nullptr;
	int archives = 0;
	for (int i = 2; i < argc; i++) {
		if (strcmp(argv[i], "--key") == 0) {
			if (key != nullptr)
				return usage();
			key = take_arg(argc, argv, i);
			if (key == nullptr)
				return usage();
		} else if (argv[i][0] == '-')
			return usage();
		else
			archives++;
	}
	if (key == nullptr || archives < 1)
		return usage();

	uint8_t seed[32];
	explicit_bzero(seed, sizeof(seed));
	kpac_status st = kpac_load_ed25519_seed(key, pass_cb, nullptr, seed);
	if (st != KPAC_OK) {
		explicit_bzero(seed, sizeof(seed));
		wipe_pass();
		fprintf(stderr, "kpac: %s: could not read the signing key\n", key);
		return (int)st;
	}
	int rc = 0;
	for (int i = 2; i < argc; i++) {
		if (strcmp(argv[i], "--key") == 0) {
			i++;
			continue;
		}
		st = kpac_sign(argv[i], seed);
		if (st == KPAC_ERR_META && already_signed(argv[i])) {
			fprintf(stderr, "kpac: %s: already signed, left unchanged\n",
				argv[i]);
			rc = (int)st;
			break;
		}
		if (st != KPAC_OK) {
			rc = fail(st, argv[i]);
			break;
		}
	}
	explicit_bzero(seed, sizeof(seed));
	wipe_pass();
	return rc;
}

static const char kSignedBy[] = "kanso-packages-2026";

static int
read_public_key(const char *path, uint8_t out[32])
{
	struct stat st;
	if (path == nullptr || lstat(path, &st) != 0 || !S_ISREG(st.st_mode)
		|| st.st_size != 32)
		return -1;
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return -1;
	size_t n = 0;
	while (n < 32) {
		ssize_t got = read(fd, out + n, 32 - n);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			explicit_bzero(out, 32);
			return -1;
		}
		if (got == 0)
			break;
		n += (size_t)got;
	}
	close(fd);
	if (n != 32) {
		explicit_bzero(out, 32);
		return -1;
	}
	return 0;
}

static int
report_signature(const kpac *pkg, const uint8_t key[32])
{
	const uint8_t *id = nullptr;
	size_t id_len = 0;
	int named = kpac_signature_key_id(pkg, &id, &id_len) == 1
		&& id_len == sizeof(kSignedBy) - 1
		&& memcmp(id, kSignedBy, id_len) == 0;
	int verified = named && kpac_signature_verify(pkg, key) == 1;
	fprintf(stdout, "signed by %s: %s\n", kSignedBy, verified ? "ok" : "fail");
	return verified ? 0 : 1;
}

static int
verify_one(const char *path, const uint8_t *key)
{
	kpac *pkg = nullptr;
	kpac_status st = kpac_open(path, &pkg);
	if (st != KPAC_OK)
		return fail(st, path);
	if (key != nullptr && report_signature(pkg, key) != 0) {
		kpac_close(pkg);
		return 1;
	}
	st = kpac_verify(pkg);
	if (st == KPAC_ERR_CHECKSUM) {
		const char *kind = nullptr;
		const char *which = nullptr;
		if (kpac_checksum_failure(pkg, &kind, &which) != KPAC_OK) {
			kpac_close(pkg);
			return fail(st, path);
		}
		if (key == nullptr && strcmp(kind, "header") != 0)
			warn_signature(pkg, path);
		fprintf(stdout, "checksum\tfail\t%s\t%s\n", kind, which);
		kpac_close(pkg);
		return KPAC_ERR_CHECKSUM;
	}
	if (st != KPAC_OK) {
		if (key == nullptr)
			warn_signature(pkg, path);
		kpac_close(pkg);
		return fail(st, path);
	}
	if (key == nullptr)
		warn_signature(pkg, path);
	fputs("checksum\tok\n", stdout);
	kpac_close(pkg);
	return 0;
}

static int
cmd_verify(int argc, char **argv)
{
	const char *key_path = nullptr;
	int archives = 0;
	for (int i = 2; i < argc; i++) {
		if (strcmp(argv[i], "--key") == 0) {
			if (key_path != nullptr)
				return usage();
			key_path = take_arg(argc, argv, i);
			if (key_path == nullptr)
				return usage();
		} else if (argv[i][0] == '-')
			return usage();
		else
			archives++;
	}
	if (archives < 1)
		return usage();
	uint8_t key[32];
	explicit_bzero(key, sizeof(key));
	if (key_path != nullptr && read_public_key(key_path, key) != 0) {
		explicit_bzero(key, sizeof(key));
		fprintf(stderr, "kpac: %s: could not read the public key\n",
			key_path);
		return KPAC_ERR_IO;
	}
	int rc = 0;
	for (int i = 2; i < argc; i++) {
		if (strcmp(argv[i], "--key") == 0) {
			i++;
			continue;
		}
		rc = verify_one(argv[i], key_path != nullptr ? key : nullptr);
		if (rc != 0)
			break;
	}
	explicit_bzero(key, sizeof(key));
	return rc;
}

int
main(int argc, char **argv)
{
	if (argc < 2)
		return usage();
	if (strcmp(argv[1], "create") == 0)
		return cmd_create(argc, argv);
	if (strcmp(argv[1], "rsrc-attrs") == 0)
		return cmd_rsrc(argc, argv);
	if (strcmp(argv[1], "info") == 0)
		return cmd_info(argc, argv, false);
	if (strcmp(argv[1], "list") == 0)
		return cmd_info(argc, argv, true);
	if (strcmp(argv[1], "extract") == 0)
		return cmd_extract(argc, argv);
	if (strcmp(argv[1], "verify") == 0)
		return cmd_verify(argc, argv);
	if (strcmp(argv[1], "sign") == 0)
		return cmd_sign(argc, argv);
	if (strcmp(argv[1], "plan") == 0)
		return cmd_plan(argc, argv);
	if (strcmp(argv[1], "install") == 0)
		return cmd_install(argc, argv);
	if (strcmp(argv[1], "remove") == 0)
		return cmd_remove(argc, argv);
	if (strcmp(argv[1], "update") == 0)
		return cmd_update(argc, argv);
	return usage();
}
