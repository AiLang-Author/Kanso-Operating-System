/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/
#include "SDL_internal.h"

#ifdef SDL_JOYSTICK_HAIKU

/* The joystick driver for Kanso OS, on BJoystick.

   A pad is known to SDL by the ids the kernel has for it, so the list in
   SDL_gamepad_db.h knows its buttons; a pad that is not in the list gets a
   layout from the evdev codes of its buttons and axes.

   "joystickN" is only a place in the list of the pads that are there now, and
   changes when another one leaves. */

#include <linux/input.h>

#include <device/Joystick.h>

extern "C"
{

#include "../SDL_sysjoystick.h"
#include "../SDL_joystick_c.h"

}

/* Kanso OS R5 and older have a BJoystick without axes, hats and ids. A program
   with this library has to start there too, only without controllers: these
   calls may be missing, and HaveJoystickKit() is asked before any is made.
   (In assembler, since GCC has no way to say it of a class's functions.) */
__asm__(
    ".weak _ZN9BJoystick9CountAxesEv\n"
    ".weak _ZN9BJoystick9CountHatsEv\n"
    ".weak _ZN9BJoystick13GetAxisValuesEPsi\n"
    ".weak _ZN9BJoystick12GetHatValuesEPhi\n"
    ".weak _ZN9BJoystick17GetControllerNameEPcm\n"
    ".weak _ZN9BJoystick15GetControllerIDEPtS0_S0_S0_\n"
    ".weak _ZN9BJoystick10ButtonCodeEi\n"
    ".weak _ZN9BJoystick8AxisCodeEi\n");

// The newest of them, by its name in the library
extern "C" void kanso_joystick_kit(void) __asm__("_ZN9BJoystick8AxisCodeEi") __attribute__((weak));

static bool HaveJoystickKit(void)
{
    return kanso_joystick_kit != NULL;
}

// How often to look for pads that came or went
#define DETECT_INTERVAL_MS 1000

// A pad that SDL has been told about
typedef struct Pad
{
    SDL_JoystickDevice *device;
    SDL_JoystickID instance_id;
    SDL_GUID guid;
    char port[B_OS_NAME_LENGTH];
    char name[128];
    bool lost;    // it stopped answering
    bool present; // (while looking) it is still there
    bool has_mapping;
    SDL_GamepadMapping mapping;
    struct Pad *next;
} Pad;

struct joystick_hwdata
{
    BJoystick *stick;
    uint8 *new_hats;
    int16 *new_axes;
};

static Pad *pads;
static int32 last_count;
static bool look_again;
static Uint64 last_look;

static int FindCode(int32 (BJoystick::*code_of)(int32), BJoystick *stick, int32 count, int code)
{
    for (int32 i = 0; i < count; ++i) {
        if ((stick->*code_of)(i) == code) {
            return (int)i;
        }
    }
    return -1;
}

static bool MapInput(SDL_InputMapping *out, EMappingKind kind, int index)
{
    if (index < 0) {
        return false;
    }
    out->kind = kind;
    out->target = (Uint8)index;
    return true;
}

/* A layout by the kernel's gamepad conventions (as the Linux driver's), for a
   pad SDL's list does not have */
static bool MapByCodes(BJoystick *stick, Uint16 vendor, SDL_GamepadMapping *out)
{
    const int32 buttons = stick->CountButtons();
    const int32 axes = stick->CountAxes();
#define BUTTON(field, code) MapInput(&out->field, EMappingKind_Button, FindCode(&BJoystick::ButtonCode, stick, buttons, code))
#define AXIS(field, code)   MapInput(&out->field, EMappingKind_Axis, FindCode(&BJoystick::AxisCode, stick, axes, code))

    SDL_zerop(out);
    if (!BUTTON(a, BTN_SOUTH)) {
        return false; // not a gamepad
    }
    BUTTON(b, BTN_EAST);
    // Sony's pads name these two by their place, the others by their letter
    BUTTON(x, vendor == 0x054c ? BTN_WEST : BTN_X);
    BUTTON(y, vendor == 0x054c ? BTN_NORTH : BTN_Y);
    BUTTON(back, BTN_SELECT);
    BUTTON(start, BTN_START);
    BUTTON(guide, BTN_MODE);
    BUTTON(leftstick, BTN_THUMBL);
    BUTTON(rightstick, BTN_THUMBR);
    BUTTON(leftshoulder, BTN_TL);
    BUTTON(rightshoulder, BTN_TR);

    AXIS(leftx, ABS_X);
    AXIS(lefty, ABS_Y);
    // The right stick is RX and RY, or Z and RZ on pads made for Android
    const bool right_stick = AXIS(rightx, ABS_RX) && AXIS(righty, ABS_RY);
    if (!right_stick) {
        AXIS(rightx, ABS_Z);
        AXIS(righty, ABS_RZ);
    }
    if (!AXIS(lefttrigger, ABS_BRAKE) && !(right_stick && AXIS(lefttrigger, ABS_Z))) {
        BUTTON(lefttrigger, BTN_TL2);
    }
    if (!AXIS(righttrigger, ABS_GAS) && !(right_stick && AXIS(righttrigger, ABS_RZ))) {
        BUTTON(righttrigger, BTN_TR2);
    }

    if (stick->CountHats() > 0) {
        MapInput(&out->dpup, EMappingKind_Hat, SDL_HAT_UP);
        MapInput(&out->dpright, EMappingKind_Hat, SDL_HAT_RIGHT);
        MapInput(&out->dpdown, EMappingKind_Hat, SDL_HAT_DOWN);
        MapInput(&out->dpleft, EMappingKind_Hat, SDL_HAT_LEFT);
    }
#undef BUTTON
#undef AXIS
    return true;
}

static void AddPad(const char *port, const char *name, SDL_GUID guid, const SDL_GamepadMapping *mapping)
{
    Pad *pad = (Pad *)SDL_calloc(1, sizeof(*pad));
    if (!pad) {
        return;
    }
    SDL_JoystickDevice *device = SDL_CreateJoystickDevice(&SDL_HAIKU_JoystickDriver, 0);
    if (!device) {
        SDL_free(pad);
        return;
    }
    device->name = SDL_strdup(name);
    device->path = SDL_strdup(port);
    if (!device->name || !device->path) {
        SDL_DestroyJoystickDevice(device);
        SDL_free(pad);
        return;
    }
    device->guid = guid;
    device->internal = (SDL_JoystickDeviceData *)pad;

    pad->device = device;
    pad->guid = guid;
    pad->present = true;
    SDL_strlcpy(pad->port, port, sizeof(pad->port));
    SDL_strlcpy(pad->name, name, sizeof(pad->name));
    if (mapping) {
        pad->mapping = *mapping;
        pad->has_mapping = true;
    }
    Pad **end = &pads;
    while (*end) {
        end = &(*end)->next;
    }
    *end = pad;
    pad->instance_id = SDL_AddJoystickDevice(device);
}

// The pad SDL has already been told about, now at `port`
static bool KeepPad(const char *port, const char *name, SDL_GUID guid)
{
    for (Pad *pad = pads; pad; pad = pad->next) {
        if (pad->present || pad->lost || SDL_memcmp(&pad->guid, &guid, sizeof(guid)) != 0 ||
            SDL_strcmp(pad->name, name) != 0) {
            continue;
        }
        pad->present = true;
        if (SDL_strcmp(pad->port, port) != 0) {
            char *path = SDL_strdup(port);
            SDL_strlcpy(pad->port, port, sizeof(pad->port));
            if (path) {
                SDL_free(pad->device->path);
                pad->device->path = path;
            }
        }
        return true;
    }
    return false;
}

static void RemovePads(bool only_lost)
{
    Pad **link = &pads;

    while (*link) {
        Pad *pad = *link;
        if (pad->lost || (!only_lost && !pad->present)) {
            *link = pad->next;
            SDL_RemoveJoystickDevice(pad->instance_id);
            SDL_free(pad);
        } else {
            link = &pad->next;
        }
    }
}

static void LookForPads(void)
{
    typedef struct
    {
        char port[B_OS_NAME_LENGTH];
        char name[128];
        SDL_GUID guid;
        bool has_mapping, known;
        SDL_GamepadMapping mapping;
    } Found;

    BJoystick joystick;
    const int32 count = joystick.CountDevices();
    Found *found = count > 0 ? (Found *)SDL_calloc(count, sizeof(*found)) : NULL;
    int32 nfound = 0;
    bool unsure = false; // a pad is there but did not open

    last_count = count;
    look_again = false;
    if (count > 0 && !found) {
        return;
    }
    for (Pad *pad = pads; pad; pad = pad->next) {
        pad->present = false;
    }
    for (int32 i = 0; i < count; ++i) {
        Found *pad = &found[nfound];
        uint16 bus = 0, vendor = 0, product = 0, version = 0;

        if (joystick.GetDeviceName(i, pad->port, sizeof(pad->port)) != B_OK || joystick.Open(pad->port) != B_OK) {
            unsure = true;
            continue;
        }
        if (joystick.GetControllerName(pad->name, sizeof(pad->name)) != B_OK || !pad->name[0]) {
            SDL_strlcpy(pad->name, "Controller", sizeof(pad->name));
        }
        joystick.GetControllerID(&bus, &vendor, &product, &version);
        if (!SDL_ShouldIgnoreJoystick(vendor, product, version, pad->name)) {
            pad->guid = SDL_CreateJoystickGUID(bus, vendor, product, version, NULL, pad->name, 0, 0);
            pad->has_mapping = MapByCodes(&joystick, vendor, &pad->mapping);
            pad->known = KeepPad(pad->port, pad->name, pad->guid);
            ++nfound;
        }
        joystick.Close();
    }

    RemovePads(unsure);
    look_again = unsure;
    for (int32 i = 0; i < nfound; ++i) {
        if (!found[i].known) {
            AddPad(found[i].port, found[i].name, found[i].guid, found[i].has_mapping ? &found[i].mapping : NULL);
        }
    }
    SDL_free(found);
}

static bool HAIKU_JoystickInit(void)
{
    if (HaveJoystickKit()) {
        LookForPads();
        last_look = SDL_GetTicks();
    }
    return true;
}

static void HAIKU_JoystickDetect(void)
{
    const Uint64 now = SDL_GetTicks();

    if (!HaveJoystickKit() || now - last_look < DETECT_INTERVAL_MS) {
        return;
    }
    last_look = now;
    if (look_again || BJoystick().CountDevices() != last_count) {
        LookForPads();
    }
}

static bool HAIKU_JoystickGetGamepadMapping(SDL_JoystickDevice *device, SDL_GamepadMapping *out)
{
    const Pad *pad = (const Pad *)device->internal;

    if (!pad->has_mapping) {
        return false;
    }
    *out = pad->mapping;
    return true;
}

static void HAIKU_JoystickClose(SDL_Joystick *joystick)
{
    if (joystick->hwdata) {
        delete joystick->hwdata->stick;
        SDL_free(joystick->hwdata->new_hats);
        SDL_free(joystick->hwdata->new_axes);
        SDL_free(joystick->hwdata);
        joystick->hwdata = NULL;
    }
}

static bool HAIKU_JoystickOpen(SDL_Joystick *joystick, SDL_JoystickDevice *device)
{
    const Pad *pad = (const Pad *)device->internal;

    joystick->hwdata = (struct joystick_hwdata *)SDL_calloc(1, sizeof(*joystick->hwdata));
    if (!joystick->hwdata) {
        return false;
    }
    BJoystick *stick = joystick->hwdata->stick = new BJoystick;
    if (stick->Open(pad->port) != B_OK) {
        HAIKU_JoystickClose(joystick);
        return SDL_SetError("Unable to open joystick");
    }

    joystick->nbuttons = stick->CountButtons();
    joystick->naxes = stick->CountAxes();
    joystick->nhats = stick->CountHats();
    joystick->hwdata->new_axes = (int16 *)SDL_calloc(joystick->naxes + 1, sizeof(int16));
    joystick->hwdata->new_hats = (uint8 *)SDL_calloc(joystick->nhats + 1, sizeof(uint8));
    if (!joystick->hwdata->new_hats || !joystick->hwdata->new_axes) {
        HAIKU_JoystickClose(joystick);
        return false;
    }
    return true;
}

static void HAIKU_JoystickUpdate(SDL_Joystick *joystick)
{
    // BJoystick's hats: 0 is centered, 1 is up, then clockwise
    static const Uint8 hat_map[9] = {
        SDL_HAT_CENTERED,
        SDL_HAT_UP,
        SDL_HAT_RIGHTUP,
        SDL_HAT_RIGHT,
        SDL_HAT_RIGHTDOWN,
        SDL_HAT_DOWN,
        SDL_HAT_LEFTDOWN,
        SDL_HAT_LEFT,
        SDL_HAT_LEFTUP
    };
    BJoystick *stick = joystick->hwdata->stick;
    int16 *axes = joystick->hwdata->new_axes;
    uint8 *hats = joystick->hwdata->new_hats;
    const Uint64 timestamp = SDL_GetTicksNS();

    if (stick->Update() != B_OK) {
        // It is gone: HAIKU_JoystickDetect tells SDL, and finds it if it comes back
        for (Pad *pad = pads; pad; pad = pad->next) {
            if (pad->instance_id == joystick->instance_id) {
                pad->lost = true;
                look_again = true;
            }
        }
        return;
    }
    stick->GetAxisValues(axes);
    stick->GetHatValues(hats);
    const uint32 buttons = stick->ButtonValues();

    for (int i = 0; i < joystick->naxes; ++i) {
        SDL_SendJoystickAxis(timestamp, joystick, i, axes[i]);
    }
    for (int i = 0; i < joystick->nhats; ++i) {
        SDL_SendJoystickHat(timestamp, joystick, i, hats[i] < SDL_arraysize(hat_map) ? hat_map[hats[i]] : SDL_HAT_CENTERED);
    }
    for (int i = 0; i < joystick->nbuttons; ++i) {
        SDL_SendJoystickButton(timestamp, joystick, i, ((buttons >> i) & 1) != 0);
    }
}

static void HAIKU_JoystickQuit(void)
{
    // (SDL has already freed the devices)
    while (pads) {
        Pad *next = pads->next;
        SDL_free(pads);
        pads = next;
    }
    last_count = 0;
    look_again = false;
}

// This file is compiled as C++, so don't use designated initializers here
SDL_JoystickDriver SDL_HAIKU_JoystickDriver = {
    HAIKU_JoystickInit,
    NULL, // InitUpdates
    NULL, // QuitUpdates
    NULL, // QueryDevices
    HAIKU_JoystickDetect,
    NULL, // PrepareDevice
    NULL, // UpdateSteamVirtualGamepadSlot
    HAIKU_JoystickGetGamepadMapping,
    HAIKU_JoystickOpen,
    NULL, // Rumble
    NULL, // RumbleTriggers
    NULL, // SetLED
    NULL, // SendEffect
    NULL, // SetSensorsEnabled
    NULL, // SetPlayerIndex
    HAIKU_JoystickUpdate,
    HAIKU_JoystickClose,
    HAIKU_JoystickQuit
};

#endif // SDL_JOYSTICK_HAIKU
