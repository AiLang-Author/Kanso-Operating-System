/*
 * /usr/bin/Telegram for the telegram-desktop package.
 *
 * Telegram Desktop uses Qt's private API, so it carries its own Qt 6.10.3
 * under /usr/lib/kanso/telegram/qt6 and does not use a shared Qt package.
 * This launcher points Qt at the package's own plug-ins, preloads the
 * package's BGLView stub, selects the Haiku platform plug-in, gives Qt the
 * Kanso font folder (Qt's Haiku plug-in looks in /system/data/fonts,
 * finds nothing and Telegram aborts with no fonts), and writes
 * Telegram's experimental options with the Qt RHI (OpenGL) path off, so
 * the first start draws with the raster engine instead of crashing in GL.
 *
 * Build: cc -O2 -o Telegram telegram.c
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PKG "/usr/lib/kanso/telegram"

static const char kOptions[] = "{\n    \"use-qt-rhi\": false\n}\n";

/* 1 when path names an existing file. */
static int
exists(const char* path)
{
	struct stat st;
	return stat(path, &st) == 0;
}

/* mkdir -p for one path; existing folders are fine. */
static void
make_dirs(const char* path)
{
	char buf[4096];
	size_t n = strlen(path);
	if (n == 0 || n >= sizeof(buf))
		return;
	memcpy(buf, path, n + 1);
	for (char* p = buf + 1; *p != '\0'; p++) {
		if (*p != '/')
			continue;
		*p = '\0';
		mkdir(buf, 0700);
		*p = '/';
	}
	mkdir(buf, 0700);
}

/* Telegram's working folder: an existing ~/.TelegramDesktop profile wins,
 * otherwise $XDG_DATA_HOME/TelegramDesktop or
 * ~/.local/share/TelegramDesktop. */
static void
data_dir(char* out, size_t size)
{
	const char* home = getenv("HOME");
	if (home == NULL || home[0] == '\0')
		home = "/tmp";
	static const char* const kSettings[] = {
		"/tdata/settings0", "/tdata/settings1", "/tdata/settingss"
	};
	for (size_t i = 0; i < sizeof(kSettings) / sizeof(kSettings[0]); i++) {
		char probe[4096];
		snprintf(probe, sizeof(probe), "%s/.TelegramDesktop%s", home,
			kSettings[i]);
		if (exists(probe)) {
			snprintf(out, size, "%s/.TelegramDesktop", home);
			return;
		}
	}
	const char* xdg = getenv("XDG_DATA_HOME");
	if (xdg != NULL && xdg[0] != '\0')
		snprintf(out, size, "%s/TelegramDesktop", xdg);
	else
		snprintf(out, size, "%s/.local/share/TelegramDesktop", home);
}

/* Writes tdata/experimental_options.json when it is missing. */
static void
write_options(const char* dir)
{
	char tdata[4096];
	char path[4096];
	snprintf(tdata, sizeof(tdata), "%s/tdata", dir);
	make_dirs(tdata);
	snprintf(path, sizeof(path), "%s/experimental_options.json", tdata);
	if (exists(path))
		return;
	FILE* file = fopen(path, "w");
	if (file == NULL)
		return;
	fwrite(kOptions, 1, sizeof(kOptions) - 1, file);
	fclose(file);
}

int
main(int argc, char** argv)
{
	char dir[4096];
	data_dir(dir, sizeof(dir));
	write_options(dir);
	setenv("LD_PRELOAD", PKG "/qt6/lib/libbglstub.so", 1);
	setenv("QT_PLUGIN_PATH", PKG "/qt6/plugins:" PKG "/plugins", 1);
	setenv("QT_QPA_PLATFORM", "haiku", 1);
	setenv("QT_QPA_FONTDIR", "/usr/share/kanso/fonts/ttfonts", 0);
	argv[0] = (char*)"Telegram";
	(void)argc;
	execv(PKG "/Telegram", argv);
	fprintf(stderr, "Telegram: cannot start " PKG "/Telegram: %s\n",
		strerror(errno));
	return 127;
}
