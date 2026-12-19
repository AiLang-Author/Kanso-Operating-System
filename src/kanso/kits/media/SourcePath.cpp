#include <ReaderPlugin.h>

#include <mutex>
#include <string>
#include <unordered_map>

namespace {

std::mutex gLock;
std::unordered_map<BDataIO*, std::string> gPaths;
thread_local std::string gCopy;

}

extern "C" __attribute__((visibility("default")))
void kanso_media_note_source(BDataIO* source, const char* path)
{
	if (source == NULL)
		return;
	std::lock_guard<std::mutex> guard(gLock);
	if (path == NULL || path[0] == '\0')
		gPaths.erase(source);
	else
		gPaths[source] = path;
}

extern "C" __attribute__((visibility("default")))
const char* kanso_media_source_path(BDataIO* source)
{
	if (source == NULL)
		return NULL;
	std::lock_guard<std::mutex> guard(gLock);
	std::unordered_map<BDataIO*, std::string>::const_iterator it
		= gPaths.find(source);
	if (it == gPaths.end())
		return NULL;
	// The map lock drops when we return. The copy lives until this thread
	// asks again.
	gCopy = it->second;
	return gCopy.c_str();
}
