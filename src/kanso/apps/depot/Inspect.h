#ifndef DEPOT_INSPECT_H
#define DEPOT_INSPECT_H

#include "Catalog.h"

#include <stddef.h>
#include <stdint.h>

// 0 when the header says the package uses the network, 1 when it does
// not, -1 when the header is not a KPac or the field is neither.
int NetFromHeader(const uint8_t *header, size_t n);

// 0 when the file's SHA-256 matches expect (64 hex digits, either case).
int Sha256Matches(const char *path, const char *expect);

// 1 when the trailer key id is kanso-packages-2026 and it verifies
// against the image public key. 0 when the package is unsigned or the
// signature does not match. -1 when the public key file is not installed.
int SignedByKanso(const char *path);

// 0 when path is a KPac. The page is the identity section: name,
// version, summary, and the file size. net and signed_ok may be null.
int ReadPackageFile(const char *path, DepotPackage *pkg, int *net,
	int *signed_ok);

#endif
