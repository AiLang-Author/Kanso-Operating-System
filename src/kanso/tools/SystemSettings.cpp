/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <kanso/SystemSettings.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>


namespace kanso {
namespace {

const size_t kMaxValue = 16384;
const int kTimeoutMs = 5000;


void
SetError(std::string* error, const std::string& text)
{
	if (error != NULL)
		*error = text;
}


bool
Token(const char* text)
{
	if (text == NULL || text[0] == '\0')
		return false;
	size_t n = strlen(text);
	if (n > 200)
		return false;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)text[i];
		if (c < 33 || c > 126)
			return false;
	}
	return true;
}


const char*
Helper()
{
	const char* path = getenv("KANSO_SETTINGS_BIN");
	if (path != NULL && path[0] != '\0')
		return path;
	return "/usr/lib/kanso/kanso-settings";
}


bool
WriteAll(int fd, const void* data, size_t n)
{
	const char* bytes = static_cast<const char*>(data);
	size_t off = 0;
	while (off < n) {
		ssize_t wrote = write(fd, bytes + off, n - off);
		if (wrote < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		if (wrote == 0)
			return false;
		off += (size_t)wrote;
	}
	return true;
}


bool
ReadAll(int fd, std::string* out)
{
	char buffer[4096];
	int waited = 0;
	while (out->size() < kMaxValue + 64) {
		pollfd pfd;
		pfd.fd = fd;
		pfd.events = POLLIN;
		pfd.revents = 0;
		int got = poll(&pfd, 1, 200);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		if (got == 0) {
			waited += 200;
			if (waited >= kTimeoutMs)
				return false;
			continue;
		}
		ssize_t n = read(fd, buffer, sizeof(buffer));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		if (n == 0)
			return true;
		out->append(buffer, (size_t)n);
		waited = 0;
	}
	return false;
}


// Runs the helper. On a timeout the child is killed. *status is the wait
// status, or -1 when the helper never ran.
bool
Run(const std::string& request, std::string* output, int* status)
{
	*status = -1;
	int toChild[2] = {-1, -1};
	int fromChild[2] = {-1, -1};
	// O_CLOEXEC so a missing helper, or any other exec, cannot inherit the
	// parent's ends. The child's dup2 onto stdin and stdout clears it there.
	if (pipe2(toChild, O_CLOEXEC) != 0)
		return false;
	if (pipe2(fromChild, O_CLOEXEC) != 0) {
		close(toChild[0]);
		close(toChild[1]);
		return false;
	}
	pid_t pid = fork();
	if (pid < 0) {
		close(toChild[0]);
		close(toChild[1]);
		close(fromChild[0]);
		close(fromChild[1]);
		return false;
	}
	if (pid == 0) {
		dup2(toChild[0], STDIN_FILENO);
		dup2(fromChild[1], STDOUT_FILENO);
		close(toChild[0]);
		close(toChild[1]);
		close(fromChild[0]);
		close(fromChild[1]);
		const char* path = Helper();
		const char* argv[] = {path, NULL};
		execv(path, const_cast<char**>(argv));
		_exit(127);
	}
	close(toChild[0]);
	close(fromChild[1]);
	// The helper may already have exited (it was missing, or it rejected
	// the request). A write to that pipe raises SIGPIPE. Ignore it for the
	// write, then put the previous disposition back. bluetooth_server also
	// ignores SIGPIPE for the whole process.
	void (*previous)(int) = signal(SIGPIPE, SIG_IGN);
	bool wrote = WriteAll(toChild[1], request.data(), request.size());
	if (previous != SIG_ERR)
		signal(SIGPIPE, previous);
	close(toChild[1]);
	bool read = wrote && ReadAll(fromChild[0], output);
	close(fromChild[0]);
	int waited = 0;
	for (;;) {
		int state = 0;
		pid_t done = waitpid(pid, &state, WNOHANG);
		if (done == pid) {
			*status = state;
			return read;
		}
		if (done < 0 && errno != EINTR)
			break;
		if (waited >= kTimeoutMs) {
			kill(pid, SIGKILL);
			waitpid(pid, &state, 0);
			*status = state;
			return false;
		}
		poll(NULL, 0, 50);
		waited += 50;
	}
	return false;
}


bool
Line(const std::string& text, size_t* at, std::string* line)
{
	if (*at > text.size())
		return false;
	size_t end = text.find('\n', *at);
	if (end == std::string::npos)
		return false;
	*line = text.substr(*at, end - *at);
	*at = end + 1;
	return true;
}


SettingsAnswer
Finish(const std::string& output, int status, std::string* value,
	std::vector<std::string>* names, std::string* error)
{
	if (status == -1 || !WIFEXITED(status)) {
		SetError(error, "the settings helper failed");
		return SettingsAnswer::kError;
	}
	// A database failure is printed ahead of the protocol line. Skip until
	// the line that is actually the answer.
	size_t at = 0;
	std::string kind;
	bool found = false;
	while (Line(output, &at, &kind)) {
		if (kind == "error" || kind == "none" || kind == "ok"
			|| kind == "value" || kind == "names") {
			found = true;
			break;
		}
	}
	if (!found) {
		SetError(error, "the settings helper failed");
		return SettingsAnswer::kError;
	}
	if (WEXITSTATUS(status) != 0 || kind == "error") {
		std::string why;
		if (kind == "error")
			Line(output, &at, &why);
		if (why.empty())
			why = "the settings helper failed";
		SetError(error, why);
		return SettingsAnswer::kError;
	}
	if (kind == "none") {
		if (at != output.size()) {
			SetError(error, "the settings helper failed");
			return SettingsAnswer::kError;
		}
		return SettingsAnswer::kNone;
	}
	if (kind == "ok") {
		if (at != output.size()) {
			SetError(error, "the settings helper failed");
			return SettingsAnswer::kError;
		}
		return SettingsAnswer::kValue;
	}
	if (kind == "value") {
		std::string length;
		if (value == NULL || !Line(output, &at, &length) || length.empty()) {
			SetError(error, "the settings answer was cut short");
			return SettingsAnswer::kError;
		}
		char* end = NULL;
		unsigned long n = strtoul(length.c_str(), &end, 10);
		if (end == NULL || *end != '\0' || n > kMaxValue
			|| output.size() - at != n) {
			SetError(error, "the settings answer was cut short");
			return SettingsAnswer::kError;
		}
		value->assign(output, at, n);
		return SettingsAnswer::kValue;
	}
	if (kind == "names") {
		std::string countText;
		if (names == NULL || !Line(output, &at, &countText)) {
			SetError(error, "the settings answer was cut short");
			return SettingsAnswer::kError;
		}
		char* end = NULL;
		unsigned long count = strtoul(countText.c_str(), &end, 10);
		if (end == NULL || *end != '\0' || count > 100000) {
			SetError(error, "the settings answer was cut short");
			return SettingsAnswer::kError;
		}
		names->clear();
		for (unsigned long i = 0; i < count; i++) {
			std::string name;
			if (!Line(output, &at, &name)) {
				SetError(error, "the settings answer was cut short");
				return SettingsAnswer::kError;
			}
			names->push_back(name);
		}
		if (at != output.size()) {
			SetError(error, "the settings helper failed");
			return SettingsAnswer::kError;
		}
		return SettingsAnswer::kValue;
	}
	SetError(error, "the settings helper failed");
	return SettingsAnswer::kError;
}


SettingsAnswer
Call(const std::string& request, std::string* value,
	std::vector<std::string>* names, std::string* error)
{
	std::string output;
	int status = -1;
	if (!Run(request, &output, &status)) {
		if (status == -1 && output.empty())
			SetError(error, "the settings helper is not there");
		else
			SetError(error, "the settings helper failed");
		return SettingsAnswer::kError;
	}
	return Finish(output, status, value, names, error);
}

}  // namespace


SettingsAnswer
SystemSettings::Get(const char* owner, const char* app, const char* name,
	std::string* value, std::string* error)
{
	if (!Token(owner) || !Token(app) || !Token(name) || value == NULL) {
		SetError(error, "bad request");
		return SettingsAnswer::kError;
	}
	std::string request = std::string("get\n") + owner + "\n" + app + "\n"
		+ name + "\n";
	return Call(request, value, NULL, error);
}


SettingsAnswer
SystemSettings::Put(const char* owner, const char* app, const char* name,
	bool secret, const std::string& value, std::string* error)
{
	if (!Token(owner) || !Token(app) || !Token(name)
		|| value.size() > kMaxValue) {
		SetError(error, value.size() > kMaxValue ? "too large" : "bad request");
		return SettingsAnswer::kError;
	}
	std::string request = std::string("put\n") + owner + "\n" + app + "\n"
		+ name + "\n" + (secret ? "1" : "0") + "\nraw\n"
		+ std::to_string(value.size()) + "\n" + value;
	return Call(request, NULL, NULL, error);
}


SettingsAnswer
SystemSettings::Delete(const char* owner, const char* app, const char* name,
	std::string* error)
{
	if (!Token(owner) || !Token(app) || !Token(name)) {
		SetError(error, "bad request");
		return SettingsAnswer::kError;
	}
	std::string request = std::string("del\n") + owner + "\n" + app + "\n"
		+ name + "\n";
	return Call(request, NULL, NULL, error);
}


SettingsAnswer
SystemSettings::List(const char* owner, const char* app,
	std::vector<std::string>* names, std::string* error)
{
	if (!Token(owner) || !Token(app) || names == NULL) {
		SetError(error, "bad request");
		return SettingsAnswer::kError;
	}
	std::string request = std::string("list\n") + owner + "\n" + app + "\n";
	return Call(request, NULL, names, error);
}


SettingsAnswer
SystemSettings::WifiSeen(const char* adapter, std::vector<std::string>* lines,
	std::string* error)
{
	if (!Token(adapter) || lines == NULL) {
		SetError(error, "bad request");
		return SettingsAnswer::kError;
	}
	return Call(std::string("wifi-seen\n") + adapter + "\n", NULL, lines,
		error);
}


SettingsAnswer
SystemSettings::SetWifiSeen(const char* adapter, const std::string& lines,
	std::string* error)
{
	if (!Token(adapter) || lines.size() > kMaxValue) {
		SetError(error, "bad request");
		return SettingsAnswer::kError;
	}
	return Call(std::string("wifi-saw\n") + adapter + "\n"
		+ std::to_string(lines.size()) + "\n" + lines, NULL, NULL, error);
}


SettingsAnswer
SystemSettings::Accounts(std::vector<std::string>* lines, std::string* error)
{
	if (lines == NULL) {
		SetError(error, "bad request");
		return SettingsAnswer::kError;
	}
	return Call("accounts\n", NULL, lines, error);
}

}  // namespace kanso
