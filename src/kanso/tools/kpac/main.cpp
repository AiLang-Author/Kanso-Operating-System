#include "kpac.h"

#include <stdio.h>
#include <string.h>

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

static int
cmd_verify(int argc, char **argv)
{
	if (argc != 3)
		return usage();
	const char *path = argv[2];
	kpac *pkg = nullptr;
	kpac_status st = kpac_open(path, &pkg);
	if (st != KPAC_OK)
		return fail(st, path);
	st = kpac_verify(pkg);
	if (st == KPAC_ERR_CHECKSUM) {
		const char *kind = nullptr;
		const char *which = nullptr;
		if (kpac_checksum_failure(pkg, &kind, &which) != KPAC_OK) {
			kpac_close(pkg);
			return fail(st, path);
		}
		if (strcmp(kind, "header") != 0)
			warn_signature(pkg, path);
		fprintf(stdout, "checksum\tfail\t%s\t%s\n", kind, which);
		kpac_close(pkg);
		return KPAC_ERR_CHECKSUM;
	}
	if (st != KPAC_OK) {
		warn_signature(pkg, path);
		kpac_close(pkg);
		return fail(st, path);
	}
	warn_signature(pkg, path);
	fputs("checksum\tok\n", stdout);
	kpac_close(pkg);
	return 0;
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
	return usage();
}
