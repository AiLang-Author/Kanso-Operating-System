/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */

#include "UrlOpener.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <Message.h>
#include <Roster.h>

#include <RegistrarDefs.h>

using BPrivate::B_REG_ERROR;
using BPrivate::B_REG_SUCCESS;

namespace kanso {
namespace url_opener {

namespace {

const char* const kSchemes[] = {"http", "https", "mailto"};

struct LaunchJob {
	BString url;
	BString mimeType;
};

bool
SchemeListed(const char* scheme, size_t length)
{
	for (const char* listed : kSchemes) {
		if (strlen(listed) == length && strncmp(listed, scheme, length) == 0)
			return true;
	}
	return false;
}

bool
TextClean(const char* text, size_t length)
{
	for (size_t i = 0; i < length; i++) {
		unsigned char c = static_cast<unsigned char>(text[i]);
		if (c <= 0x20 || c == 0x7f)
			return false;
	}
	return true;
}

void*
LaunchThread(void* data)
{
	LaunchJob* job = static_cast<LaunchJob*>(data);
	const char* args[] = {job->url.String()};
	status_t error = be_roster->Launch(job->mimeType.String(), 1, args);
	if (error != B_OK && error != B_ALREADY_RUNNING) {
		fprintf(stderr, "registrar: open url via %s: %s\n",
			job->mimeType.String(), strerror(error));
	}
	delete job;
	return NULL;
}

}	// namespace


bool
UrlAllowed(const char* url, BString* mimeType)
{
	if (url == NULL)
		return false;
	size_t length = strnlen(url, kMaxLength + 1);
	if (length == 0 || length > kMaxLength || !TextClean(url, length))
		return false;
	const char* colon = strchr(url, ':');
	if (colon == NULL || !SchemeListed(url, colon - url))
		return false;
	mimeType->SetTo("application/x-vnd.Be.URL.");
	mimeType->Append(url, colon - url);
	return true;
}


status_t
UrlStart(const char* url, const BString& mimeType)
{
	LaunchJob* job = new LaunchJob{url, mimeType};
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	pthread_t thread;
	int error = pthread_create(&thread, &attr, LaunchThread, job);
	pthread_attr_destroy(&attr);
	if (error != 0) {
		delete job;
		return B_FROM_POSIX_ERROR(error);
	}
	return B_OK;
}


void
HandleOpenUrl(BMessage* request)
{
	const char* url = NULL;
	BString mimeType;
	status_t error = B_BAD_VALUE;
	if (request->FindString("url", &url) == B_OK
		&& UrlAllowed(url, &mimeType)) {
		error = UrlStart(url, mimeType);
	}

	BMessage reply(error == B_OK ? B_REG_SUCCESS : B_REG_ERROR);
	if (error != B_OK)
		reply.AddInt32("error", error);
	request->SendReply(&reply);
}

}	// namespace url_opener
}	// namespace kanso
