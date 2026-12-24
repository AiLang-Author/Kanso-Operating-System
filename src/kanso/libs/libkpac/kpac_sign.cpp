#include "kpac_internal.h"

#include <string.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <sys/stat.h>

#include <new>
#include <string>
#include <vector>

/* Written into every KSIG trailer. There is no key-id argument. */
static const char kKeyId[] = "kanso-packages-2026";

static kpac_status
store_header_sha(std::vector<uint8_t> &file)
{
	uint8_t header[kKpacHeaderSize];
	memcpy(header, file.data(), kKpacHeaderSize);
	memset(header + kOffHeaderSha, 0, 64);
	uint8_t dig[32];
	if (!kpac_sha256(header, kKpacHeaderSize, dig))
		return KPAC_ERR_IO;
	memcpy(file.data() + kOffHeaderSha, dig, 32);
	return KPAC_OK;
}

static int
sign_prefix(const uint8_t seed[32], const uint8_t *msg, size_t n,
	uint8_t sig[64], uint8_t pub[32])
{
	EVP_PKEY *pkey = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr,
		seed, 32);
	if (pkey == nullptr)
		return 0;
	EVP_MD_CTX *md = EVP_MD_CTX_new();
	size_t sig_len = 64;
	size_t pub_len = 32;
	int ok = md != nullptr
		&& EVP_DigestSignInit(md, nullptr, nullptr, nullptr, pkey) == 1
		&& EVP_DigestSign(md, sig, &sig_len, msg, n) == 1
		&& sig_len == 64
		&& EVP_PKEY_get_raw_public_key(pkey, pub, &pub_len) == 1
		&& pub_len == 32;
	if (md != nullptr)
		EVP_MD_CTX_free(md);
	EVP_PKEY_free(pkey);
	return ok;
}

static void
append_ksig(std::vector<uint8_t> &file, const uint8_t sig[64])
{
	const size_t key_len = sizeof(kKeyId) - 1;
	size_t at = file.size();
	file.resize(at + 12 + key_len + 64);
	memcpy(file.data() + at, "KSIG", 4);
	kpac_store_u16(file.data() + at + 4, 1);
	kpac_store_u16(file.data() + at + 6, 1);
	kpac_store_u16(file.data() + at + 8, (uint16_t)key_len);
	kpac_store_u16(file.data() + at + 10, 64);
	memcpy(file.data() + at + 12, kKeyId, key_len);
	memcpy(file.data() + at + 12 + key_len, sig, 64);
}

static kpac_status
replace_file(const char *path, mode_t mode, const uint8_t *data, size_t n)
{
	std::string tmp = std::string(path) + ".signing";
	kpac_status st = kpac_write_file(tmp.c_str(), data, n);
	if (st != KPAC_OK) {
		unlink(tmp.c_str());
		return st;
	}
	if (chmod(tmp.c_str(), mode & 0777) != 0) {
		unlink(tmp.c_str());
		return KPAC_ERR_IO;
	}
	if (rename(tmp.c_str(), path) != 0) {
		unlink(tmp.c_str());
		return KPAC_ERR_IO;
	}
	return KPAC_OK;
}

extern "C" kpac_status
kpac_sign(const char *path, const uint8_t seed[32])
{
	if (path == nullptr || seed == nullptr)
		return KPAC_ERR_USAGE;
	struct stat st;
	if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode))
		return KPAC_ERR_IO;

	kpac *pkg = nullptr;
	kpac_status opened = kpac_open(path, &pkg);
	if (opened != KPAC_OK)
		return opened;
	if (kpac_signature_present(pkg)) {
		kpac_close(pkg);
		return KPAC_ERR_META;
	}
	const size_t trailer = 12 + (sizeof(kKeyId) - 1) + 64;
	if (pkg->bytes.size() < kKpacHeaderSize || pkg->signature_offset != 0
		|| pkg->bytes.size() > kKpacMaxFile - trailer) {
		kpac_close(pkg);
		return KPAC_ERR_FORMAT;
	}

	kpac_status result = KPAC_ERR_IO;
	uint8_t sig[64];
	uint8_t pub[32];
	explicit_bzero(sig, sizeof(sig));
	explicit_bzero(pub, sizeof(pub));
	try {
		std::vector<uint8_t> file(pkg->bytes.data(),
			pkg->bytes.data() + pkg->bytes.size());
		uint64_t off = file.size();
		uint32_t flags = kpac_load_u32(file.data() + kOffFlags);
		flags |= kKpacFlagSignature;
		kpac_store_u32(file.data() + kOffFlags, flags);
		kpac_store_u64(file.data() + kOffSigOff, off);
		kpac_status hashed = store_header_sha(file);
		if (hashed != KPAC_OK)
			result = hashed;
		else if (!sign_prefix(seed, file.data(), (size_t)off, sig, pub))
			result = KPAC_ERR_IO;
		else {
			append_ksig(file, sig);
			result = replace_file(path, st.st_mode, file.data(), file.size());
		}
	} catch (const std::bad_alloc &) {
		result = KPAC_ERR_IO;
	}
	kpac_close(pkg);
	explicit_bzero(sig, sizeof(sig));
	if (result != KPAC_OK) {
		explicit_bzero(pub, sizeof(pub));
		return result;
	}

	kpac *check = nullptr;
	kpac_status reopened = kpac_open(path, &check);
	if (reopened != KPAC_OK) {
		explicit_bzero(pub, sizeof(pub));
		return reopened;
	}
	int verified = kpac_signature_verify(check, pub);
	kpac_status summed = kpac_verify(check);
	kpac_close(check);
	explicit_bzero(pub, sizeof(pub));
	if (verified != 1 || summed != KPAC_OK)
		return KPAC_ERR_IO;
	return KPAC_OK;
}

extern "C" kpac_status
kpac_load_ed25519_seed(const char *path, kpac_pem_pass_cb cb, void *userdata,
	uint8_t seed[32])
{
	if (path == nullptr || seed == nullptr)
		return KPAC_ERR_USAGE;
	BIO *bio = BIO_new_file(path, "rb");
	if (bio == nullptr)
		return KPAC_ERR_IO;
	EVP_PKEY *pkey = PEM_read_bio_PrivateKey(bio, nullptr, cb, userdata);
	BIO_free(bio);
	if (pkey == nullptr) {
		ERR_clear_error();
		return KPAC_ERR_IO;
	}
	if (EVP_PKEY_id(pkey) != EVP_PKEY_ED25519) {
		EVP_PKEY_free(pkey);
		ERR_clear_error();
		return KPAC_ERR_IO;
	}
	uint8_t tmp[32];
	size_t len = sizeof(tmp);
	int rc = EVP_PKEY_get_raw_private_key(pkey, tmp, &len);
	EVP_PKEY_free(pkey);
	if (rc != 1 || len != sizeof(tmp)) {
		explicit_bzero(tmp, sizeof(tmp));
		ERR_clear_error();
		return KPAC_ERR_IO;
	}
	memcpy(seed, tmp, sizeof(tmp));
	explicit_bzero(tmp, sizeof(tmp));
	return KPAC_OK;
}
