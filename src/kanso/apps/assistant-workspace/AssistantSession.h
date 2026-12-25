/* Saved chats and the note passed between the workspace and settings.
 * Session ids are a single path segment: letters, digits, hyphen, underscore.
 */
#ifndef ASSISTANT_SESSION_H
#define ASSISTANT_SESSION_H

#include <SupportDefs.h>

class BMessage;

static const uint32 kSessionNew = 'snew';
static const uint32 kSessionOpen = 'sopn';
static const uint32 kSessionsChanged = 'schg';

struct SessionInfo {
	char id[96];
	char title[96];
	char model[160];
	int turns;
	long mtime;
};

bool assistant_dir(char* dir, size_t n);
bool assistant_read_line(const char* leaf, char* buf, size_t n);
bool session_id_ok(const char* id);
bool session_new_id(char* id, size_t n);
bool session_save(const char* id, const char* title, const char* model,
	int turns, const char* transcript);
bool session_load(const char* id, char* title, size_t title_n,
	char* model, size_t model_n, int* turns, char** transcript);
bool session_read_current(char* id, size_t n);
bool session_write_current(const char* id);
int session_list(SessionInfo* rows, int cap);
void assistant_post(const char* title, BMessage* message);

#endif
