/* SPDX-License-Identifier: MIT
 * F22 Pro: start Full Keyboard Access without navigating Settings. /var is a
 * RAM filesystem on this bring-up, so its switch otherwise resets each boot.
 * Opt-in boot argument f22_fka=1, SpringBoard only. Symbols are checked against
 * the pinned iOS 16.5 SDK's libAccessibility exports before calling them.
 * Also record uncaught Objective-C exceptions in Preferences/FKA, whose stderr
 * and crash reports are otherwise lost on this port.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <notify.h>
#include "redwood_input.h"
#include "redwood_keyboard.h"
#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <mach/mach.h>
#include <signal.h>
#include <sys/ucontext.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

static char process[64];
static void log_line(const char *text) {
    char line[256];
    int n = snprintf(line, sizeof(line), "f22access: %s: %s", process, text);
    if (n < 0) return;
    size_t size = (size_t)n < sizeof(line) ? (size_t)n : sizeof(line)-1;
    write(2, line, size); write(2, "\n", 1);
    sysctlbyname("kern.redwood.say", NULL, NULL, line, size);
}
static bool boot_flag(const char *flag) {
    char args[2048] = "";
    size_t size = sizeof(args)-1;
    if (sysctlbyname("kern.bootargs", args, &size, NULL, 0)) return false;
    char *save, *part = strtok_r(args, " \t", &save);
    for (; part; part = strtok_r(NULL, " \t", &save)) if (!strcmp(part, flag)) return true;
    return false;
}

/* Keep a fault location even when UIKit replaces the NSException handler. Avoid
 * dereferencing a damaged frame pointer; ask the kernel to copy each frame. */
extern const void *_dyld_get_shared_cache_range(size_t *length);
static uintptr_t cache_slide;
static void fault(int sig, siginfo_t *info, void *raw) {
    ucontext_t *context = raw;
    char text[200];
    uintptr_t pc = 0, lr = 0, fp = 0;
    if (context && context->uc_mcontext) {
        pc = context->uc_mcontext->__ss.__pc;
        lr = context->uc_mcontext->__ss.__lr;
        fp = context->uc_mcontext->__ss.__fp;
    }
    snprintf(text,sizeof(text),"signal %d address %p pc %#lx lr %#lx (unslid)",sig,info ? info->si_addr : NULL,
        (unsigned long)(pc-cache_slide),(unsigned long)(lr-cache_slide));
    log_line(text);
    for (unsigned i=0;i<16 && fp && !(fp & 7);i++) {
        uintptr_t frame[2]; vm_size_t size = 0;
        if (vm_read_overwrite(mach_task_self(),(vm_address_t)fp,sizeof(frame),(vm_address_t)frame,&size) != KERN_SUCCESS || size != sizeof(frame)) break;
        snprintf(text,sizeof(text),"frame %u %#lx (unslid)",i,(unsigned long)(frame[1]-cache_slide));
        log_line(text);
        if (frame[0] <= fp) break;
        fp=frame[0];
    }
    signal(sig,SIG_DFL); raise(sig);
}
static void install_fault_log(void) {
    size_t size = 0;
    cache_slide = (uintptr_t)_dyld_get_shared_cache_range(&size)-0x180000000ULL;
    struct sigaction action = {0};
    action.sa_sigaction=fault;action.sa_flags=SA_SIGINFO|SA_RESETHAND;
    const int signals[]={SIGSEGV,SIGBUS,SIGILL,SIGTRAP,SIGABRT};
    for (unsigned i=0;i<sizeof(signals)/sizeof(signals[0]);i++) sigaction(signals[i],&action,NULL);
}

typedef void (*exception_handler)(id);
static exception_handler previous_exception;
static void uncaught(id exception) {
    id name = ((id (*)(id,SEL))objc_msgSend)(exception, sel_registerName("name"));
    id reason = ((id (*)(id,SEL))objc_msgSend)(exception, sel_registerName("reason"));
    const char *n = name ? ((const char *(*)(id,SEL))objc_msgSend)(name,sel_registerName("UTF8String")) : "?";
    const char *r = reason ? ((const char *(*)(id,SEL))objc_msgSend)(reason,sel_registerName("UTF8String")) : "?";
    char text[220]; snprintf(text,sizeof(text),"uncaught %s: %s",n ? n : "?",r ? r : "?");
    log_line(text);
    if (previous_exception) previous_exception(exception);
}
static void install_exception_log(void) {
    exception_handler (*get_handler)(void) = dlsym(RTLD_DEFAULT,"NSGetUncaughtExceptionHandler");
    void (*set_handler)(exception_handler) = dlsym(RTLD_DEFAULT,"NSSetUncaughtExceptionHandler");
    if (get_handler && set_handler) {
        exception_handler current = get_handler();
        if (current != uncaught) { previous_exception = current;set_handler(uncaught); }
    }
}

/* Preferences' Accessibility icons enter CoreImage's OpenGL context setup,
 * which calls a null driver function on this software-only port. Use the public
 * CIContext CPU option, preserving all other caller-supplied options. */
static id (*original_ci_factory)(id,SEL,id), (*original_ci_init)(id,SEL,id);
static CFStringRef ci_software_key;
static id cpu_ci(id self,SEL cmd,id options,id (*original)(id,SEL,id)) {
    if (options && CFGetTypeID((CFTypeRef)options)!=CFDictionaryGetTypeID()) return original(self,cmd,options);
    CFMutableDictionaryRef copy=options ? CFDictionaryCreateMutableCopy(NULL,0,(CFDictionaryRef)options) :
        CFDictionaryCreateMutable(NULL,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    if (!copy) return original(self,cmd,options);
    CFDictionarySetValue(copy,ci_software_key,kCFBooleanTrue);
    id result=original(self,cmd,(id)copy);CFRelease(copy);
    log_line("CoreImage context uses software renderer");return result;
}
static id cpu_ci_factory(id self,SEL cmd,id options) {return cpu_ci(self,cmd,options,original_ci_factory);}
static id cpu_ci_init(id self,SEL cmd,id options) {return cpu_ci(self,cmd,options,original_ci_init);}
static void setup_cpu_coreimage(void) {
    if (strcmp(process,"Preferences")) return;
    void *lib=dlopen("/System/Library/Frameworks/CoreImage.framework/CoreImage",RTLD_LAZY|RTLD_LOCAL);
    CFStringRef *key=lib ? dlsym(lib,"kCIContextUseSoftwareRenderer") : NULL;
    Class cls=objc_getClass("CIContext");
    if (!key || !*key || !cls) {log_line("CoreImage software option unavailable");return;}
    ci_software_key=*key;
    const char *names[]={"contextWithOptions:","initWithOptions:"};
    for (unsigned i=0;i<2;i++) {
        SEL selector=sel_registerName(names[i]);
        Method method=i ? class_getInstanceMethod(cls,selector) : class_getClassMethod(cls,selector);
        char result[8]="",arg[64]="";
        if (method) {method_getReturnType(method,result,sizeof(result));method_getArgumentType(method,2,arg,sizeof(arg));}
        if (!method || method_getNumberOfArguments(method)!=3 || result[0]!='@' || arg[0]!='@') {
            log_line("CoreImage method types differ; leaving it alone");continue;
        }
        IMP previous=method_setImplementation(method,i ? (IMP)cpu_ci_init : (IMP)cpu_ci_factory);
        if (i) original_ci_init=(id (*)(id,SEL,id))previous;else original_ci_factory=(id (*)(id,SEL,id))previous;
    }
    log_line("installed CoreImage CPU context option");
}

/* Which of this process's mapped Accessibility bundles are loaded (RTLD_NOLOAD
 * only: never loads one). Logged with each status line in SpringBoard. */
static void report_ax_bundles(void) {
    static const char *const names[]={"SpringBoard","SpringBoardHome","SpringBoardUI","SpringBoardUIServices",
        "SpringBoardFoundation","UIKit","FrontBoard"};
    char text[220]="AX bundles loaded:";size_t used=strlen(text);
    for (size_t i=0;i<sizeof(names)/sizeof(names[0]) && used<sizeof(text);i++) {
        char path[160];
        snprintf(path,sizeof(path),"/System/Library/AccessibilityBundles/%s.axbundle/%s",names[i],names[i]);
        void *handle=dlopen(path,RTLD_LAZY|RTLD_NOLOAD);
        used+=(size_t)snprintf(text+used,sizeof(text)-used," %s=%d",names[i],handle!=NULL);
        if (handle) dlclose(handle);
    }
    log_line(text);
}
static int (*fka_enabled)(void);
static void *fka_library;
static void status(__unused void *unused) {
    if (!strcmp(process,"SpringBoard")) report_ax_bundles();
    char text[96];
    snprintf(text,sizeof(text),"Full Keyboard Access enabled=%d",fka_enabled ? !!fka_enabled() : -1);
    log_line(text);
    void *graphics = dlopen("/System/Library/PrivateFrameworks/GraphicsServices.framework/GraphicsServices",RTLD_LAZY|RTLD_LOCAL);
    int (*attached)(void) = graphics ? dlsym(graphics,"GSEventIsHardwareKeyboardAttached") : NULL;
    snprintf(text,sizeof(text),"GraphicsServices hardware keyboard attached=%d",attached ? !!attached() : -1);
    log_line(text);
    if (graphics) dlclose(graphics);
    int (*app_ax)(void) = dlsym(fka_library ? fka_library : RTLD_DEFAULT,"_AXSApplicationAccessibilityEnabled");
    int (*global_ax)(void) = dlsym(fka_library ? fka_library : RTLD_DEFAULT,"_AXSAccessibilityEnabled");
    snprintf(text,sizeof(text),"application Accessibility=%d global Accessibility=%d UIKit glue=%p",
        app_ax ? !!app_ax() : -1,global_ax ? !!global_ax() : -1,objc_getClass("AXUIKitGlue"));
    log_line(text);
    int (*ring)(void) = dlsym(fka_library ? fka_library : RTLD_DEFAULT,"_AXSFullKeyboardAccessFocusRingEnabled");
    int (*passthrough)(void) = dlsym(fka_library ? fka_library : RTLD_DEFAULT,"_AXSFullKeyboardAccessPassthroughModeEnabled");
    snprintf(text,sizeof(text),"focus ring=%d passthrough=%d",ring ? !!ring() : -1,passthrough ? !!passthrough() : -1);
    log_line(text);
}
static void initialize_application_ax(__unused void *unused) {
    void *lib = dlopen("/usr/lib/libAccessibility.dylib",RTLD_LAZY|RTLD_LOCAL);
    if (!lib) { log_line("libAccessibility unavailable for application startup");return; }
    fka_library=lib;
    fka_enabled=dlsym(lib,"_AXSFullKeyboardAccessEnabled");
    void (*set_app)(int) = dlsym(lib,"_AXSApplicationAccessibilitySetEnabled");
    if (set_app) set_app(1);
    if (!objc_getClass("AXUIKitGlue")) {
        void *bundle = dlopen("/System/Library/AccessibilityBundles/UIKit.axbundle/UIKit",RTLD_NOW|RTLD_LOCAL);
        if (!bundle) { const char *error=dlerror();log_line(error ? error : "UIKit Accessibility bundle unavailable");return; }
        Class glue=objc_getClass("AXUIKitGlue");
        SEL selector=sel_registerName("accessibilityInitializeBundle");
        Method method=glue ? class_getClassMethod(glue,selector) : NULL;
        char result[8]="";
        if (method) method_getReturnType(method,result,sizeof(result));
        if (method && method_getNumberOfArguments(method)==2 && !strcmp(result,"v")) {
            ((void (*)(id,SEL))objc_msgSend)((id)glue,selector);
            log_line("initialized UIKit Accessibility bundle");
        } else log_line("UIKit Accessibility initializer unavailable or has unexpected types");
    } else log_line("UIKit Accessibility bundle already loaded");
}
static IMP original_key_event;
static unsigned key_events_logged;
static void record_event(id event) {
    if (key_events_logged++ >= 100) return;
    id description=((id (*)(id,SEL))objc_msgSend)(event,sel_registerName("description"));
    const char *text=description ? ((const char *(*)(id,SEL))objc_msgSend)(description,sel_registerName("UTF8String")) : NULL;
    char line[220];snprintf(line,sizeof(line),"FKAEventTap input: %s",text ? text : "?");log_line(line);
}
static void watched_key_void(id self,SEL cmd,id event) {record_event(event);((void (*)(id,SEL,id))original_key_event)(self,cmd,event);}
static bool watched_key_bool(id self,SEL cmd,id event) {record_event(event);return ((bool (*)(id,SEL,id))original_key_event)(self,cmd,event);}
static void watch_fka_events(void) {
    if (strcmp(process,"FullKeyboardAccess") || original_key_event) return;
    Class cls=objc_getClass("FKAEventTap");SEL selector=sel_registerName("processKeyboardEvent:");
    Method method=cls ? class_getInstanceMethod(cls,selector) : NULL;
    if (!method) {log_line("FKAEventTap method unavailable");return;}
    char result[8]="",arg[64]="",text[180];
    method_getReturnType(method,result,sizeof(result));method_getArgumentType(method,2,arg,sizeof(arg));
    snprintf(text,sizeof(text),"FKAEventTap encoding %s",method_getTypeEncoding(method));log_line(text);
    if (method_getNumberOfArguments(method)!=3 || arg[0]!='@') return;
    IMP replacement=!strcmp(result,"v") ? (IMP)watched_key_void : (!strcmp(result,"B") || !strcmp(result,"c")) ? (IMP)watched_key_bool : NULL;
    if (!replacement) return;
    original_key_event=method_setImplementation(method,replacement);
}
static void post_probe(int fd,unsigned type,unsigned usage) {
    struct redwood_touch event={.type=type,.finger=usage};
    if (write(fd,&event,sizeof(event))!=(ssize_t)sizeof(event)) log_line("probe input write failed");
}
static void tap_probe(int fd,unsigned usage) {
    post_probe(fd,REDWOOD_KEY_DOWN,usage);usleep(80000);post_probe(fd,REDWOOD_KEY_UP,usage);usleep(350000);
}
static void home_probe(int fd) {
    post_probe(fd,REDWOOD_BUTTON_DOWN,REDWOOD_BUTTON_HOME);usleep(80000);
    post_probe(fd,REDWOOD_BUTTON_UP,REDWOOD_BUTTON_HOME);usleep(700000);
}
static void open_accessibility_settings(__unused void *unused) {
    Class app_class=objc_getClass("UIApplication"),url_class=objc_getClass("NSURL");
    if (!app_class || !url_class) {log_line("Settings URL classes unavailable");return;}
    id app=((id (*)(id,SEL))objc_msgSend)((id)app_class,sel_registerName("sharedApplication"));
    id url=((id (*)(id,SEL,id))objc_msgSend)((id)url_class,sel_registerName("URLWithString:"),(id)CFSTR("prefs:root=ACCESSIBILITY"));
    SEL selector=sel_registerName("openURL:");Method method=class_getInstanceMethod(app_class,selector);
    char result[8]="";if (method) method_getReturnType(method,result,sizeof(result));
    if (method && method_getNumberOfArguments(method)==3 && (!strcmp(result,"B") || !strcmp(result,"c"))) {
        bool opened=((bool (*)(id,SEL,id))objc_msgSend)(app,selector,url);
        log_line(opened ? "opened Accessibility Settings URL" : "Accessibility Settings URL refused");
    }
}
static void run_probe(__unused void *unused) {
    log_line("automated capture: Home, Tab, Down, Space; then enter-group chord and repeat");
    int fd=open(REDWOOD_TOUCH_DEVICE,O_WRONLY);
    if (fd>=0) {
        home_probe(fd);tap_probe(fd,0x2b);tap_probe(fd,0x51);tap_probe(fd,0x2c);
        home_probe(fd);tap_probe(fd,0x2b);
        post_probe(fd,REDWOOD_KEY_DOWN,0x2b);tap_probe(fd,0x51);post_probe(fd,REDWOOD_KEY_UP,0x2b);usleep(350000);
        tap_probe(fd,0x51);tap_probe(fd,0x2c);close(fd);
    } else log_line("cannot open probe input device");
    sleep(2);
    dispatch_sync_f(dispatch_get_main_queue(),NULL,open_accessibility_settings);
    sleep(10);log_line("automated input capture complete");notify_post("com.redwood.f22.keyboard.probe.done");
}
static void late_start(__unused void *unused) { initialize_application_ax(NULL);install_exception_log();watch_fka_events();status(NULL); }
static void enable_fka(__unused void *unused) {
    void *lib = dlopen("/usr/lib/libAccessibility.dylib",RTLD_LAZY|RTLD_LOCAL);
    fka_library = lib;
    void (*set_enabled)(int) = lib ? dlsym(lib,"_AXSFullKeyboardAccessSetEnabled") : NULL;
    fka_enabled = lib ? dlsym(lib,"_AXSFullKeyboardAccessEnabled") : NULL;
    if (!set_enabled || !fka_enabled) {
        log_line("libAccessibility Full Keyboard Access symbols unavailable");
        return;
    }
    status(NULL);
    initialize_application_ax(NULL);
    set_enabled(1);
    status(NULL);
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW,10*NSEC_PER_SEC),dispatch_get_main_queue(),NULL,status);
    if (boot_flag("f22_probe=1"))
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW,20*NSEC_PER_SEC),dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT,0),NULL,run_probe);
}
/* backboardd hosts com.apple.accessibility.AXBackBoardServer once it loads its
 * BackBoard.axbundle (principal class AXBackBoardGlue). Observe only: never load
 * the bundle here; RTLD_NOLOAD and dlopen_preflight do not run its code. */
#define AX_BACKBOARD "/System/Library/AccessibilityBundles/BackBoard.axbundle/BackBoard"
static void log_chunks(const char *prefix,const char *text) {
    char line[200];size_t length=strlen(text);
    for (size_t at=0;at==0 || at<length;at+=150) {
        snprintf(line,sizeof(line),"%s%.150s",prefix,text+at);log_line(line);
    }
}
static void report_backboard_ax(void *context) {
    static bool preflighted;
    void *handle=dlopen(AX_BACKBOARD,RTLD_LAZY|RTLD_NOLOAD);
    char text[220];
    snprintf(text,sizeof(text),"AX check %s: BackBoard bundle loaded=%d AXBackBoardGlue=%p AXBackBoardServerInstance=%p",
        (const char *)context,handle!=NULL,objc_getClass("AXBackBoardGlue"),objc_getClass("AXBackBoardServerInstance"));
    log_line(text);
    if (handle) {dlclose(handle);return;}
    if (preflighted) return;
    preflighted=true;
    snprintf(text,sizeof(text),"AX files: bundle=%d mainbundles=%d watchbundles=%d",access(AX_BACKBOARD,R_OK)==0,
        access("/System/Library/AccessibilityBundles/mainbundles.axbundlemap",R_OK)==0,
        access("/System/Library/AccessibilityBundles/watchbundles.axbundlemap",R_OK)==0);
    log_line(text);
    if (dlopen_preflight(AX_BACKBOARD)) log_line("AX preflight: loadable");
    else {const char *error=dlerror();log_chunks("AX preflight failed: ",error ? error : "?");}
}
static void watch_backboard_ax(void) {
    static const struct {unsigned delay;const char *label;} checks[]={{20,"+20s"},{90,"+90s"},{150,"+150s"}};
    for (size_t i=0;i<sizeof(checks)/sizeof(checks[0]);i++)
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW,(int64_t)checks[i].delay*NSEC_PER_SEC),
            dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT,0),(void *)checks[i].label,report_backboard_ax);
}
__attribute__((constructor)) static void keyboard_init(void) {
    snprintf(process,sizeof(process),"%s",getprogname());
    log_line("loaded");
    if (!strcmp(process,"backboardd")) { if (boot_flag("f22_fka=1")) watch_backboard_ax(); return; }
    if (boot_flag("f22_ci_cpu=1")) setup_cpu_coreimage();
    install_exception_log();
    if (strcmp(process,"SpringBoard")) install_fault_log();
    if (boot_flag("f22_fka=1") && strcmp(process,"SpringBoard"))
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW,NSEC_PER_SEC),dispatch_get_main_queue(),NULL,late_start);
    if (!strcmp(process,"SpringBoard") && boot_flag("f22_fka=1"))
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW,10*NSEC_PER_SEC),dispatch_get_main_queue(),NULL,enable_fka);
}
