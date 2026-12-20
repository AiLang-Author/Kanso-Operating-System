#ifndef KANSO_KPAC_TRANSACTION_H
#define KANSO_KPAC_TRANSACTION_H

#include "kpac_install.h"

#include <stddef.h>

int cmd_plan(int argc, char **argv);
int cmd_install(int argc, char **argv);
int cmd_remove(int argc, char **argv);
int cmd_update(int argc, char **argv);

/* 1 when packages[] has this name and version, 0 when it does not,
   -1 when the catalog JSON cannot be read. */
int kpac_cli_catalog_has(const char *json, size_t n, const char *name,
	const char *version);

/* Drop every packages[] object with this name and insert object first.
   object is one JSON object. 0 on success. */
int kpac_cli_replace_package(const char *json, size_t n, const char *name,
	const char *object, char **out, size_t *out_n);

/* 0 and the sentence is a plan. 1 and the sentence is a problem.
   -1 on bad input. */
int kpac_cli_plan_sentence(const char *base_path, const char *json,
	size_t njson, const kpac_install_installed *installed, size_t ninstalled,
	int op, const char *name, char *sentence, size_t cap);

#endif
