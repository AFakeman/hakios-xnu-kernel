/* SPDX-License-Identifier: MIT
 * With boot-arg f22_soundtest=1 (and f22_audio=3, the speaker as /dev/redwood-audio's sink): once SpringBoard is up,
 * run the reference userland's sound_test as rc.jobs.sound does -- a 3 s tone (1000 Hz left, 440 Hz right), the lock
 * sound, a keyboard click and the fanfare, through AudioToolbox and the audio server -- and copy every line it prints
 * into the kernel's log (kern.redwood.say), beside the kernel's own "redwood-audio:" and "f22audio:" lines.
 * With f22_soundtest=2 (and f22_mic=3, the microphone as /dev/redwood-mic): once SpringBoard is up, a 1 s tone, then
 * record_test records 5 s the way an application does (AVAudioRecorder through the built-in microphone) and says how
 * loud each tenth of a second was; its lines go to the log beside the kernel's "f22mic:" ones, and are said again
 * every 15 s until the run ends (the USB log drops lines, the console's tail keeps only the last minutes).
 */
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;

static void say(const char *line) { sysctlbyname("kern.redwood.say", NULL, NULL, (void *)line, strlen(line)); }
static char kept[40][600];
static int kept_n;

static void run(char **argv, const char *tag) {
	int out[2];
	if (pipe(out)) return;
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, out[1], 1);
	posix_spawn_file_actions_adddup2(&actions, out[1], 2);
	posix_spawn_file_actions_addclose(&actions, out[0]);
	pid_t pid;
	int ret = posix_spawn(&pid, argv[0], &actions, NULL, argv, environ);
	close(out[1]);
	char line[600];
	snprintf(line, sizeof(line), "%s: %s started: %d\n", tag, argv[0], ret);
	say(line);
	size_t at = strlen(tag) + 2;
	FILE *f = fdopen(out[0], "r");
	while (f && fgets(line + at, sizeof(line) - at, f)) {
		memcpy(line, tag, at - 2);
		memcpy(line + at - 2, ": ", 2);
		say(line);
		if (kept_n < 40) strlcpy(kept[kept_n++], line, sizeof(kept[0]));
	}
	if (f) fclose(f);
	if (ret == 0) waitpid(pid, NULL, 0);
}

int main(void) {
	char args[2048] = ""; size_t size = sizeof(args) - 1;
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0)) return 0;
	if (strstr(args, "f22_soundtest=1")) {
		char *argv[] = { "/redwood/bin/sound_test", "springboard", "wait", "5", "tone", "3", "wait", "3", "system",
			"1100", "wait", "3", "system", "1104", "wait", "3", "file",
			"/System/Library/Audio/UISounds/New/Fanfare.caf", NULL };
		run(argv, "f22soundtest");
	} else if (strstr(args, "f22_soundtest=2")) {
		char *tone[] = { "/redwood/bin/sound_test", "springboard", "wait", "5", "tone", "1", "wait", "2", NULL };
		run(tone, "f22soundtest");
		char *record[] = { "/redwood/bin/record_test", "5", NULL };
		run(record, "f22soundtest");
		for (int round = 1;; round++) {
			sleep(15);
			for (int i = 0; i < kept_n; i++) {
				char line[640];
				snprintf(line, sizeof(line), "f22soundtest: (again %d) %s", round, kept[i] + 14);
				say(line);
			}
		}
	}
	return 0;
}
