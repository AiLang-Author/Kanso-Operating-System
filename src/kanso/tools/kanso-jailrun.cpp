// kanso-jailrun: start a program through load_image and wait for it.
//
//   kanso-jailrun <program> [argument...]
//
// A program the sandbox catalog lists runs in its jail (JAIL-001), the
// same way an app launches it. Prints the exit status. Used to run
// kanso-jailprobe exactly as the browser is run.

#include <OS.h>
#include <image.h>

#include <cstdio>
#include <unistd.h>

extern char** environ;

int
main(int argc, char** argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: kanso-jailrun <program> [argument...]\n");
		return 2;
	}
	thread_id thread = load_image(argc - 1, const_cast<const char**>(argv + 1),
		const_cast<const char**>(environ));
	if (thread < B_OK) {
		fprintf(stderr, "kanso-jailrun: load_image failed (%d)\n",
			static_cast<int>(thread));
		return 1;
	}
	resume_thread(thread);
	status_t code = B_OK;
	status_t rc = wait_for_thread(thread, &code);
	if (rc != B_OK) {
		fprintf(stderr, "kanso-jailrun: wait failed (%d)\n",
			static_cast<int>(rc));
		return 1;
	}
	printf("kanso-jailrun: exit %d\n", static_cast<int>(code));
	return code == 0 ? 0 : 1;
}
