#ifndef DEPOT_INSPECT_H
#define DEPOT_INSPECT_H

#include "Catalog.h"

#include <stddef.h>
#include <stdint.h>

// 0 when the header says the package uses the network, 1 when it does
// not, -1 when the header is not a KPac or the field is neither.
// Format version 1 and 2 both carry the field at the same offset.
int NetFromHeader(const uint8_t *header, size_t n);

// Hosts named by fetched members, joined with ", ". Empty when the
// package has none. 0 when path is a KPac, -1 when it is not.
int FetchHosts(const char *path, std::string *hosts);

// 1 when this machine can run the package, 0 when it cannot, -1 when
// path is not a KPac. Level 0 (no cpu line) is always 1.
int PackageCpuOk(const char *path);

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
