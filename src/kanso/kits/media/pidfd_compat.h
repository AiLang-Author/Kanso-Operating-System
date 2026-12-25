// glibc 2.38 <sys/pidfd.h> declares pidfd_open and pidfd_send_signal
// without __BEGIN_DECLS. Included from C++, those names are mangled and
// the link fails. This is the one wrap. Delete it when Buildroot's
// glibc guards the declarations.
#ifndef KANSO_MEDIA_PIDFD_COMPAT_H
#define KANSO_MEDIA_PIDFD_COMPAT_H

extern "C" {
#include <sys/pidfd.h>
}

#endif
