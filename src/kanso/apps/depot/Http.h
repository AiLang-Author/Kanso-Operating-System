#ifndef DEPOT_HTTP_H
#define DEPOT_HTTP_H

#include <stdint.h>

#include <string>

// HTTPS only, and only kansoos.com. A redirect to any other host or
// scheme fails. The system CA bundle checks the certificate.

struct HttpBody {
	long code;
	std::string body;
	std::string etag;
	std::string error;
};

// Return 0 to keep going. Any other value stops the transfer.
typedef int (*HttpProgress)(void *user, uint64_t got, uint64_t total);

// 0 when the response is 200 or 304. 304 leaves body empty.
int HttpGet(const char *url, const char *if_none_match, uint64_t max_bytes,
	const char *user_agent, HttpBody *out);

// 0 when a 200 response was written to fd and did not pass max_bytes.
int HttpSave(const char *url, int fd, uint64_t max_bytes,
	const char *user_agent, HttpProgress progress, void *progress_user,
	std::string *error);

#endif
