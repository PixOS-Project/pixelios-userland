/*
 * sweetprobe: a tiny injected dylib that reports what the renderer selection can see
 * from inside a userland process (backboardd on cheetah).
 *
 * Injected with the kernel's sweetenv boot arg, e.g.
 *   sweetenv=backboardd:DYLD_INSERT_LIBRARIES=/usr/lib/sweetprobe.dylib
 * (xnu patch 0110 appends the assignments to the environment on exec).
 *
 * Output goes to /dev/console, which on this port is the panel console: the lines end up
 * in the kernel log ring and are drawn by the fbcon overlay (sweetfblog=1).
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
#include <unistd.h>
#include <stdint.h>
#include <stddef.h>
#include <objc/message.h>
#include <objc/runtime.h>

static int console_fd = -2;

static void
probe_log(const char *fmt, ...)
{
	char buf[256];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n <= 0) {
		return;
	}
	if (console_fd == -2) {
		console_fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);
	}
	if (console_fd < 0) {
		return;
	}
	if (write(console_fd, buf, (size_t)n) != n) {
		return;
	}
	(void)write(console_fd, "\n", 1);
}

static void *
probe_dlopen(const char *path)
{
	void *h = dlopen(path, RTLD_NOW);

	probe_log("SWEETPROBE: dlopen %s -> %p", path, h);
	return h;
}

static void
probe_run(void)
{
	probe_log("SWEETPROBE: start pid %d", (int)getpid());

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

/* Injected as a dylib: run at load. Built as an executable (SWEETPROBE_MAIN): run from
 * main(). The same probes answer the same question either way; the executable needs no
 * dyld environment injection, which platform binaries ignore. */
/*
 * The probe reaches the panel through the kernel's sweetenv injection (backboardd, pid 57) -
 * our own launchd plists are inert on this userland, so the executable's main() never runs.
 * The log mirror therefore hangs off the *dylib* constructor as well.
 */
#include <sys/wait.h>

static void
spawn_log_stream(void)
{
	pid_t pid = fork();

	if (pid == 0) {
		int con = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);

		if (con >= 0) {
			(void)dup2(con, 1);
			(void)dup2(con, 2);
		}
		execl("/usr/bin/log", "log", "stream", "--style", "compact",
		    "--predicate", "process == \"SpringBoard\"", (char *)NULL);
		(void)write(2, "SWEETPROBE: exec /usr/bin/log failed\n", 37);
		_exit(1);
	}
	probe_log("SWEETPROBE: log stream child %d", (int)pid);
}

#ifndef SWEETPROBE_MAIN
__attribute__((constructor))
static void
sweetprobe_ctor(void)
{
	probe_run();
	spawn_log_stream();
}
#else
/*
 * The probe is the one artefact that reliably reaches the panel, so it also starts the
 * SpringBoard log mirror itself: a second launchd job (com.pixos.sweetlog) was installed but
 * never produced a line. The child keeps stdout/stderr on the console the probe already uses.
 */
int
main(void)
{
	probe_run();
	spawn_log_stream();
	return 0;
}
#endif
