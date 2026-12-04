/* SPDX-License-Identifier: MIT
 * With boot-arg f22_soundtest=1 (and f22_audio=3, the speaker as /dev/redwood-audio's sink): once SpringBoard is up,
 * run the reference userland's sound_test as rc.jobs.sound does -- a 3 s tone (1000 Hz left, 440 Hz right), the lock
 * sound, a keyboard click and the fanfare, through AudioToolbox and the audio server -- and copy every line it prints
 * into the kernel's log (kern.redwood.say), beside the kernel's own "redwood-audio:" and "f22audio:" lines.
 */
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>
extern char **environ;
int main(void) {
	char args[2048] = ""; size_t size = sizeof(args) - 1;
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0) || !strstr(args, "f22_soundtest=1")) return 0;
	int out[2];
	if (pipe(out)) return 1;
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, out[1], 1);
	posix_spawn_file_actions_adddup2(&actions, out[1], 2);
	posix_spawn_file_actions_addclose(&actions, out[0]);
	char *argv[] = { "/redwood/bin/sound_test", "springboard", "wait", "5", "tone", "3", "wait", "3", "system", "1100",
		"wait", "3", "system", "1104", "wait", "3", "file", "/System/Library/Audio/UISounds/New/Fanfare.caf", NULL };
	pid_t pid;
	int ret = posix_spawn(&pid, argv[0], &actions, NULL, argv, environ);
	close(out[1]);
	char line[600];
	snprintf(line, sizeof(line), "f22soundtest: sound_test started: %d\n", ret);
	sysctlbyname("kern.redwood.say", NULL, NULL, line, strlen(line));
	FILE *f = fdopen(out[0], "r");
	while (f && fgets(line + 14, sizeof(line) - 14, f)) {
		memcpy(line, "f22soundtest: ", 14);
		sysctlbyname("kern.redwood.say", NULL, NULL, line, strlen(line));
	}
	return 0;
}
