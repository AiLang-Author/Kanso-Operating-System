#ifndef KANSO_OBEX_PUSH_H
#define KANSO_OBEX_PUSH_H

#include <sys/types.h>

#include <string>
#include <vector>

#include "ObexLink.h"

namespace Bluetooth {

// The object push client: sends files.
class ObexPush : public ObexLink {
public:
								ObexPush(int socket,
									std::function<bool()> canceled);

			// Each returns the OBEX response code, or -1 when the link failed.
			int					Connect();
			// read() returns the bytes read, 0 at the end, or -1. A file that
			// cannot be read to its end breaks the link, so the other side
			// never takes half a file for a whole one.
			int					Put(const std::string& name, uint32 size,
									std::function<ssize_t(uint8*, size_t)> read);
			void				Disconnect();

	static	constexpr int		kSuccess = 0x20;

	virtual	void				Event(struct obex_object* object, int command,
									int event, int response);

private:
			int					_Run(struct obex_object* object, int seconds);

			std::function<ssize_t(uint8*, size_t)> fRead;
			std::vector<uint8>	fChunk;
			bool				fDone;
			int					fResponse;
};

// UTF-8 to the big-endian UTF-16, with its final zero, that OBEX names use.
std::vector<uint8> ObexName(const std::string& name);

}

#endif
