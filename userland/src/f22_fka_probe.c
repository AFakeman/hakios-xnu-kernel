/* SPDX-License-Identifier: MIT
 * Root companion of the opt-in f22_probe=1 diagnostic. Wait for the injected
 * input probe's completion notification, then halt iOS (the loader returns to
 * Android). The loader timer remains only the failure recovery fallback.
 */
#include <mach/mach.h>
#include <notify.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define RB_HALT 0x08 /* XNU sys/reboot.h; absent from the iOS SDK */
extern int reboot(int);
#include <sys/sysctl.h>
#include <unistd.h>
int main(void) {
    char args[2048]="";size_t size=sizeof(args)-1;
    if (sysctlbyname("kern.bootargs",args,&size,NULL,0)) return 1;
    char *save,*part=strtok_r(args," \t",&save);bool enabled=false;
    for (;part;part=strtok_r(NULL," \t",&save)) if (!strcmp(part,"f22_probe=1")) enabled=true;
    if (!enabled) return 0;
    mach_port_t port=MACH_PORT_NULL;int token;
    if (notify_register_mach_port("com.redwood.f22.keyboard.probe.done",&port,0,&token)!=NOTIFY_STATUS_OK) return 2;
    printf("f22probe: waiting for input capture completion\n");fflush(stdout);
    struct { mach_msg_header_t header;char body[4096]; } message;
    if (mach_msg(&message.header,MACH_RCV_MSG,0,sizeof(message),port,MACH_MSG_TIMEOUT_NONE,MACH_PORT_NULL)!=KERN_SUCCESS) return 3;
    printf("f22probe: capture finished; shutting down iOS now\n");fflush(stdout);
    notify_cancel(token);sleep(1);sync();
    if (reboot(RB_HALT)) {perror("f22probe: halt");return 4;}
    return 0;
}
