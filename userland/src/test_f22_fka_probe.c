/* SPDX-License-Identifier: MIT
 * Host-only checks: every OS interaction is replaced before the probe is
 * included, especially reboot. Never invoke the real host shutdown API. */
#include <assert.h>
#include <errno.h>
#include <mach/mach.h>
#include <notify.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>
static const char *args;
static int ctl_error,registration_error,receive_error,registrations,receives,halts,halt_flags;
static int fake_ctl(const char *n,void *old,size_t *size,void *value,size_t length) {
    (void)value;(void)length;assert(!strcmp(n,"kern.bootargs"));
    if (ctl_error) return -1;
    assert(strlen(args)<*size);strcpy(old,args);*size=strlen(args)+1;return 0;
}
static uint32_t fake_register(const char *n,mach_port_t *port,int flags,int *token) {
    assert(!strcmp(n,"com.redwood.f22.keyboard.probe.done") && !flags);registrations++;*port=42;*token=9;return registration_error;
}
static mach_msg_return_t fake_receive(mach_msg_header_t *msg,mach_msg_option_t options,mach_msg_size_t send,
    mach_msg_size_t size,mach_port_name_t port,mach_msg_timeout_t timeout,mach_port_name_t notify) {
    (void)msg;(void)size;(void)notify;assert(options==MACH_RCV_MSG && !send && port==42 && timeout==MACH_MSG_TIMEOUT_NONE);
    receives++;return receive_error;
}
static uint32_t fake_cancel(int token) {assert(token==9);return 0;}
static unsigned fake_sleep(unsigned seconds) {assert(seconds==1);return 0;}
static void fake_sync(void) {}
static int fake_reboot(int flags) {halts++;halt_flags=flags;errno=EPERM;return -1;}
#define sysctlbyname fake_ctl
#define notify_register_mach_port fake_register
#define mach_msg fake_receive
#define notify_cancel fake_cancel
#define sleep fake_sleep
#define sync fake_sync
#define reboot fake_reboot
#define main probe_main
#include "f22_fka_probe.c"
#undef main
int main(void) {
    args="f22_fka=1 cpus=8";assert(!probe_main() && !registrations && !halts);
    args="f22_probe=10";assert(!probe_main() && !registrations && !halts);
    args="other=f22_probe=1";assert(!probe_main() && !registrations && !halts);
    args="cpus=8 f22_probe=1 f22_fka=1";registration_error=1;
    assert(probe_main()==2 && registrations==1 && !receives && !halts);
    registration_error=0;receive_error=KERN_FAILURE;
    assert(probe_main()==3 && receives==1 && !halts);
    receive_error=KERN_SUCCESS;
    assert(probe_main()==4 && halts==1 && halt_flags==0x08);
    ctl_error=1;assert(probe_main()==1 && halts==1);
    puts("PASS: normal boots and failed captures never halt; completed opt-in capture requests RB_HALT");
}
