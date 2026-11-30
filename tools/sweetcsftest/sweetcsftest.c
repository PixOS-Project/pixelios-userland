/*
 * sweetcsftest: userland end-to-end test of the gs201 Mali-G710 CSF user client (xnu patches 0425 + 0426, boot-arg sweetcsf=3 or 4).
 * Started once at boot by the launchd job com.pixos.sweetcsftest (root). Output goes to /dev/console (kernel log, USB log), prefixed "CSFTEST".
 *
 * Opens SweetMaliCSF, prints the query, creates two BOs (a target page and a command-stream page), maps both into this process
 * (IOConnectMapMemory64), writes a 7-instruction command stream that stores a value to the target's GPU VA (encodings: Mesa v10.xml, the same
 * words as the kernel's self-test, gpucs.h cs_store_stream), binds both BOs at GPU VAs (vmBind), creates a group, submits, waits, checks the
 * value through the CPU mapping, then repeats 200 times with a counter to measure the submit+wait round trip. IOKit is reached with dlopen/dlsym
 * (no SDK linking), like tools/sweetprobe.
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef unsigned int mach_port_t;
typedef int kern_return_t;
typedef mach_port_t io_object_t, io_service_t, io_connect_t;
typedef const void *CFDictionaryRef;

static int con = -1;
static void say(const char *fmt, ...)
{
	char b[512];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(b, sizeof(b) - 2, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if (n > (int)sizeof(b) - 2)
		n = (int)sizeof(b) - 2;
	b[n++] = '\n';
	if (con < 0)
		con = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);
	(void)write(con >= 0 ? con : 2, "CSFTEST ", 8);
	(void)write(con >= 0 ? con : 2, b, (size_t)n);
}

static CFDictionaryRef (*pIOServiceMatching)(const char *);
static io_service_t (*pIOServiceGetMatchingService)(mach_port_t, CFDictionaryRef);
static kern_return_t (*pIOServiceOpen)(io_service_t, mach_port_t, uint32_t, io_connect_t *);
static kern_return_t (*pIOServiceClose)(io_connect_t);
static kern_return_t (*pIOConnectCallMethod)(io_connect_t, uint32_t, const uint64_t *, uint32_t, const void *, size_t, uint64_t *, uint32_t *, void *, size_t *);
static kern_return_t (*pIOConnectMapMemory64)(io_connect_t, uint32_t, mach_port_t, uint64_t *, uint64_t *, uint32_t);
extern mach_port_t mach_task_self_;

struct sweet_csf_info {	/* bsd/dev/sweet_mali_csf.h (patch 0425) */
	uint32_t gpu_id, csf_id, l2_features, core_features, tiler_features, mem_features, mmu_features, as_present;
	uint32_t thread_max_threads, thread_features, thread_max_workgroup, thread_max_barrier, texture_features[4];
	uint64_t shader_present, tiler_present, l2_present;
	uint32_t coherency_features, gpu_features;
	uint32_t iface_version, group_num, cs_per_group, cs_regs, cs_scoreboards, cs_features;
	uint64_t timestamp_freq;
};

static io_connect_t conn;
static kern_return_t call(uint32_t sel, const uint64_t *in, uint32_t nin, uint64_t *out, uint32_t nout)
{
	uint32_t n = nout;

	return pIOConnectCallMethod(conn, sel, in, nin, NULL, 0, out, out ? &n : NULL, NULL, NULL);
}

/* v10.xml encodings (MOVE48 1, MOVE32 2, WAIT 3, STORE_MULTIPLE 21, FLUSH_CACHE2 36) */
static void stream(uint64_t *w, uint64_t va, uint32_t v)
{
	w[0] = (1ull << 56) | (0ull << 48) | (va & 0xFFFFFFFFFFFFull);
	w[1] = (2ull << 56) | (2ull << 48) | v;
	w[2] = (21ull << 56) | (2ull << 48) | (0ull << 40) | (1ull << 16);
	w[3] = (3ull << 56) | (0xFFull << 16);
	w[4] = (2ull << 56) | (3ull << 48);
	w[5] = (36ull << 56) | (3ull << 40) | 0x211u;
	w[6] = (3ull << 56) | (0xFFull << 16);
}

static uint64_t now_ns(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

int main(void)
{
	void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW);
	struct sweet_csf_info info;
	size_t isz = sizeof(info);
	uint64_t o[4], in[5], tgt_h, str_h, tgt_cpu = 0, str_cpu = 0, sz = 0, grp, seq;
	io_service_t svc;
	kern_return_t kr;
	int fails = 0;

	if (!iokit) {
		say("FAIL dlopen IOKit: %s", dlerror());
		return 1;
	}
	pIOServiceMatching = dlsym(iokit, "IOServiceMatching");
	pIOServiceGetMatchingService = dlsym(iokit, "IOServiceGetMatchingService");
	pIOServiceOpen = dlsym(iokit, "IOServiceOpen");
	pIOServiceClose = dlsym(iokit, "IOServiceClose");
	pIOConnectCallMethod = dlsym(iokit, "IOConnectCallMethod");
	pIOConnectMapMemory64 = dlsym(iokit, "IOConnectMapMemory64");
	if (!pIOServiceMatching || !pIOServiceGetMatchingService || !pIOServiceOpen || !pIOConnectCallMethod || !pIOConnectMapMemory64) {
		say("FAIL dlsym");
		return 1;
	}
	for (int i = 0; i < 30; i++) {	/* the service registers when the core is up; launchd may start us earlier */
		svc = pIOServiceGetMatchingService(0, pIOServiceMatching("SweetMaliCSF"));
		if (svc)
			break;
		sleep(1);
	}
	if (!svc) {
		say("SKIP no SweetMaliCSF service (boot-arg sweetcsf=3 or 4 needed)");
		return 0;
	}
	kr = pIOServiceOpen(svc, mach_task_self_, 0, &conn);
	if (kr) {
		say("FAIL IOServiceOpen %#x", kr);
		return 1;
	}
	kr = pIOConnectCallMethod(conn, 0, NULL, 0, NULL, 0, NULL, NULL, &info, &isz);
	if (kr) {
		say("FAIL query %#x", kr);
		return 1;
	}
	say("query gpu_id %#x csf_id %#x shaders %#llx iface %u.%u.%u groups %u cs/group %u regs %u scoreboards %u mmu %#x as %#x ts %llu Hz",
	    info.gpu_id, info.csf_id, (unsigned long long)info.shader_present, info.iface_version >> 24, (info.iface_version >> 16) & 0xff,
	    info.iface_version & 0xffff, info.group_num, info.cs_per_group, info.cs_regs, info.cs_scoreboards, info.mmu_features, info.as_present,
	    (unsigned long long)info.timestamp_freq);
	in[0] = 0x4000;
	if ((kr = call(1, in, 1, o, 2))) { say("FAIL boNew %#x", kr); return 1; }
	tgt_h = o[0];
	if ((kr = call(1, in, 1, o, 2))) { say("FAIL boNew %#x", kr); return 1; }
	str_h = o[0];
	if ((kr = pIOConnectMapMemory64(conn, (uint32_t)tgt_h, mach_task_self_, &tgt_cpu, &sz, 1)) ||
	    (kr = pIOConnectMapMemory64(conn, (uint32_t)str_h, mach_task_self_, &str_cpu, &sz, 1))) {
		say("FAIL map %#x", kr);
		return 1;
	}
	in[0] = tgt_h; in[1] = 0; in[2] = 0x100000; in[3] = 0x4000; in[4] = 3;	/* RD|WR */
	if ((kr = call(3, in, 5, NULL, 0))) { say("FAIL vmBind target %#x", kr); return 1; }
	in[0] = str_h; in[1] = 0; in[2] = 0x200000; in[3] = 0x4000; in[4] = 1;	/* RD */
	if ((kr = call(3, in, 5, NULL, 0))) { say("FAIL vmBind stream %#x", kr); return 1; }
	if ((kr = call(5, NULL, 0, o, 1))) { say("FAIL groupCreate %#x", kr); return 1; }
	grp = o[0];
	say("bos %llu/%llu cpu %#llx/%#llx group %llu", (unsigned long long)tgt_h, (unsigned long long)str_h, (unsigned long long)tgt_cpu,
	    (unsigned long long)str_cpu, (unsigned long long)grp);
	uint64_t t0 = now_ns(), first_us = 0;
	for (uint32_t k = 0; k < 201; k++) {
		uint32_t want = 0x50495845u + k;

		stream((uint64_t *)(uintptr_t)str_cpu, 0x100000, want);
		in[0] = str_h;
		(void)call(9, in, 1, NULL, 0);	/* clean the stream to memory */
		in[0] = grp; in[1] = 0x200000; in[2] = 56;
		if ((kr = call(7, in, 3, o, 1))) { say("FAIL submit %u %#x", k, kr); fails++; break; }
		seq = o[0];
		in[0] = grp; in[1] = seq; in[2] = 1000000;
		if ((kr = call(8, in, 3, NULL, 0))) { say("FAIL wait %u seq %llu %#x", k, (unsigned long long)seq, kr); fails++; break; }
		in[0] = tgt_h;
		(void)call(9, in, 1, NULL, 0);	/* invalidate before the CPU reads */
		if (*(volatile uint32_t *)(uintptr_t)tgt_cpu != want) {
			say("FAIL job %u: target %#x want %#x", k, *(volatile uint32_t *)(uintptr_t)tgt_cpu, want);
			fails++;
			break;
		}
		if (k == 0) {
			first_us = (now_ns() - t0) / 1000;
			say("job 1 seqno %llu stored %#x through the user client (%llu us)", (unsigned long long)seq, want, (unsigned long long)first_us);
			t0 = now_ns();
		}
	}
	if (!fails)
		say("200 more jobs ok, %llu us per submit+wait round trip", (unsigned long long)((now_ns() - t0) / 1000 / 200));
	in[0] = grp;
	(void)call(6, in, 1, NULL, 0);
	pIOServiceClose(conn);
	say("SUMMARY %s", fails ? "FAILED" : "PASS");
	return fails ? 1 : 0;
}
