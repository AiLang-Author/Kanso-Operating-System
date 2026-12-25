/*
 * /usr/bin/LibreOffice for the libreoffice package.
 *
 * The package carries its own Qt 6.10.3 under /usr/lib/kanso/libreoffice/qt6
 * and the libraries it links under program/ and extra/; every RUNPATH in it
 * is $ORIGIN-relative (appstore/kpac-self-contained.py). This launcher points
 * Qt at the package's own plug-ins, preloads the package's BGLView stub,
 * selects the Haiku platform plug-in and LibreOffice's Qt 6 VCL plug-in, and
 * runs soffice.bin with the caller's arguments. It names no path outside the
 * package.
 *
 * Build: cc -O2 -o LibreOffice libreoffice.c
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PKG "/usr/lib/kanso/libreoffice"

int
main(int argc, char** argv)
{
	setenv("LD_PRELOAD", PKG "/qt6/lib/libbglstub.so", 1);
	setenv("QT_PLUGIN_PATH", PKG "/qt6/plugins", 1);
	setenv("QT_QPA_PLATFORM", "haiku", 1);
	setenv("SAL_USE_VCLPLUGIN", "qt6", 1);
	setenv("SAL_ENABLE_FILE_LOCKING", "1", 0);
	(void)argc;
	// LibreOffice finds its install folder (fundamentalrc, unorc) from
	// argv[0], searching PATH for a bare name. "LibreOffice" would find
	// this launcher in /usr/bin and UNO would not bootstrap.
	argv[0] = (char*)PKG "/program/soffice.bin";
	execv(PKG "/program/soffice.bin", argv);
	fprintf(stderr, "LibreOffice: cannot start " PKG "/program/soffice.bin: %s\n",
		strerror(errno));
	return 127;
}
