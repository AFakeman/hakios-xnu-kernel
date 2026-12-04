/* SPDX-License-Identifier: MIT
 * With boot-arg f22_camtest=1 (and f22_cam=6, the kernel's /dev/redwood-camera): after a pause, run the reference
 * userland's camera_test (60 frames read straight from the device, with its auto exposure) and camera_avtest (the
 * cameras AVFoundation lists, through libredwood-media.dylib's capture device in mediaserverd), and copy every line
 * they print into the kernel's log (kern.redwood.say), where the saved log keeps it.
 * With f22_camtest=2 instead: after the pause, have SpringBoard open Camera.app (camera://, battery_test, asked again until it does), whose
 * preview comes through mediaserverd's capture stack; boot-arg fbshot=SECONDS shows the screen in the log.
 */
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
static void say(const char *s) { sysctlbyname("kern.redwood.say", NULL, NULL, (void *)s, strlen(s)); }
static int run(char *const argv[]) {
	int out[2];
	if (pipe(out)) return -1;
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, out[1], 1);
	posix_spawn_file_actions_adddup2(&actions, out[1], 2);
	posix_spawn_file_actions_addclose(&actions, out[0]);
	pid_t pid;
	int ret = posix_spawn(&pid, argv[0], &actions, NULL, argv, environ);
	close(out[1]);
	char line[600];
	snprintf(line, sizeof(line), "f22camtest: %s started: %d\n", argv[0], ret);
	say(line);
	FILE *f = fdopen(out[0], "r");
	while (f && fgets(line + 12, sizeof(line) - 12, f)) {
		memcpy(line, "f22camtest: ", 12);
		say(line);
	}
	if (f) fclose(f);
	int status = 0;
	if (ret == 0) waitpid(pid, &status, 0);
	snprintf(line, sizeof(line), "f22camtest: %s ended: status %#x\n", argv[0], status);
	say(line);
	return ret ? -1 : status;
}
int main(void) {
	char args[2048] = ""; size_t size = sizeof(args) - 1;
	if (sysctlbyname("kern.bootargs", args, &size, NULL, 0)) return 0;
	if (strstr(args, "f22_camtest=2")) {
		/* SpringBoard refuses until its home screen is up (about two minutes after boot): ask every 10 s */
		char *open[] = { "/redwood/bin/battery_test", "open", "camera://", NULL };
		/* what MobileGestalt says of the cameras, which AVFoundation's device list goes by */
		char *mg[] = { "/redwood/bin/mg_test", "ProductType", "HWModelStr", "still-camera", "rear-facing-camera", "front-facing-camera",
			"video-camera", "camera-flash", "auto-focus-camera", "MGGetProductType", NULL };
		char *list[] = { "/redwood/bin/camera_avtest", NULL };
		sleep(20);
		run(mg);
		run(list);
		for (int i = 0; i < 24; i++) {
			sleep(10);
			if (run(open) == 0) break;
		}
		/* the first use of Camera.app asks for the location (for its photos' places): "Don't Allow", the last of the
		 * three buttons, once (with the prompt gone the same place is the shutter) */
		char *dismiss[] = { "/redwood/bin/rwtouch", "wait", "40", "tap", "0.5", "0.91", NULL };
		run(dismiss);
		return 0;
	}
	if (!strstr(args, "f22_camtest=1")) return 0;
	sleep(30);
	char *raw[] = { "/redwood/bin/camera_test", "raw", "60", NULL };
	run(raw);
	char *av[] = { "/redwood/bin/camera_avtest", NULL };
	run(av);
	return 0;
}
