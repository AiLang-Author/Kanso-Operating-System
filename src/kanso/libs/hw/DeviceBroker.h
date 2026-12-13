#pragma once

namespace kanso {

// Opens a display, input or console device node. root opens it itself.
// A session process asks PID 1 on \0kanso/init/devices; PID 1 checks the
// caller's uid and the path, opens the node and passes the fd back.
// "/dev/tty0" names the session's own console. PID 1 keeps the right to
// take these files away again when the session leaves the screen.
//
// flags: O_RDONLY or O_RDWR, plus O_NONBLOCK. The fd is always
// close-on-exec and never becomes a controlling terminal by itself.
// Returns the fd, or -errno.
int OpenDevice(const char* path, int flags);

}  // namespace kanso
