#include "EvdevKeymap.h"

#include "UsKeymap.h"

#include <DataIO.h>
#include <File.h>
#include <FindDirectory.h>
#include <Path.h>

#include <stdio.h>
#include <string.h>

#include <pthread.h>


static pthread_mutex_t sKeymapLock = PTHREAD_MUTEX_INITIALIZER;


static bool
keymap_name_ok(const char* name)
{
	if (name == NULL || name[0] == '\0')
		return false;
	size_t n = strlen(name);
	if (n < 8 || n > 240)
		return false;
	if (strcmp(name + n - 7, ".keymap") != 0)
		return false;
	if (strstr(name, "..") != NULL)
		return false;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)name[i];
		if (c < 32 || c == 127 || c == '/' || c == '\\')
			return false;
	}
	return true;
}


bool
EvdevSystemKeymapPath(char* path, size_t pathCap, char* name, size_t nameCap)
{
	if (path == NULL || pathCap < 64)
		return false;
	path[0] = '\0';
	if (name != NULL && nameCap > 0)
		name[0] = '\0';

	BFile file("/etc/kanso/keymap", B_READ_ONLY);
	if (file.InitCheck() != B_OK)
		return false;

	char raw[256];
	ssize_t n = file.Read(raw, sizeof(raw) - 1);
	if (n <= 0)
		return false;
	raw[n] = '\0';
	while (n > 0) {
		char c = raw[n - 1];
		if (c != '\n' && c != '\r' && c != ' ' && c != '\t')
			break;
		raw[--n] = '\0';
	}
	char* start = raw;
	while (*start == ' ' || *start == '\t')
		start++;
	if (!keymap_name_ok(start))
		return false;
	if (strlen("/usr/share/kanso/Keymaps/") + strlen(start) + 1 > pathCap)
		return false;
	if (name != NULL && nameCap > 0) {
		if (strlen(start) + 1 > nameCap)
			return false;
		snprintf(name, nameCap, "%s", start);
	}
	snprintf(path, pathCap, "/usr/share/kanso/Keymaps/%s", start);
	return true;
}


static status_t
load_unlocked(KeymapState* state)
{
	state->activeDead = 0;

	// Per-user Key_map wins. input_server writes that file from the
	// named system map on first boot, so this is the French (or other)
	// map rather than the baked US blob.
	BPath user;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &user) == B_OK) {
		user.Append("Key_map");
		if (state->map.SetTo(user.Path()) == B_OK)
			return B_OK;
	}

	char path[512];
	if (EvdevSystemKeymapPath(path, sizeof(path), NULL, 0)) {
		if (state->map.SetTo(path) == B_OK)
			return B_OK;
	}

	BMemoryIO stream(kUsInternationalKeymap, kUsInternationalKeymapSize);
	return state->map.SetTo(stream);
}


status_t
EvdevKeymapLoad(KeymapState* state)
{
	if (state == NULL)
		return B_BAD_VALUE;
	pthread_mutex_lock(&sKeymapLock);
	status_t err = load_unlocked(state);
	pthread_mutex_unlock(&sKeymapLock);
	return err;
}


static int
hook_unlocked(uint32_t key, uint32_t modifiers, char* bytes, int capacity,
	int32_t* rawChar, void* user)
{
	if (rawChar != NULL)
		*rawChar = -1;
	KeymapState* state = static_cast<KeymapState*>(user);
	if (state == NULL || bytes == NULL || capacity <= 0)
		return 0;

	uint8 newDead = 0;
	if (state->activeDead == 0)
		newDead = state->map.ActiveDeadKey(key, modifiers);

	char* text = NULL;
	int32 length = 0;
	if (newDead == 0) {
		state->map.GetChars(key, modifiers, state->activeDead, &text, &length);
	}

	char* rawText = NULL;
	int32 rawLength = 0;
	state->map.GetChars(key, 0, 0, &rawText, &rawLength);
	if (rawChar != NULL && rawLength > 0 && rawText != NULL)
		*rawChar = (int32_t)(uint8_t)rawText[0];

	int copied = 0;
	if (text != NULL && length > 0) {
		copied = length;
		if (copied > capacity)
			copied = capacity;
		memcpy(bytes, text, (size_t)copied);
	}

	if (newDead == 0)
		state->activeDead = 0;
	else
		state->activeDead = newDead;

	delete[] text;
	delete[] rawText;
	return copied;
}


int
EvdevKeymapHook(uint32_t key, uint32_t modifiers, char* bytes, int capacity,
	int32_t* rawChar, void* user)
{
	pthread_mutex_lock(&sKeymapLock);
	int copied = hook_unlocked(key, modifiers, bytes, capacity, rawChar, user);
	pthread_mutex_unlock(&sKeymapLock);
	return copied;
}
