#include "core/session_user.h"

#include <stdio.h>
#include <stdlib.h>

namespace kanso {
namespace {

bool
ident_byte(unsigned char c, bool first)
{
	if (c >= 'A' && c <= 'Z')
		return true;
	if (c >= 'a' && c <= 'z')
		return true;
	if (c == '_')
		return true;
	if (!first && c >= '0' && c <= '9')
		return true;
	return false;
}

std::string
read_session_file()
{
	const char* path = getenv("KANSO_SESSION_FILE");
	if (path == nullptr || path[0] == '\0')
		path = "/run/kanso/session-user";
	FILE* file = fopen(path, "r");
	if (file == nullptr)
		return {};
	char buf[64];
	size_t n = fread(buf, 1, sizeof(buf), file);
	int extra = fgetc(file);
	fclose(file);
	if (extra != EOF)
		return {};
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
		n--;
	if (n == 0 || n > 48)
		return {};
	if (!ident_byte(static_cast<unsigned char>(buf[0]), true))
		return {};
	for (size_t i = 1; i < n; i++) {
		if (!ident_byte(static_cast<unsigned char>(buf[i]), false))
			return {};
	}
	return std::string(buf, n);
}

}  // namespace

// A program starts after the sign-in and belongs to that user until it ends,
// so the file is read once.
static std::string&
session_user()
{
	static std::string cached = read_session_file();
	return cached;
}

std::string
SessionUserName()
{
	return session_user();
}

void
TestingReloadSessionUser()
{
	session_user() = read_session_file();
}

}  // namespace kanso
