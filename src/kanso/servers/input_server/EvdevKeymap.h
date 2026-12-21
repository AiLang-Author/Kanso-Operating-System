#pragma once

#include "EvdevTranslate.h"

#include <Keymap.h>

struct KeymapState {
	BKeymap				map;
	uint8				activeDead;
};

status_t EvdevKeymapLoad(KeymapState* state);
int EvdevKeymapHook(uint32_t key, uint32_t modifiers, char* bytes, int capacity,
	int32_t* rawChar, void* user);

// /etc/kanso/keymap holds one filename. On success path is the absolute
// file under /usr/share/kanso/Keymaps. name may be NULL.
bool EvdevSystemKeymapPath(char* path, size_t pathCap, char* name, size_t nameCap);
