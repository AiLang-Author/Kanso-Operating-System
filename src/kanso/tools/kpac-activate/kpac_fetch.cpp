#include "kpac_fetch.h"

#include "kpac_internal.h"

#include <curl/curl.h>

#include <stdio.h>
#include <string.h>
#include <strings.h>

namespace {

struct CurlBody {
	std::vector<uint8_t> data;
	uint64_t cap;
	int bad_redirect;
	int overflow;
};

size_t
curl_write(char *ptr, size_t size, size_t nmemb, void *userdata)
{
	CurlBody *body = static_cast<CurlBody *>(userdata);
	size_t n = size * nmemb;
	if (body->data.size() + n > body->cap) {
		body->overflow = 1;
		return 0;
	}
	body->data.insert(body->data.end(),
		reinterpret_cast<uint8_t *>(ptr),
		reinterpret_cast<uint8_t *>(ptr) + n);
	return n;
}

size_t
curl_header(char *ptr, size_t size, size_t nmemb, void *userdata)
{
	CurlBody *body = static_cast<CurlBody *>(userdata);
	size_t n = size * nmemb;
	const char *key = "Location:";
	if (n >= 9 && strncasecmp(ptr, key, 9) == 0) {
		std::string loc(ptr + 9, n - 9);
		while (!loc.empty() && (loc.back() == '\r' || loc.back() == '\n'
				|| loc.back() == ' ' || loc.back() == '\t'))
			loc.pop_back();
		size_t i = 0;
		while (i < loc.size() && (loc[i] == ' ' || loc[i] == '\t'))
			i++;
		loc = loc.substr(i);
		if (!kpac_fetch_redirect_ok(loc)) {
			body->bad_redirect = 1;
			return 0;
		}
	}
	return n;
}

int
curl_get(void *ctx, const char *url, uint64_t size, std::vector<uint8_t> *out)
{
	(void)ctx;
	out->clear();
	CURL *curl = curl_easy_init();
	if (curl == nullptr)
		return KPAC_FETCH_GET_OFFLINE;
	CurlBody body;
	body.cap = size;
	body.bad_redirect = 0;
	body.overflow = 0;
	curl_easy_setopt(curl, CURLOPT_URL, url);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
	curl_easy_setopt(curl, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
	curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, (long)CURLPROTO_HTTPS);
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, 600L);
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
	curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, (curl_off_t)size);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
	curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curl_header);
	curl_easy_setopt(curl, CURLOPT_HEADERDATA, &body);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "Kanso-Depot-kpac-activate");
	CURLcode rc = curl_easy_perform(curl);
	long http = 0;
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http);
	curl_easy_cleanup(curl);
	if (body.bad_redirect)
		return KPAC_FETCH_GET_REDIRECT;
	if (body.overflow)
		return KPAC_FETCH_GET_OK;
	if (rc != CURLE_OK)
		return KPAC_FETCH_GET_OFFLINE;
	if (http != 200 && http != 0)
		return KPAC_FETCH_GET_OFFLINE;
	out->swap(body.data);
	return KPAC_FETCH_GET_OK;
}

void
clear_fetched(kpac *pkg)
{
	for (size_t i = 0; i < pkg->members.size(); i++) {
		if (pkg->members[i].kind == 4)
			pkg->members[i].raw.clear();
	}
}

}

kpac_status
kpac_fetch_fill(kpac *pkg, KpacFetchFn fn, void *ctx)
{
	if (pkg == nullptr)
		return KPAC_ERR_USAGE;
	if (!kpac_cpu_supports(pkg->cpu_level)) {
		fprintf(stderr, "this CPU cannot run %s\n", pkg->name.c_str());
		return KPAC_ERR_META;
	}
	clear_fetched(pkg);
	bool any = false;
	for (size_t i = 0; i < pkg->members.size(); i++) {
		if (pkg->members[i].kind == 4)
			any = true;
	}
	if (!any)
		return KPAC_OK;
	KpacFetchFn get = fn != nullptr ? fn : curl_get;
	for (size_t i = 0; i < pkg->members.size(); i++) {
		KpacMember &m = pkg->members[i];
		if (m.kind != 4)
			continue;
		if (!kpac_fetch_url_ok(m.link_target)) {
			clear_fetched(pkg);
			return KPAC_ERR_META;
		}
		std::vector<uint8_t> bytes;
		int got = get(ctx, m.link_target.c_str(), m.raw_size, &bytes);
		if (got == KPAC_FETCH_GET_REDIRECT) {
			clear_fetched(pkg);
			return KPAC_ERR_META;
		}
		if (got != KPAC_FETCH_GET_OK) {
			clear_fetched(pkg);
			return KPAC_ERR_IO;
		}
		if (bytes.size() != m.raw_size) {
			clear_fetched(pkg);
			return KPAC_ERR_CHECKSUM;
		}
		uint8_t dig[32];
		if (!kpac_sha256(bytes.data(), bytes.size(), dig)
			|| memcmp(dig, m.sha256, 32) != 0) {
			clear_fetched(pkg);
			return KPAC_ERR_CHECKSUM;
		}
		m.raw.swap(bytes);
	}
	return KPAC_OK;
}

kpac_status
kpac_fetch_prepare(kpac *pkg)
{
	return kpac_fetch_fill(pkg, nullptr, nullptr);
}
