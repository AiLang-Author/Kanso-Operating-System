/* Retarget libkanso's \0kanso/filetree connect at \0kanso/filetree-test.
   The running init owns the production name. This is for openfd_check only. */
#include <dlfcn.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <stddef.h>

int
connect(int fd, const struct sockaddr* addr, socklen_t len)
{
	static int (*real_connect)(int, const struct sockaddr*, socklen_t);
	if (real_connect == NULL)
		real_connect = (int (*)(int, const struct sockaddr*, socklen_t))
			dlsym(RTLD_NEXT, "connect");
	if (addr != NULL && addr->sa_family == AF_UNIX && len > 2) {
		const struct sockaddr_un* un = (const struct sockaddr_un*)addr;
		if (un->sun_path[0] == '\0'
			&& memcmp(un->sun_path + 1, "kanso/filetree", 14) == 0
			&& (len == (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 15)
				|| un->sun_path[15] == '\0')) {
			struct sockaddr_un neu;
			memset(&neu, 0, sizeof(neu));
			neu.sun_family = AF_UNIX;
			neu.sun_path[0] = '\0';
			memcpy(neu.sun_path + 1, "kanso/filetree-test", 19);
			socklen_t nlen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 20);
			return real_connect(fd, (struct sockaddr*)&neu, nlen);
		}
	}
	return real_connect(fd, addr, len);
}
