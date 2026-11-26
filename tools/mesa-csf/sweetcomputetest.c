/*
 * sweetcomputetest: first Mesa compute dispatch on the gs201 Mali-G710 (stage d3 of pixelios-kernel device/google/cheetah/docs/GPU-G710-2026-11-21.md).
 * Mesa 26.3.1 panfrost/panthor (static, tools/mesa-csf) on sweet_drm_csf.c (SweetMaliCSF user client, kernel patches 0425 + 0426).
 * Builds a NIR compute shader with 64 invocations that writes buf[i] = i * 3 + 7 to an SSBO, launches it with launch_grid, waits on the fence and
 * checks every word through a CPU map. Output to /dev/console with the prefix "CSFCOMPUTE"; one-shot launchd job (signed, see build-test.sh).
 */
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "pipe/p_context.h"
#include "pipe/p_defines.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "util/u_inlines.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "util/xmlconfig.h"
#include "util/driconf.h"

/* Option table as Mesa's pipe-loader builds it (pipe_loader.c gallium_driconf + the driver's driinfo): panfrost_create_screen
 * dereferences config->options and queries panfrost options, so a NULL config crashes (observed: SIGSEGV far 0x8, run csf8). */
static const driOptionDescription sweet_driconf[] = {
#include "gallium/auxiliary/pipe-loader/driinfo_gallium.h"
#include "gallium/drivers/panfrost/driinfo_panfrost.h"
};

struct pipe_screen *panfrost_drm_screen_create(int fd, const struct pipe_screen_config *config);
int sweet_drm_csf_open(void);

static int con = -1;
/* stderr (Mesa's assert / mesa_loge text) through the kernel log: a launchd job's stderr reaches nothing (run csf14), and the
 * loop run 2026-11-26 aborted with SIGABRT without a message */
#include <pthread.h>
int sweet_drm_csf_log(const char *line, size_t n);
static int err_pipe[2] = { -1, -1 };
static void *err_pump(void *arg)
{
	char b[256];
	ssize_t n;

	(void)arg;
	while ((n = read(err_pipe[0], b, sizeof(b) - 1)) > 0) {
		char line[255];
		int m = snprintf(line, sizeof(line), "STDERR %.*s", (int)n, b);

		if (m > 0)
			(void)sweet_drm_csf_log(line, (size_t)(m < (int)sizeof(line) ? m : (int)sizeof(line) - 1));
	}
	return NULL;
}
static void err_capture(void)
{
	pthread_t th;

	if (pipe(err_pipe) == 0 && dup2(err_pipe[1], 2) == 2)
		(void)pthread_create(&th, NULL, err_pump, NULL);
}

static uint64_t now_us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000ull + (uint64_t)t.tv_nsec / 1000;
}

int sweet_drm_csf_log(const char *line, size_t n);
static void say(const char *fmt, ...)
{
	char b[512];
	va_list ap;
	int n;

	/* one write per line: two writes (prefix, text) got split by other console output (observed, run csf13) */
	memcpy(b, "CSFCOMPUTE ", 11);
	va_start(ap, fmt);
	n = vsnprintf(b + 11, sizeof(b) - 13, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if (n > (int)sizeof(b) - 13)
		n = (int)sizeof(b) - 13;
	n += 11;
	b[n++] = '\n';
	if (n <= 255 && sweet_drm_csf_log(b, (size_t)n) == 0)	/* kernel log (SweetMaliCSF selector 10): console writes were dropped */
		return;
	if (con < 0)
		con = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);
	(void)!write(con >= 0 ? con : 2, b, (size_t)n);
}

#define N 64u

int main(void)
{
	int fd;
	struct pipe_screen *screen;
	struct pipe_context *ctx;
	struct pipe_resource *buf;
	struct pipe_shader_buffer sb;
	struct pipe_fence_handle *fence = NULL;
	struct pipe_transfer *xfer = NULL;
	const nir_shader_compiler_options *opts;
	nir_builder b;
	void *cso;
	uint32_t *p;
	unsigned bad = 0;

	{
		/* launchd gives the job no stderr: send Mesa's own messages ("Unhandled intrinsic ...") to the console log too */
		int c = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);

		if (c >= 0)
			dup2(c, 2);
	}
	for (int i = 0; i < 30 && (fd = sweet_drm_csf_open()) < 0; i++)
		sleep(1);
	if (fd < 0) {
		say("SKIP no SweetMaliCSF (boot-arg sweetcsf=3 or 4)");
		return 0;
	}
	{
		static driOptionCache info, cache;
		static struct pipe_screen_config cfg;

		driParseOptionInfo(&info, sweet_driconf, sizeof(sweet_driconf) / sizeof(sweet_driconf[0]));
		driParseConfigFiles(&cache, &info, &(driConfigFileParseParams){ .driverName = "panfrost" });
		cfg.options = &cache;
		cfg.options_info = &info;
		say("start: fd %d, %u driconf options", fd, (unsigned)(sizeof(sweet_driconf) / sizeof(sweet_driconf[0])));
		err_capture();
		screen = panfrost_drm_screen_create(fd, &cfg);
	}
	if (!screen) {
		say("FAIL panfrost_drm_screen_create");
		return 1;
	}
	say("screen %s / %s", screen->get_name(screen), screen->get_vendor(screen));
	ctx = screen->context_create(screen, NULL, 0);
	say("context %p", (void *)ctx);
	if (!ctx) {
		say("FAIL context_create");
		return 1;
	}
	opts = screen->nir_options[MESA_SHADER_COMPUTE];
	b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, opts, "sweetcompute");
	b.shader->info.workgroup_size[0] = N;
	b.shader->info.workgroup_size[1] = 1;
	b.shader->info.workgroup_size[2] = 1;
	b.shader->info.num_ssbos = 1;
	/* Set by GL's nir_lower_uniforms_to_ubo and by panfrost's own internal compute shaders (pan_mod_conv_cso.c:400);
	 * pan_shader.c:198 asserts it (observed: SIGABRT there, run csf11). */
	b.shader->info.first_ubo_is_default_ubo = true;
	{
		/* workgroup is N x 1 x 1, so the invocation index is local_invocation_id.x (the back end handles that one) */
		nir_def *i = nir_channel(&b, nir_load_local_invocation_id(&b), 0);
		nir_def *v = nir_iadd_imm(&b, nir_imul_imm(&b, i, 3), 7);

		nir_store_ssbo(&b, v, nir_imm_int(&b, 0), nir_imul_imm(&b, i, 4), .write_mask = 1, .align_mul = 4);
	}
	/* The lowering the GL state tracker runs on its own built-in NIR shaders (st_nir_builtins.c:42-55): the Bifrost/Valhall
	 * back end has no case for load_local_invocation_index (observed: abort in bi_emit_intrinsic, run csf12). */
	NIR_PASS(_, b.shader, nir_lower_system_values);
	{
		struct nir_lower_compute_system_values_options cso = { 0 };

		NIR_PASS(_, b.shader, nir_lower_compute_system_values, &cso);
	}
	nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
	b.shader->info.num_ssbos = 1;
	b.shader->info.first_ubo_is_default_ubo = true;
	{
		struct pipe_compute_state cs = { .ir_type = PIPE_SHADER_IR_NIR, .prog = b.shader };

		cso = ctx->create_compute_state(ctx, &cs);
	}
	if (!cso) {
		say("FAIL create_compute_state");
		return 1;
	}
	say("compute state compiled");
	ctx->bind_compute_state(ctx, cso);
	buf = pipe_buffer_create(screen, PIPE_BIND_SHADER_BUFFER, PIPE_USAGE_STAGING, N * 4);
	if (!buf) {
		say("FAIL buffer");
		return 1;
	}
	{
		uint32_t zero[N];

		memset(zero, 0xEE, sizeof(zero));
		pipe_buffer_write(ctx, buf, 0, sizeof(zero), zero);
	}
	sb.buffer = buf;
	sb.buffer_offset = 0;
	sb.buffer_size = N * 4;
	ctx->set_shader_buffers(ctx, MESA_SHADER_COMPUTE, 0, 1, &sb, 1);
	{
		struct pipe_grid_info g;

		memset(&g, 0, sizeof(g));
		g.work_dim = 1;
		g.block[0] = N; g.block[1] = 1; g.block[2] = 1;
		g.grid[0] = 1; g.grid[1] = 1; g.grid[2] = 1;
		ctx->launch_grid(ctx, &g);
	}
	say("launch_grid queued, flushing");
	ctx->flush(ctx, &fence, 0);
	if (!fence || !screen->fence_finish(screen, NULL, fence, 2000000000ull)) {
		say("FAIL fence (dispatch did not finish within 2 s)");
		return 1;
	}
	p = pipe_buffer_map(ctx, buf, PIPE_MAP_READ, &xfer);
	if (!p) {
		say("FAIL map");
		return 1;
	}
	for (unsigned i = 0; i < N; i++)
		if (p[i] != i * 3 + 7) {
			if (bad < 4)
				say("word %u = %#x want %#x", i, p[i], i * 3 + 7);
			bad++;
		}
	say("buf[0..3] = %u %u %u %u, buf[63] = %u", p[0], p[1], p[2], p[3], p[N - 1]);
	pipe_buffer_unmap(ctx, xfer);
	say("SUMMARY %s (%u of %u words wrong)", bad ? "FAILED" : "PASS", bad, N);
	if (bad)
		return 1;
	/*
	 * Repeat loop (d3 FLUSH_CACHE2 stall study, 2026-11-26): the stall is timing dependent (3 of 3 runs needed a kernel kick,
	 * then 0 of 3 after an unrelated timing change), so one dispatch per boot cannot show whether a kernel change removes it.
	 * LOOP_N dispatches, each with its own fence; the kernel counts its kicks.
	 */
	{
		enum { LOOP_N = 50 };
		unsigned pass = 0, fail = 0;
		uint64_t worst = 0, t_all = now_us();

		screen->fence_reference(screen, &fence, NULL);
		for (unsigned k = 0; k < LOOP_N; k++) {
			uint32_t fill[N];
			struct pipe_grid_info g;
			struct pipe_fence_handle *f = NULL;
			uint64_t t0, dt;
			unsigned wrong = 0;

			memset(fill, 0xEE, sizeof(fill));
			pipe_buffer_write(ctx, buf, 0, sizeof(fill), fill);
			memset(&g, 0, sizeof(g));
			g.work_dim = 1;
			g.block[0] = N; g.block[1] = 1; g.block[2] = 1;
			g.grid[0] = 1; g.grid[1] = 1; g.grid[2] = 1;
			t0 = now_us();
			ctx->launch_grid(ctx, &g);
			ctx->flush(ctx, &f, 0);
			if (!f || !screen->fence_finish(screen, NULL, f, 2000000000ull)) {
				say("LOOP %u: FAIL fence", k);
				fail++;
				if (f)
					screen->fence_reference(screen, &f, NULL);
				continue;
			}
			dt = now_us() - t0;
			if (dt > worst)
				worst = dt;
			screen->fence_reference(screen, &f, NULL);
			p = pipe_buffer_map(ctx, buf, PIPE_MAP_READ, &xfer);
			if (!p) {
				fail++;
				continue;
			}
			for (unsigned i = 0; i < N; i++)
				wrong += p[i] != i * 3 + 7;
			pipe_buffer_unmap(ctx, xfer);
			if (wrong) {
				say("LOOP %u: %u words wrong", k, wrong);
				fail++;
			} else {
				pass++;
			}
		}
		say("LOOP n=%u pass=%u fail=%u worst %llu us total %llu ms", (unsigned)LOOP_N, pass, fail, (unsigned long long)worst,
		    (unsigned long long)((now_us() - t_all) / 1000));
		return fail ? 1 : 0;
	}
}
