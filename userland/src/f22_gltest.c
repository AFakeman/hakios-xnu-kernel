/* SPDX-License-Identifier: MIT
 * With boot-arg f22_gltest=1 (and mali=1, the redwood Mali driver): after a pause, run the reference
 * userland's gl_test (one triangle through Mesa's panfrost on the Mali) at the panel's size and copy
 * every line it prints into the kernel's log (kern.redwood.say), where the saved log keeps it.
 */
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>
extern char **environ;
int main(void) {
	char args[2048] = ""; size_t size = sizeof(args) - 1;
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) || !strstr(args, "f22_gltest=1")) return 0;
	sleep(25);
	int out[2];
	if (pipe(out)) return 1;
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, out[1], 1);
	posix_spawn_file_actions_adddup2(&actions, out[1], 2);
	posix_spawn_file_actions_addclose(&actions, out[0]);
	char *argv[] = { "/redwood/bin/gl_test", "8", "640", "960", NULL };
	pid_t pid;
	int ret = posix_spawn(&pid, argv[0], &actions, NULL, argv, environ);
	close(out[1]);
	char line[600];
	snprintf(line, sizeof(line), "f22gltest: gl_test started: %d\n", ret);
	sysctlbyname("kern.redwood.say", NULL, NULL, line, strlen(line));
	FILE *f = fdopen(out[0], "r");
	while (f && fgets(line + 11, sizeof(line) - 11, f)) {
		memcpy(line, "f22gltest: ", 11);
		sysctlbyname("kern.redwood.say", NULL, NULL, line, strlen(line));
	}
	return 0;
}
