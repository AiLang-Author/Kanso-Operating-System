#ifndef KANSO_KPAC_H
#define KANSO_KPAC_H

#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

enum kpac_status {
	KPAC_OK = 0,
	KPAC_ERR_USAGE = 1,
	KPAC_ERR_IO = 2,
	KPAC_ERR_FORMAT = 3,
	KPAC_ERR_CHECKSUM = 4,
	KPAC_ERR_NOT_FOUND = 5,
	KPAC_ERR_META = 6
};

typedef struct kpac kpac;

typedef struct kpac_identity {
	const char *name;
	const char *version;
	const char *architecture;
	const char *summary;
	/* "app" or "cli". A missing kind line is "app". */
	const char *kind;
} kpac_identity;

typedef struct kpac_member {
	const char *path;
	uint8_t kind;
	uint32_t mode;
	uint64_t raw_size;
	const uint8_t *sha256;
	const char *link_target;
	uint32_t attr_count;
} kpac_member;

typedef struct kpac_attr {
	const char *name;
	uint32_t type_code;
	const uint8_t *value;
	uint32_t value_len;
} kpac_attr;

typedef struct kpac_resolvable {
	uint8_t kind;
	uint8_t op;
	const char *name;
	const char *version;
} kpac_resolvable;

typedef struct kpac_applet {
	const char *section;
	const char *menu_name;
	const char *exec_path;
} kpac_applet;

kpac_status kpac_create(const char *stage_dir, const char *meta_path,
	const char *output_path);
kpac_status kpac_open(const char *path, kpac **out);

/* Read a regular file that is already open. Does not close fd and does
   not open a path. */
kpac_status kpac_open_fd(int fd, kpac **out);
void kpac_close(kpac *pkg);
kpac_status kpac_verify(kpac *pkg);
kpac_status kpac_extract(kpac *pkg, const char *member_path,
	const char *output_path);
kpac_status kpac_extract_tree(kpac *pkg, const char *dest_dir);
const kpac_identity *kpac_get_identity(const kpac *pkg);
uint32_t kpac_member_count(const kpac *pkg);
kpac_status kpac_member_at(const kpac *pkg, uint32_t index, kpac_member *out);
kpac_status kpac_member_attr_at(const kpac *pkg, uint32_t member_index,
	uint32_t attr_index, kpac_attr *out);
uint32_t kpac_resolvable_count(const kpac *pkg);
kpac_status kpac_resolvable_at(const kpac *pkg, uint32_t index,
	kpac_resolvable *out);
uint32_t kpac_applet_count(const kpac *pkg);
kpac_status kpac_applet_at(const kpac *pkg, uint32_t index, kpac_applet *out);

/* 1 if a well-formed signature block is present, 0 if the flag is clear.
   Only meaningful after kpac_open succeeded. This does not check Ed25519. */
int kpac_signature_present(const kpac *pkg);

/* Ed25519 over the file bytes [0, signature_offset). key is 32 bytes.
   1 when the trailer verifies, 0 when the flag is clear or the signature
   does not match, -1 when OpenSSL cannot run the check. v1 does not name
   a public key. A caller with no key does not call this. kpac_status
   stays 0 through 6. */
int kpac_signature_verify(const kpac *pkg, const uint8_t key[32]);

/* 1 when a well-formed trailer is present. id points into pkg and len is
   key_id_len. 0 when the flag is clear or the trailer is not well-formed.
   This does not check the key id value or the Ed25519 signature. */
int kpac_signature_key_id(const kpac *pkg, const uint8_t **id, size_t *len);

/* Append an Ed25519 KSIG trailer over the bytes [0, old size). The key id
   written is kanso-packages-2026. seed is the 32-byte private key. A file
   that already has a signature is KPAC_ERR_FORMAT and is left unchanged.
   The passphrase never reaches this function. */
kpac_status kpac_sign(const char *path, const uint8_t seed[32]);

/* Read a PKCS#8 Ed25519 PEM. cb is used when the PEM is encrypted. It has
   the OpenSSL pem_password_cb shape and may be NULL for an unencrypted
   key. On success seed is 32 bytes. On failure seed is left unchanged. */
typedef int (*kpac_pem_pass_cb)(char *buf, int size, int rwflag,
	void *userdata);
kpac_status kpac_load_ed25519_seed(const char *path, kpac_pem_pass_cb cb,
	void *userdata, uint8_t seed[32]);

/* After kpac_verify returns KPAC_ERR_CHECKSUM: kind is "header", "body",
   "zstd", or "member". path is "header", "body", or the member path. */
kpac_status kpac_checksum_failure(const kpac *pkg, const char **kind,
	const char **path);

/* Print attr lines for one member. A member path that breaks the TOC
   rules is KPAC_ERR_USAGE. */
kpac_status kpac_rsrc_attrs(const char *rsrc_path, const char *member,
	FILE *out);

/* TAB records. info and list do not decompress and do not recompute hashes. */
void kpac_write_info(const kpac *pkg, FILE *out);
void kpac_write_list(const kpac *pkg, FILE *out);
void kpac_write_info_human(const kpac *pkg, FILE *out);
void kpac_write_list_human(const kpac *pkg, FILE *out);

#ifdef __cplusplus
}
#endif

#endif
