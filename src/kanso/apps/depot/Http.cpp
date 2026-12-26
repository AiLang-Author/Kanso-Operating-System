#include "Http.h"

#include "Catalog.h"

#include <curl/curl.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <mutex>

namespace {

struct Sink {
	long code;
	std::string *body;
	int fd;
	uint64_t got;
	uint64_t max_bytes;
	bool overflow;
	bool write_error;
	std::string etag;
	std::string location;
	HttpProgress progress;
	void *progress_user;
};

size_t
HeaderCb(char *ptr, size_t size, size_t nmemb, void *user)
{
	Sink *sink = (Sink *)user;
	size_t n = size * nmemb;
	std::string line(ptr, n);
	while (!line.empty()
		&& (line.back() == '\n' || line.back() == '\r'))
		line.erase(line.size() - 1);
	if (line.compare(0, 5, "HTTP/") == 0) {
		const char *sp = strchr(line.c_str(), ' ');
		if (sp != nullptr)
			sink->code = strtol(sp + 1, nullptr, 10);
		return n;
	}
	const char *etag = "etag:";
	const char *location = "location:";
	if (line.size() >= 5) {
		bool etag_line = true;
		for (size_t i = 0; etag[i] != '\0'; i++) {
			char ch = line[i];
			if (ch >= 'A' && ch <= 'Z')
				ch = (char)(ch - 'A' + 'a');
			if (ch != etag[i]) {
				etag_line = false;
				break;
			}
		}
		if (etag_line) {
			size_t i = 5;
			while (i < line.size() && line[i] == ' ')
				i++;
			sink->etag = line.substr(i);
			return n;
		}
	}
	if (line.size() >= 9) {
		bool loc = true;
		for (size_t i = 0; location[i] != '\0'; i++) {
			char ch = line[i];
			if (ch >= 'A' && ch <= 'Z')
				ch = (char)(ch - 'A' + 'a');
			if (ch != location[i]) {
				loc = false;
				break;
			}
		}
		if (loc) {
			size_t i = 9;
			while (i < line.size() && line[i] == ' ')
				i++;
			sink->location = line.substr(i);
		}
	}
	return n;
}

size_t
WriteCb(char *ptr, size_t size, size_t nmemb, void *user)
{
	Sink *sink = (Sink *)user;
	size_t n = size * nmemb;
	if (sink->code != 200)
		return n;
	if (sink->got > sink->max_bytes
		|| n > sink->max_bytes - sink->got) {
		sink->overflow = true;
		return 0;
	}
	if (sink->body != nullptr)
		sink->body->append(ptr, n);
	if (sink->fd >= 0) {
		size_t off = 0;
		while (off < n) {
			ssize_t wrote = write(sink->fd, ptr + off, n - off);
			if (wrote < 0) {
				if (errno == EINTR)
					continue;
				sink->write_error = true;
				return 0;
			}
			if (wrote == 0) {
				sink->write_error = true;
				return 0;
			}
			off += (size_t)wrote;
		}
	}
	sink->got += n;
	if (sink->progress != nullptr) {
		int stop = sink->progress(sink->progress_user, sink->got,
			sink->max_bytes);
		if (stop != 0) {
			sink->write_error = true;
			return 0;
		}
	}
	return n;
}

int
EasyOpts(CURL *curl, const char *url, const char *user_agent, Sink *sink,
	struct curl_slist *headers)
{
	if (curl_easy_setopt(curl, CURLOPT_URL, url) != CURLE_OK)
		return -1;
	if (curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https") != CURLE_OK)
		return -1;
	if (curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https")
		!= CURLE_OK)
		return -1;
	if (curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L) != CURLE_OK)
		return -1;
	if (curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L) != CURLE_OK)
		return -1;
	if (curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L) != CURLE_OK)
		return -1;
	if (curl_easy_setopt(curl, CURLOPT_USERAGENT, user_agent) != CURLE_OK)
		return -1;
	if (curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L) != CURLE_OK)
		return -1;
	// A server that stops sending mid-file ends the transfer instead of
	// leaving the store waiting forever.
	if (curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L) != CURLE_OK)
		return -1;
	if (curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 60L) != CURLE_OK)
		return -1;
	if (curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, HeaderCb) != CURLE_OK)
		return -1;
	if (curl_easy_setopt(curl, CURLOPT_HEADERDATA, sink) != CURLE_OK)
		return -1;
	if (curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCb) != CURLE_OK)
		return -1;
	if (curl_easy_setopt(curl, CURLOPT_WRITEDATA, sink) != CURLE_OK)
		return -1;
	if (headers != nullptr
		&& curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers) != CURLE_OK)
		return -1;
	return 0;
}

void
EnsureCurl()
{
	static std::once_flag once;
	std::call_once(once, curl_global_init, (long)CURL_GLOBAL_DEFAULT);
}

int
OneHop(const char *url, const char *user_agent, struct curl_slist *headers,
	Sink *sink, std::string *error)
{
	CURL *curl = curl_easy_init();
	if (curl == nullptr) {
		if (error != nullptr)
			*error = "could not start HTTPS";
		return -1;
	}
	char errbuf[CURL_ERROR_SIZE];
	errbuf[0] = '\0';
	curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);
	int rc = 0;
	if (EasyOpts(curl, url, user_agent, sink, headers) != 0) {
		if (error != nullptr)
			*error = "HTTPS is not limited to https";
		rc = -1;
	} else {
		CURLcode st = curl_easy_perform(curl);
		if (st != CURLE_OK) {
			if (error != nullptr) {
				if (sink->overflow)
					*error = "download is larger than the catalog size";
				else if (errbuf[0] != '\0')
					*error = errbuf;
				else
					*error = curl_easy_strerror(st);
			}
			rc = -1;
		}
	}
	curl_easy_cleanup(curl);
	return rc;
}

std::string
NextUrl(const std::string &current, const std::string &location)
{
	// A relative redirect is rebuilt from the depot host, not from a
	// different origin that current might have been rewritten toward.
	(void)current;
	if (location.empty())
		return std::string();
	if (location.compare(0, 8, "https://") == 0
		|| location.compare(0, 8, "http://") == 0)
		return location;
	if (location[0] == '/')
		return std::string("https://kansoos.com") + location;
	return std::string();
}

int
Fetch(const char *url, const char *if_none_match, uint64_t max_bytes,
	const char *user_agent, int fd, std::string *body, HttpBody *got,
	HttpProgress progress, void *progress_user, std::string *error)
{
	if (url == nullptr || !UrlIsDepot(url)) {
		if (error != nullptr)
			*error = "refusing a URL that is not https on kansoos.com";
		return -1;
	}
	if (user_agent == nullptr)
		user_agent = "";
	EnsureCurl();
	struct curl_slist *headers = nullptr;
	std::string match;
	if (if_none_match != nullptr && if_none_match[0] != '\0') {
		match = std::string("If-None-Match: ") + if_none_match;
		headers = curl_slist_append(headers, match.c_str());
	}
	std::string current = url;
	for (int hop = 0; hop < 5; hop++) {
		if (!UrlIsDepot(current.c_str())) {
			if (error != nullptr)
				*error = "refusing a redirect off kansoos.com";
			curl_slist_free_all(headers);
			return -1;
		}
		Sink sink;
		sink.code = 0;
		sink.body = body;
		sink.fd = fd;
		sink.got = 0;
		sink.max_bytes = max_bytes;
		sink.overflow = false;
		sink.write_error = false;
		sink.progress = progress;
		sink.progress_user = progress_user;
		if (body != nullptr)
			body->clear();
		int rc = OneHop(current.c_str(), user_agent, headers, &sink, error);
		if (rc != 0) {
			curl_slist_free_all(headers);
			return -1;
		}
		if (sink.write_error) {
			if (error != nullptr)
				*error = "could not write the download";
			curl_slist_free_all(headers);
			return -1;
		}
		if (sink.code == 301 || sink.code == 302 || sink.code == 303
			|| sink.code == 307 || sink.code == 308) {
			current = NextUrl(current, sink.location);
			if (current.empty()) {
				if (error != nullptr)
					*error = "refusing a redirect off kansoos.com";
				curl_slist_free_all(headers);
				return -1;
			}
			continue;
		}
		if (got != nullptr) {
			got->code = sink.code;
			got->etag = sink.etag;
		}
		curl_slist_free_all(headers);
		if (sink.code != 200 && sink.code != 304) {
			if (error != nullptr) {
				char buf[64];
				snprintf(buf, sizeof(buf), "server returned %ld", sink.code);
				*error = buf;
			}
			return -1;
		}
		if (progress != nullptr)
			progress(progress_user, sink.got, max_bytes);
		return 0;
	}
	if (error != nullptr)
		*error = "too many redirects";
	curl_slist_free_all(headers);
	return -1;
}

}  // namespace

int
HttpGet(const char *url, const char *if_none_match, uint64_t max_bytes,
	const char *user_agent, HttpBody *out)
{
	if (out == nullptr)
		return -1;
	out->code = 0;
	out->body.clear();
	out->etag.clear();
	out->error.clear();
	int rc = Fetch(url, if_none_match, max_bytes, user_agent, -1, &out->body,
		out, nullptr, nullptr, &out->error);
	if (rc != 0)
		out->body.clear();
	if (out->code == 304)
		out->body.clear();
	return rc;
}

int
HttpSave(const char *url, int fd, uint64_t max_bytes, const char *user_agent,
	HttpProgress progress, void *progress_user, std::string *error)
{
	if (fd < 0 || max_bytes == 0) {
		if (error != nullptr)
			*error = "the catalog did not name a size";
		return -1;
	}
	HttpBody got;
	int rc = Fetch(url, nullptr, max_bytes, user_agent, fd, nullptr, &got,
		progress, progress_user, error);
	if (rc != 0)
		return -1;
	if (got.code != 200) {
		if (error != nullptr)
			*error = "the server did not send the package";
		return -1;
	}
	return 0;
}
