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

	/* What does Quartz itself think of the display? If CoreGraphics is told the display is
	 * asleep or has no pixels, SpringBoard can legitimately compose nothing. */
	void *cg = probe_dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics");
	if (cg != NULL) {
		uint32_t (*main_id)(void) = (uint32_t (*)(void))dlsym(cg, "CGMainDisplayID");
		size_t (*px_w)(uint32_t) = (size_t (*)(uint32_t))dlsym(cg, "CGDisplayPixelsWide");
		size_t (*px_h)(uint32_t) = (size_t (*)(uint32_t))dlsym(cg, "CGDisplayPixelsHigh");
		int (*asleep)(uint32_t) = (int (*)(uint32_t))dlsym(cg, "CGDisplayIsAsleep");
		int (*active)(uint32_t) = (int (*)(uint32_t))dlsym(cg, "CGDisplayIsActive");
		int (*online)(uint32_t) = (int (*)(uint32_t))dlsym(cg, "CGDisplayIsOnline");

		if (main_id != NULL && px_w != NULL && px_h != NULL) {
			uint32_t did = main_id();

			probe_log("SWEETPROBE: CG display %u %zux%zu asleep %d active %d online %d",
			    did, px_w(did), px_h(did),
			    asleep != NULL ? asleep(did) : -1,
			    active != NULL ? active(did) : -1,
			    online != NULL ? online(did) : -1);
		}
	}

	probe_log("SWEETPROBE: done");
}

/* Injected as a dylib: run at load. Built as an executable (SWEETPROBE_MAIN): run from
 * main(). The same probes answer the same question either way; the executable needs no
 * dyld environment injection, which platform binaries ignore. */
#ifndef SWEETPROBE_MAIN
__attribute__((constructor))
static void
sweetprobe_ctor(void)
{
	probe_run();
}
#else
int
main(void)
{
	probe_run();
	return 0;
}
#endif
