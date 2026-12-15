/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */
#ifndef URL_OPENER_H
#define URL_OPENER_H

// B_REG_OPEN_URL: a session app (a jailed one included) hands the registrar
// a link. The registrar launches the scheme's preferred application with
// the link as its only argument. Nothing else crosses: no files, no
// environment, no other arguments.

#include <String.h>
#include <SupportDefs.h>

class BMessage;

namespace kanso {
namespace url_opener {

// True when url is http, https or mailto, at most kMaxLength bytes, with no
// control characters or spaces. Sets mimeType to
// application/x-vnd.Be.URL.<scheme>.
bool UrlAllowed(const char* url, BString* mimeType);

// Launches the preferred app on its own thread. The registrar's looper must
// stay free: BRoster::Launch sends the registrar requests and waits.
status_t UrlStart(const char* url, const BString& mimeType);

// B_REG_OPEN_URL handler: checks, starts, replies.
void HandleOpenUrl(BMessage* request);

static const size_t kMaxLength = 8192;

}	// namespace url_opener
}	// namespace kanso

#endif	// URL_OPENER_H
