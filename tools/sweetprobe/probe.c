/*
 * sweetprobe: a tiny injected dylib that reports what the renderer selection can see
 * from inside a userland process (backboardd on cheetah).
 *
 * Injected with the kernel's sweetenv boot arg, e.g.
 *   sweetenv=backboardd:DYLD_INSERT_LIBRARIES=/usr/lib/sweetprobe.dylib;SpringBoard:DYLD_INSERT_LIBRARIES=/usr/lib/sweetprobe.dylib
 * (xnu patch 0110 appends the assignments to the environment on exec).
 *
 * Output goes to /dev/console, which on this port is the panel console: the lines end up
 * in the kernel log ring and are drawn by the fbcon overlay (sweetfblog=1). SpringBoard is
 * sandboxed, so there the console is reached through stderr instead: boot-arg sweetnull
 * (patch 0048, default "backboardd,SpringBoard") tees writes to /dev/null to the console as
 * "|SpringBoard| text".
 *
 * Two modes, chosen by the executable's basename:
 *   backboardd   is there a Metal device / an ES3 EAGL context, what does CG see?
 *   SpringBoard  is the UI actually built, which windows exist, are they hidden, and does
 *                the application run loop start? (This is where a black scene comes from.)
 *
 * What it answers (docs/research/33-ca-renderer-and-gles-requirements.md):
 *   - is there a Metal device?              MTLCreateSystemDefaultDevice()
 *   - does an ES 3 EAGL context come up?    [EAGLContext initWithAPI:3 properties:]
 *   - do the frameworks even load?          dlopen() handles
 * With both negative, CoreAnimation can only be on its CPU renderer (CA::OGL::SW); if the
 * panel still stays black, the fault is in that renderer, not in the selection.
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <stddef.h>
#include <errno.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <dispatch/dispatch.h>
#include <pthread.h>

static int console_fd = -2;
static int console_errno;

/*
 * The log channel has to survive everything a sandboxed app does to its stdio. SpringBoard
 * cannot open /dev/console (sandbox), and it also stops honouring fd 2 after startup - the
 * constructor and the first swizzle lines arrive, later snapshots and the heartbeat thread
 * never do (observed on hardware 2026-11-11). /dev/null is the reliable channel: boot-arg
 * sweetnull (xnu patch 0048, default "backboardd,SpringBoard") tees writes to the null device
 * of the named process to the console, whatever fd they use, and the fd we keep is our own.
 */
static int
probe_open_console(void)
{
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);

	if (fd >= 0) {
		return fd;
	}
	console_errno = errno;
	fd = open("/dev/null", O_WRONLY);
	if (fd >= 0) {
		return fd;
	}
	return dup(2);
}

static void
probe_log(const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
	va_end(ap);
	if (n <= 0) {
		return;
	}
	buf[n++] = '\n';
	buf[n] = '\0';
	if (console_fd == -2) {
		console_fd = probe_open_console();
	}
	if (console_fd >= 0 && write(console_fd, buf, (size_t)n) == n) {
		return;
	}
	(void)write(2, buf, (size_t)n);
}

static void *
probe_dlopen(const char *path)
{
	void *h = dlopen(path, RTLD_NOW);

	probe_log("SWEETPROBE: dlopen %s -> %p", path, h);
	return h;
}

/*
 * ---------------------------------------------------------------------------------------
 * backboardd: renderer selection
 * ---------------------------------------------------------------------------------------
 */

static void
probe_renderer(void)
{
	/* Load the frameworks first: their ObjC classes are only registered once dyld has
	 * run their initialisers, which dlopen() does before returning. */
	void *metal = probe_dlopen("/System/Library/Frameworks/Metal.framework/Metal");
	void *gles = probe_dlopen("/System/Library/Frameworks/OpenGLES.framework/OpenGLES");
	(void)probe_dlopen("/System/Library/Frameworks/QuartzCore.framework/QuartzCore");
	(void)probe_dlopen("/System/Library/Frameworks/UIKit.framework/UIKit");

	if (metal != NULL) {
		void *(*create_device)(void) =
		    (void *(*)(void))dlsym(metal, "MTLCreateSystemDefaultDevice");

		probe_log("SWEETPROBE: MTLCreateSystemDefaultDevice fn %p device %p",
		    (void *)create_device, create_device != NULL ? create_device() : NULL);
	}

	Class eagl = objc_getClass("EAGLContext");

	probe_log("SWEETPROBE: EAGLContext class %p (OpenGLES handle %p)", (void *)eagl, gles);
	if (eagl != NULL) {
		id (*send_alloc)(id, SEL) = (id (*)(id, SEL))objc_msgSend;
		id (*send_init)(id, SEL, unsigned long, id) =
		    (id (*)(id, SEL, unsigned long, id))objc_msgSend;
		id obj = send_alloc((id)eagl, sel_registerName("alloc"));
		id ctx = send_init(obj, sel_registerName("initWithAPI:properties:"), 3, (id)NULL);

		probe_log("SWEETPROBE: [EAGLContext initWithAPI:3 properties:nil] -> %p", (void *)ctx);
		if (ctx != NULL) {
			long (*send_api)(id, SEL) = (long (*)(id, SEL))objc_msgSend;

			probe_log("SWEETPROBE: EAGLContext API %ld",
			    send_api(ctx, sel_registerName("API")));
		}
	}

	/* What does Quartz / the window server think of the display? Log every dlsym result: on
	 * 2026-11-10 all three CG pointers came back NULL and the old code printed nothing at all,
	 * which hid the reason. SkyLight (the window server) is the fallback. */
	void *cg = probe_dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics");
	void *sl = probe_dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight");
	uint32_t (*cg_main)(void) = cg ? (uint32_t (*)(void))dlsym(cg, "CGMainDisplayID") : NULL;
	size_t (*cg_w)(uint32_t) = cg ? (size_t (*)(uint32_t))dlsym(cg, "CGDisplayPixelsWide") : NULL;
	size_t (*cg_h)(uint32_t) = cg ? (size_t (*)(uint32_t))dlsym(cg, "CGDisplayPixelsHigh") : NULL;
	uint32_t (*sl_main)(void) = sl ? (uint32_t (*)(void))dlsym(sl, "CGSMainDisplayID") : NULL;
	int (*cg_asleep)(uint32_t) = cg ? (int (*)(uint32_t))dlsym(cg, "CGDisplayIsAsleep") : NULL;
	int (*cg_online)(uint32_t) = cg ? (int (*)(uint32_t))dlsym(cg, "CGDisplayIsOnline") : NULL;

	probe_log("SWEETPROBE: dlsym CG %p/%p/%p SL %p", (void *)cg_main, (void *)cg_w,
	    (void *)cg_h, (void *)sl_main);
	if (cg_main != NULL && cg_w != NULL && cg_h != NULL) {
		uint32_t did = cg_main();

		probe_log("SWEETPROBE: CG display %u %zux%zu asleep %d online %d", did, cg_w(did),
		    cg_h(did), cg_asleep != NULL ? cg_asleep(did) : -1,
		    cg_online != NULL ? cg_online(did) : -1);
	} else if (sl_main != NULL) {
		uint32_t did = sl_main();

		probe_log("SWEETPROBE: CGS display %u", did);
	}

	/* Inside backboardd the window server (SkyLight) is linked statically, so its CGS entry
	 * points may be visible in this process even though no dylib exports them. */
	{
		const char *names[] = { "CGSMainDisplayID", "CGSGetDisplayBounds", "CGSDisplayIsAsleep",
		    "CGSSetDisplayBrightness", "CGSGetCurrentDisplayMode", NULL };
		int found = 0;

		for (int i = 0; names[i] != NULL; i++) {
			if (dlsym(RTLD_DEFAULT, names[i]) != NULL) {
				found++;
			}
		}
		probe_log("SWEETPROBE: RTLD_DEFAULT CGS symbols %d of 5", found);
	}

	probe_log("SWEETPROBE: done");
}

/*
 * ---------------------------------------------------------------------------------------
 * SpringBoard: is the UI built at all?
 *
 * Only public UIKit/QuartzCore state is read, from the main queue (UIKit is main-thread
 * only). Every optional message is guarded with respondsToSelector:, so a missing method
 * cannot turn this probe into a SpringBoard crash.
 * ---------------------------------------------------------------------------------------
 */

typedef signed char sb_bool;
typedef struct { double x, y, w, h; } sb_rect;

typedef struct {
	const char *name;
	unsigned count;
} sb_class_count;

#define SB_TOP 12
#define SB_MAX_NODES 20000
#define SB_MAX_DEPTH 24

typedef struct {
	unsigned nodes;
	unsigned contents;
	unsigned hidden;
	unsigned colored;
	unsigned textlike;
	unsigned maxdepth;
	sb_class_count top[SB_TOP];
	unsigned ntop;
} sb_tree;

/* Set by the first snapshot that actually runs on the main queue: distinguishes "the main
 * thread is stuck" from "the snapshot itself failed". The heartbeat reads only counts, never
 * the layer tree: walking UIKit's tree off the main thread could race with its own updates. */
static volatile int sb_mainq;

static sb_bool
sb_responds(id obj, const char *sel)
{
	return obj != nil && class_respondsToSelector(object_getClass(obj), sel_registerName(sel));
}

static id
sb_id(id obj, const char *sel)
{
	return obj != nil && sb_responds(obj, sel) ?
	    ((id (*)(id, SEL))objc_msgSend)(obj, sel_registerName(sel)) : nil;
}

static long
sb_long(id obj, const char *sel)
{
	return obj != nil && sb_responds(obj, sel) ?
	    ((long (*)(id, SEL))objc_msgSend)(obj, sel_registerName(sel)) : -1;
}

static sb_bool
sb_boolv(id obj, const char *sel)
{
	return obj != nil && sb_responds(obj, sel) ?
	    ((sb_bool (*)(id, SEL))objc_msgSend)(obj, sel_registerName(sel)) : -1;
}

static double
sb_double(id obj, const char *sel)
{
	return obj != nil && sb_responds(obj, sel) ?
	    ((double (*)(id, SEL))objc_msgSend)(obj, sel_registerName(sel)) : -1.0;
}

static sb_rect
sb_rectv(id obj, const char *sel)
{
	sb_rect r = { 0, 0, 0, 0 };

	if (obj != nil && sb_responds(obj, sel)) {
		r = ((sb_rect (*)(id, SEL))objc_msgSend)(obj, sel_registerName(sel));
	}
	return r;
}

static void
sb_count_class(sb_tree *t, const char *name)
{
	for (unsigned i = 0; i < t->ntop; i++) {
		if (strcmp(t->top[i].name, name) == 0) {
			t->top[i].count++;
			return;
		}
	}
	if (t->ntop < SB_TOP) {
		t->top[t->ntop].name = name;
		t->top[t->ntop].count = 1;
		t->ntop++;
	}
}

static void
sb_walk(id layer, unsigned depth, sb_tree *t)
{
	if (layer == nil || depth > SB_MAX_DEPTH || t->nodes >= SB_MAX_NODES) {
		return;
	}
	t->nodes++;
	if (depth > t->maxdepth) {
		t->maxdepth = depth;
	}
	sb_count_class(t, object_getClassName(layer));
	if (sb_id(layer, "contents") != nil) {
		t->contents++;
	}
	if (sb_id(layer, "backgroundColor") != nil) {
		t->colored++;
	}
	if (sb_boolv(layer, "isHidden") == 1) {
		t->hidden++;
	}
	{
		const char *cn = object_getClassName(layer);

		if (strstr(cn, "Text") != NULL || strstr(cn, "Label") != NULL) {
			t->textlike++;
		}
	}
	id subs = sb_id(layer, "sublayers");

	if (subs != nil) {
		unsigned long n = (unsigned long)sb_long(subs, "count");

		for (unsigned long i = 0; i < n; i++) {
			id child = ((id (*)(id, SEL, unsigned long))objc_msgSend)(subs,
			    sel_registerName("objectAtIndex:"), i);

			sb_walk(child, depth + 1, t);
		}
	}
}

static void
sb_snapshot(int t)
{
	Class appcls = objc_getClass("UIApplication");
	id app = appcls != NULL ? sb_id((id)appcls, "sharedApplication") : nil;
	Class scrcls = objc_getClass("UIScreen");
	id scr = scrcls != NULL ? sb_id((id)scrcls, "mainScreen") : nil;
	id wins = sb_id(app, "windows");
	id key = sb_id(app, "keyWindow");
	id scenes = sb_id(app, "connectedScenes");
	unsigned long nwin = wins != nil ? (unsigned long)sb_long(wins, "count") : 0;
	unsigned long nscene = scenes != nil ? (unsigned long)sb_long(scenes, "count") : 0;
	sb_rect b = sb_rectv(scr, "bounds");

	sb_mainq = 1;
	probe_log("SWEETPROBE SB: t=%d app=%ld wins=%lu key=%d scenes=%lu scr=%.0fx%.0f@%.2f",
	    t, sb_long(app, "applicationState"), nwin, key != nil, nscene, b.w, b.h,
	    sb_double(scr, "scale"));

	if (nwin > 4) {
		nwin = 4;
	}
	for (unsigned long i = 0; i < nwin; i++) {
		id w = ((id (*)(id, SEL, unsigned long))objc_msgSend)(wins,
		    sel_registerName("objectAtIndex:"), i);
		id root = sb_id(w, "rootViewController");
		id layer = sb_id(w, "layer");
		sb_tree tree = { 0 };
		sb_rect wb = sb_rectv(w, "bounds");

		sb_walk(layer, 0, &tree);
		probe_log("SWEETPROBE SB: t=%d w%lu %s %.0fx%.0f hid=%d a=%.2f lvl=%.0f "
		    "root=%s n=%u d=%u c=%u bg=%u sub=%u", t, i, object_getClassName(w),
		    wb.w, wb.h, sb_boolv(w, "isHidden"), sb_double(w, "alpha"),
		    sb_double(w, "windowLevel"),
		    root != nil ? object_getClassName(root) : "-", tree.nodes, tree.maxdepth,
		    tree.contents, tree.colored, tree.hidden);
	}

	/* Class histogram of the key window's layers: an empty scene shows as n=1 c=0. */
	if (key != nil) {
		sb_tree tree = { 0 };

		sb_walk(sb_id(key, "layer"), 0, &tree);
		{
			char buf[256];
			size_t off = 0;

			for (unsigned i = 0; i < tree.ntop && off < sizeof(buf); i++) {
				off += (size_t)snprintf(buf + off, sizeof(buf) - off, "%s%s:%u",
				    i ? "," : "", tree.top[i].name, tree.top[i].count);
			}
			probe_log("SWEETPROBE SB: t=%d key n=%u c=%u text=%u classes %s", t, tree.nodes,
			    tree.contents, tree.textlike, buf);
		}
	}
}

/* Window lifecycle: the moment a window becomes key or is hidden tells whether SpringBoard
 * got far enough to build the lock screen, and whether it then hid it again (the display-off
 * path does exactly that). */
static IMP sb_orig_makekey;
static IMP sb_orig_sethidden;
static IMP sb_orig_run;

static void
sb_makekey(id self, SEL _cmd)
{
	static int logged;

	if (logged < 8) {
		sb_rect b = sb_rectv(self, "bounds");

		logged++;
		probe_log("SWEETPROBE SB: makeKeyAndVisible %s %.0fx%.0f hid=%d lvl=%.0f",
		    object_getClassName(self), b.w, b.h, sb_boolv(self, "isHidden"),
		    sb_double(self, "windowLevel"));
	}
	((void (*)(id, SEL))sb_orig_makekey)(self, _cmd);
}

static void
sb_sethidden(id self, SEL _cmd, sb_bool hidden)
{
	static int logged;

	if (logged < 24) {
		logged++;
		probe_log("SWEETPROBE SB: setHidden:%d %s", hidden != 0,
		    object_getClassName(self));
	}
	((void (*)(id, SEL, sb_bool))sb_orig_sethidden)(self, _cmd, hidden);
}

static int
sb_run(id self, SEL _cmd)
{
	int r;

	probe_log("SWEETPROBE SB: _run begin");
	r = ((int (*)(id, SEL))sb_orig_run)(self, _cmd);
	probe_log("SWEETPROBE SB: _run returned %d", r);
	return r;
}

static void *
sb_heartbeat(void *arg)
{
	static const int at[] = { 10, 45, 120 };
	int prev = 0;

	(void)arg;
	for (unsigned i = 0; i < sizeof(at) / sizeof(at[0]); i++) {
		Class appcls;
		id app, wins;

		sleep(at[i] - prev);
		prev = at[i];
		appcls = objc_getClass("UIApplication");
		app = appcls != NULL ? sb_id((id)appcls, "sharedApplication") : nil;
		wins = sb_id(app, "windows");
		probe_log("SWEETPROBE SB: alive t=%d mainq=%d app=%ld wins=%ld key=%d",
		    at[i], sb_mainq, sb_long(app, "applicationState"),
		    wins != NULL ? sb_long(wins, "count") : -1,
		    sb_id(app, "keyWindow") != nil);
	}
	return NULL;
}

static int
sb_swizzle(const char *cls, const char *sel, IMP replacement, IMP *original)
{
	Class c = objc_getClass(cls);
	Method m;

	if (c == NULL) {
		return 0;
	}
	m = class_getInstanceMethod(c, sel_registerName(sel));
	if (m == NULL) {
		return 0;
	}
	*original = method_getImplementation(m);
	method_setImplementation(m, replacement);
	return 1;
}

static void
sb_probe(void)
{
	probe_log("SWEETPROBE SB: ctor pid %d", (int)getpid());

	int run = sb_swizzle("UIApplication", "_run", (IMP)sb_run, &sb_orig_run);
	int mk = sb_swizzle("UIWindow", "makeKeyAndVisible", (IMP)sb_makekey, &sb_orig_makekey);
	int hid = sb_swizzle("UIWindow", "setHidden:", (IMP)sb_sethidden, &sb_orig_sethidden);

	probe_log("SWEETPROBE SB: swizzle _run=%d makeKeyAndVisible=%d setHidden=%d", run, mk, hid);
	probe_log("SWEETPROBE SB: log fd %d console_errno %d", console_fd, console_errno);

	/* If the main thread never reaches the run loop, the snapshots below never print - a
	 * separate heartbeat thread says so instead of leaving a silent probe. It must not run
	 * in this constructor: blocking here would delay UIApplicationMain by two minutes. */
	{
		pthread_t tid;

		if (pthread_create(&tid, NULL, sb_heartbeat, NULL) == 0) {
			pthread_detach(tid);
		}
	}

	/* snapshots on the main queue: t=5 s, 20 s, 60 s, 180 s */
	{
		static const int at[] = { 5, 20, 60, 180 };

		for (unsigned i = 0; i < sizeof(at) / sizeof(at[0]); i++) {
			dispatch_after(dispatch_time(DISPATCH_TIME_NOW,
			    (int64_t)at[i] * 1000 * 1000 * 1000), dispatch_get_main_queue(), ^{
				sb_snapshot(at[i]);
			});
		}
	}
}

/* --------------------------------------------------------------------------------------- */

#ifndef SWEETPROBE_MAIN
__attribute__((constructor))
static void
sweetprobe_ctor(void)
{
	const char *name = getprogname();

	if (name != NULL && strcmp(name, "SpringBoard") == 0) {
		sb_probe();
		return;
	}
	probe_renderer();
}
#else
int
main(void)
{
	probe_renderer();
	return 0;
}
#endif
