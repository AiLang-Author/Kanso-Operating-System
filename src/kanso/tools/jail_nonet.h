#ifndef KANSO_JAIL_NONET_H
#define KANSO_JAIL_NONET_H

// The no-net profile keeps the host network namespace. An empty one would
// drop every abstract socket: ports, \0kanso/filetree, the registrar, the
// jail client, and media. jaild calls this after no_new_privs and
// immediately before fexecve.
//
// socket() and socketpair() are allowed for AF_UNIX only. Any other
// family returns EAFNOSUPPORT, so connect() to 1.1.1.1:443 cannot open a
// socket. io_uring_setup returns ENOSYS. The other denials are the ones
// InstallSeccomp already applies to a file jail, with that one errno
// changed.
bool kanso_install_nonet_seccomp();

#endif
