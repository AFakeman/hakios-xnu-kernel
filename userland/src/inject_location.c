/*
 * libredwood-location.dylib: locationd is told it runs on an iPhone X, so it positions by Wi-Fi.
 *
 * locationd decides what the hardware can do from MobileGestalt's device type: the 20-byte product-id
 * of the device tree's /product node, which MGIsDeviceOfType and MGIsDeviceOneOfType compare against
 * hashes built into the caller. This port's device tree has no product-id (the phone is no Apple
 * model), so every one of those tests fails and locationd says "#CLConfig,unsupported device type",
 * "Unsupported HW type 0" and "@ClxWifi, supported, 0": no Wi-Fi positioning, so timed never gets a
 * location and the automatic time zone spins for ever.
 *
 * Through dyld's interposing (__DATA,__interpose) this answers those tests as an iPhone X (iPhone10,3,
 * D22AP: the device the iOS 16.5 image is for) would, and gives the iPhone X's ProductType, DeviceClass
 * and hardware model where locationd asks for them by name or through sysctl. The product-id is the one
 * in the iPhone X's own device tree (Firmware/all_flash/DeviceTree.d22ap.im4p of the 20F66 restore
 * archive; entry 36 of libMobileGestalt's device table, MGGetProductType 0x669eebc5).
 *
 * Interposing reaches the calls locationd's own code makes, not the ones a library of the shared cache
 * makes inside the cache, and getprogname() limits it to locationd, so no other process sees a
 * changed device. Every key asked is said once in the kernel's log (kern.redwood.say).
 */
#include <CoreFoundation/CoreFoundation.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

extern CFTypeRef MGCopyAnswer(CFStringRef key);
extern bool MGGetBoolAnswer(CFStringRef key);
extern bool MGIsDeviceOfType(const void *type);
extern bool MGIsDeviceOneOfType(const void *type, ...);

/* the iPhone X's product-id, by name from xnuloader/identity.h as the F22 Pro's loader gives it with f22_ident=x
 * (mtkloader/mkf22iphone.py, run by build_f22pro.sh into obj/) */
#include "f22iphone_values.h"
#define iphone_x iphone_product_id

static bool ours;

static void
say(const char *format, ...)
{
	char line[300] = "location: ";
	size_t head = strlen(line);
	va_list ap;
	int n;

	va_start(ap, format);
	n = vsnprintf(line + head, sizeof(line) - head, format, ap);
	va_end(ap);
	if (n < 0) {
		return;
	}
	size_t len = strlen(line);
	sysctlbyname("kern.redwood.say", NULL, NULL, line, len);
	write(2, line, len);
}

/* each key said once: a small table of the keys already said */
static bool
first_time(const char *key)
{
	static char seen[96][48];
	static int count;

	for (int i = 0; i < count; i++) {
		if (strncmp(seen[i], key, sizeof(seen[i]) - 1) == 0) {
			return false;
		}
	}
	if (count < 96) {
		strlcpy(seen[count++], key, sizeof(seen[0]));
	}
	return true;
}

static bool
is_iphone_x(const void *type)
{
	return type != NULL && memcmp(type, iphone_x, sizeof(iphone_x)) == 0;
}

static void
say_type(const char *what, const void *type, bool answer)
{
	const unsigned char *h = type;
	char name[48];

	if (h == NULL) {
		return;
	}
	snprintf(name, sizeof(name), "%s %02x%02x%02x%02x", what, h[0], h[1], h[2], h[3]);
	if (first_time(name)) {
		say("%s -> %d\n", name, answer);
	}
}

static bool
our_MGIsDeviceOfType(const void *type)
{
	if (!ours) {
		return MGIsDeviceOfType(type);
	}
	bool answer = is_iphone_x(type);
	say_type("MGIsDeviceOfType", type, answer);
	return answer;
}

static bool
our_MGIsDeviceOneOfType(const void *type, ...)
{
	va_list ap;
	bool answer = false;

	if (!ours) {
		/* a pass-through needs the list as given: at most 32 types, as every caller has */
		const void *t[33] = { type };
		int n = 1;

		va_start(ap, type);
		while (t[n - 1] != NULL && n < 33) {
			t[n++] = va_arg(ap, const void *);
		}
		va_end(ap);
		return MGIsDeviceOneOfType(t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7], t[8], t[9], t[10],
		           t[11], t[12], t[13], t[14], t[15], t[16], t[17], t[18], t[19], t[20], t[21], t[22], t[23],
		           t[24], t[25], t[26], t[27], t[28], t[29], t[30], t[31], NULL);
	}
	va_start(ap, type);
	for (const void *t = type; t != NULL; t = va_arg(ap, const void *)) {
		if (is_iphone_x(t)) {
			answer = true;
		}
	}
	va_end(ap);
	say_type("MGIsDeviceOneOfType", type, answer);
	return answer;
}

/* the iPhone X's answer for a key, or NULL to leave the key alone */
static CFTypeRef
forced_answer(const char *name)
{
	if (strcmp(name, "ProductType") == 0) {
		return CFSTR("iPhone10,3");
	}
	if (strcmp(name, "DeviceClass") == 0) {
		return CFSTR("iPhone");
	}
	if (strcmp(name, "HWModelStr") == 0) {
		return CFSTR("D22AP");
	}
	if (strcmp(name, "DeviceClassNumber") == 0) {
		int one = 1;
		return CFNumberCreate(NULL, kCFNumberIntType, &one);
	}
	return NULL;
}

static CFTypeRef
our_MGCopyAnswer(CFStringRef key)
{
	char name[64] = "";

	if (!ours || key == NULL || !CFStringGetCString(key, name, sizeof(name), kCFStringEncodingUTF8)) {
		return MGCopyAnswer(key);
	}
	CFTypeRef forced = forced_answer(name);
	CFTypeRef answer = forced != NULL ? CFRetain(forced) : MGCopyAnswer(key);
	if (first_time(name)) {
		char text[96] = "(none)";
		if (answer != NULL && CFGetTypeID(answer) == CFStringGetTypeID()) {
			CFStringGetCString(answer, text, sizeof(text), kCFStringEncodingUTF8);
		} else if (answer != NULL && CFGetTypeID(answer) == CFBooleanGetTypeID()) {
			strlcpy(text, CFBooleanGetValue(answer) ? "true" : "false", sizeof(text));
		} else if (answer != NULL && CFGetTypeID(answer) == CFNumberGetTypeID()) {
			long long v = 0;
			CFNumberGetValue(answer, kCFNumberLongLongType, &v);
			snprintf(text, sizeof(text), "%lld", v);
		} else if (answer != NULL) {
			strlcpy(text, "(other)", sizeof(text));
		}
		say("MGCopyAnswer(%s) -> %s%s\n", name, text, forced != NULL ? " (iPhone X)" : "");
	}
	return answer;
}

static bool
our_MGGetBoolAnswer(CFStringRef key)
{
	bool answer = MGGetBoolAnswer(key);
	char name[64] = "";

	if (ours && key != NULL && CFStringGetCString(key, name, sizeof(name), kCFStringEncodingUTF8) &&
	    first_time(name)) {
		say("MGGetBoolAnswer(%s) -> %d\n", name, answer);
	}
	return answer;
}

static int
our_sysctlbyname(const char *name, void *old, size_t *oldlen, void *new, size_t newlen)
{
	const char *forced = NULL;

	if (ours && name != NULL && new == NULL) {
		if (strcmp(name, "hw.machine") == 0) {
			forced = "iPhone10,3";
		} else if (strcmp(name, "hw.model") == 0) {
			forced = "D22AP";
		}
	}
	if (forced == NULL) {
		return sysctlbyname(name, old, oldlen, new, newlen);
	}
	if (first_time(name)) {
		say("sysctlbyname(%s) -> %s (iPhone X)\n", name, forced);
	}
	size_t need = strlen(forced) + 1;
	if (oldlen == NULL) {
		return -1;
	}
	if (old != NULL) {
		if (*oldlen < need) {
			*oldlen = need;
			return -1;
		}
		memcpy(old, forced, need);
	}
	*oldlen = need;
	return 0;
}

__attribute__((used)) static struct {
	const void *ours, *theirs;
} interposed[] __attribute__((section("__DATA,__interpose"))) = {
	{ (const void *)our_MGIsDeviceOfType, (const void *)MGIsDeviceOfType },
	{ (const void *)our_MGIsDeviceOneOfType, (const void *)MGIsDeviceOneOfType },
	{ (const void *)our_MGCopyAnswer, (const void *)MGCopyAnswer },
	{ (const void *)our_MGGetBoolAnswer, (const void *)MGGetBoolAnswer },
	{ (const void *)our_sysctlbyname, (const void *)sysctlbyname },
};

__attribute__((constructor))
static void
location_init(void)
{
	const char *name = getprogname();

	ours = name != NULL && strcmp(name, "locationd") == 0;
	say("in %s%s\n", name != NULL ? name : "(null)", ours ? ", answering as an iPhone X" : " (leaving it alone)");
}
