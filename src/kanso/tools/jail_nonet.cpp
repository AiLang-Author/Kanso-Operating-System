#include "jail_nonet.h"

#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>

#include <errno.h>
#include <sched.h>
#include <unistd.h>
#include <stddef.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>

#include <vector>

bool
kanso_install_nonet_seccomp()
{
	std::vector<sock_filter> f;
	auto stmt = [&](unsigned short code, unsigned k) {
		f.push_back(BPF_STMT(code, k));
	};
	auto jump = [&](unsigned short code, unsigned k, unsigned char jt,
		unsigned char jf) {
		f.push_back(BPF_JUMP(code, k, jt, jf));
	};
	const unsigned eperm = SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA);
	const unsigned enosys = SECCOMP_RET_ERRNO | (ENOSYS & SECCOMP_RET_DATA);
	const unsigned eaf = SECCOMP_RET_ERRNO | (EAFNOSUPPORT & SECCOMP_RET_DATA);

	stmt(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
	jump(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0);
	stmt(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
	stmt(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
	jump(BPF_JMP | BPF_JGE | BPF_K, 0x40000000u, 0, 1);
	stmt(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);

	// io_uring_setup is not in this list. It returns ENOSYS below.
	// Enter and register stay EPERM: nothing has a ring to use.
	const long denied[] = {
		SYS_ptrace, SYS_process_vm_readv, SYS_process_vm_writev, SYS_kcmp,
		SYS_mount, SYS_umount2, SYS_pivot_root, SYS_chroot, SYS_setns,
		SYS_unshare,
#ifdef SYS_fsopen
		SYS_fsopen, SYS_fsconfig, SYS_fsmount, SYS_fspick, SYS_move_mount,
		SYS_open_tree,
#endif
#ifdef SYS_mount_setattr
		SYS_mount_setattr,
#endif
		SYS_kexec_load, SYS_kexec_file_load, SYS_init_module,
		SYS_finit_module, SYS_delete_module, SYS_reboot, SYS_swapon,
		SYS_swapoff, SYS_acct,
		SYS_bpf, SYS_perf_event_open, SYS_userfaultfd,
		SYS_io_uring_enter, SYS_io_uring_register,
		SYS_keyctl, SYS_add_key, SYS_request_key,
		SYS_open_by_handle_at, SYS_name_to_handle_at,
	};
	for (long nr : denied) {
		jump(BPF_JMP | BPF_JEQ | BPF_K, static_cast<unsigned>(nr), 0, 1);
		stmt(BPF_RET | BPF_K, eperm);
	}
	jump(BPF_JMP | BPF_JEQ | BPF_K, SYS_clone3, 0, 1);
	stmt(BPF_RET | BPF_K, enosys);
	const unsigned nsflags = CLONE_NEWNS | CLONE_NEWUSER | CLONE_NEWPID
		| CLONE_NEWNET | CLONE_NEWIPC | CLONE_NEWUTS | CLONE_NEWCGROUP;
	jump(BPF_JMP | BPF_JEQ | BPF_K, SYS_clone, 0, 4);
	stmt(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]));
	jump(BPF_JMP | BPF_JSET | BPF_K, nsflags, 0, 1);
	stmt(BPF_RET | BPF_K, eperm);
	stmt(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
	// Not ioctl: skip the five instructions of this block and land on
	// the no-net checks.
	jump(BPF_JMP | BPF_JEQ | BPF_K, SYS_ioctl, 0, 5);
	stmt(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[1]));
	jump(BPF_JMP | BPF_JEQ | BPF_K, TIOCSTI, 2, 0);
	jump(BPF_JMP | BPF_JEQ | BPF_K, TIOCLINUX, 1, 0);
	stmt(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
	stmt(BPF_RET | BPF_K, eperm);

	jump(BPF_JMP | BPF_JEQ | BPF_K, SYS_io_uring_setup, 0, 1);
	stmt(BPF_RET | BPF_K, enosys);

	// socket: not this syscall skips the load, the family test, and the
	// errno return. AF_UNIX skips those three plus socketpair's four
	// instructions and lands on ALLOW.
	jump(BPF_JMP | BPF_JEQ | BPF_K, SYS_socket, 0, 3);
	stmt(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]));
	jump(BPF_JMP | BPF_JEQ | BPF_K, AF_UNIX, 5, 0);
	stmt(BPF_RET | BPF_K, eaf);

	jump(BPF_JMP | BPF_JEQ | BPF_K, SYS_socketpair, 0, 3);
	stmt(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]));
	jump(BPF_JMP | BPF_JEQ | BPF_K, AF_UNIX, 1, 0);
	stmt(BPF_RET | BPF_K, eaf);
	stmt(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);

	struct sock_fprog prog = {static_cast<unsigned short>(f.size()), f.data()};
	return syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &prog) == 0;
}
