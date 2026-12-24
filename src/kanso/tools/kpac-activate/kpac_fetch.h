#ifndef KANSO_KPAC_FETCH_H
#define KANSO_KPAC_FETCH_H

#include "kpac.h"

#include <stddef.h>
#include <stdint.h>

#include <vector>

/* 0: bytes are the declared file. 1: no network. 2: redirect refused. */
enum {
	KPAC_FETCH_GET_OK = 0,
	KPAC_FETCH_GET_OFFLINE = 1,
	KPAC_FETCH_GET_REDIRECT = 2
};

typedef int (*KpacFetchFn)(void *ctx, const char *url, uint64_t size,
	std::vector<uint8_t> *out);

/* Check the CPU, then fill every fetched member. A failure leaves those
   members empty and writes no file. fn null uses libcurl. */
kpac_status kpac_fetch_fill(kpac *pkg, KpacFetchFn fn, void *ctx);
kpac_status kpac_fetch_prepare(kpac *pkg);

#endif
