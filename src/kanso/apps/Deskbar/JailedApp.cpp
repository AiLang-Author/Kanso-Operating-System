// In a jail runs the engine, not the program in the menu: VS Code's window
// is Chromium's "chrome". Its file has neither the name nor the icon.
#include "JailedApp.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>


static const JailedApp kJailedApps[] = {
	{ "iceweasel", "application/x-vnd.Kanso-Iceweasel", "Iceweasel",
		"/usr/bin/Iceweasel" },
	{ "mailhound", "application/x-vnd.kanso-mailhound", "Mail Hound",
		"/usr/bin/Mailhound" },
	{ "vscode", "application/x-vnd.Kanso-VSCodeLauncher", "VS Code",
		"/usr/bin/VSCode" },
};


// Steps over the digits at text. NULL when there are none.
static const char*
SkipNumber(const char* text)
{
	if (!isdigit((unsigned char)*text))
		return NULL;
	while (isdigit((unsigned char)*text))
		text++;
	return text;
}


const JailedApp*
JailedAppForCgroup(const char* cgroup)
{
	static const char kSession[] = "0::/kanso/session-";
	static const char kJail[] = "/jail-";

	if (cgroup == NULL || strncmp(cgroup, kSession, strlen(kSession)) != 0)
		return NULL;
	const char* at = SkipNumber(cgroup + strlen(kSession));
	if (at == NULL || strncmp(at, kJail, strlen(kJail)) != 0)
		return NULL;
	at += strlen(kJail);

	for (const JailedApp& app : kJailedApps) {
		size_t length = strlen(app.jail);
		if (strncmp(at, app.jail, length) != 0 || at[length] != '-')
			continue;
		const char* end = SkipNumber(at + length + 1);
		if (end != NULL && (*end == '\0' || *end == '\n' || *end == '/'))
			return &app;
	}
	return NULL;
}


const JailedApp*
JailedAppForTeam(int team)
{
	char path[64];
	snprintf(path, sizeof(path), "/proc/%d/cgroup", team);
	int file = open(path, O_RDONLY | O_CLOEXEC);
	if (file < 0)
		return NULL;
	char text[512];
	ssize_t length = read(file, text, sizeof(text) - 1);
	close(file);
	if (length <= 0)
		return NULL;
	text[length] = '\0';
	return JailedAppForCgroup(text);
}


const JailedApp*
JailedAppForSignature(const char* signature)
{
	if (signature == NULL)
		return NULL;
	for (const JailedApp& app : kJailedApps) {
		if (strcasecmp(app.signature, signature) == 0)
			return &app;
	}
	return NULL;
}
