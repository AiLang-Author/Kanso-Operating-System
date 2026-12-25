/*
 * Copyright 2026, The Kanso OS Authors.
 * Distributed under the terms of the MIT License.
 */


// The functions behind the PRINT, TRACE, ASSERT and DEBUGGER macros of
// <Debug.h>. A program that defines DEBUG calls them.


#include <Debug.h>

#include <stdarg.h>
#include <stdio.h>


bool _rtDebugFlag = true;


bool
_setDebugFlag(bool flag)
{
	bool previous = _rtDebugFlag;
	_rtDebugFlag = flag;
	return previous;
}


int
_debugPrintf(const char* format, ...)
{
	if (!_rtDebugFlag)
		return 0;

	va_list args;
	va_start(args, format);
	int length = vprintf(format, args);
	va_end(args);
	return length;
}


int
_debuggerAssert(const char* file, int line, const char* message)
{
	char text[1024];
	snprintf(text, sizeof(text), "Assert failed: File: %s, Line: %d, %s",
		file, line, message);
	debugger(text);
	return 0;
}
