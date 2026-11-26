/*
 * sweetcomputetest: first Mesa compute dispatch on the gs201 Mali-G710 (stage d3 of pixelios-kernel device/google/cheetah/docs/GPU-G710-2026-11-21.md).
 * Mesa 26.3.1 panfrost/panthor (static, tools/mesa-csf) on sweet_drm_csf.c (SweetMaliCSF user client, kernel patches 0425 + 0426).
 * Builds a NIR compute shader with 64 invocations that writes buf[i] = i * 3 + 7 to an SSBO, launches it with launch_grid, waits on the fence and
 * checks every word through a CPU map. Output to /dev/console with the prefix "CSFCOMPUTE"; one-shot launchd job (signed, see build-test.sh).
 */
#include <errno.h>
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
#include "util/u_simple_shaders.h"
#include "pipe/p_shader_tokens.h"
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

/*
 * Draw phase (stage d4, 2026-11-26): the 3D path a GPU-composited UI needs, on a 64x64 RGBA8 render target.
 *  A: ctx->clear to red, read back: a fragment job, no geometry.
 *  B: one triangle (passthrough VS with POSITION + GENERIC0 colour, passthrough FS) covering the lower-left half of NDC in green over
 *     the red clear, read back: vertex/tiler job, tiler heap, rasterisation, fragment job, varyings.
 * The shaders are the gallium util helpers (TGSI, converted by panfrost); u_blitter uses the same ones.
 */
static int fence_wait(struct pipe_screen *screen, struct pipe_context *ctx, const char *what)
{
	struct pipe_fence_handle *f = NULL;
	int ok;

	ctx->flush(ctx, &f, 0);
	ok = f && screen->fence_finish(screen, NULL, f, 2000000000ull);
	if (f)
		screen->fence_reference(screen, &f, NULL);
	if (!ok)
		say("DRAW %s: FAIL fence (not done within 2 s)", what);
	return ok;
}

/* counts of pixels equal to a and to b; the rest is "other" */
static int rt_count(struct pipe_context *ctx, struct pipe_resource *rt, uint32_t a, uint32_t b, unsigned *na, unsigned *nb, uint32_t *p00,
    uint32_t *p_ll, uint32_t *p_ur)
{
	struct pipe_transfer *xfer = NULL;
	const uint8_t *map = pipe_texture_map(ctx, rt, 0, 0, PIPE_MAP_READ, 0, 0, 64, 64, &xfer);

	if (!map)
		return 0;
	*na = *nb = 0;
	for (unsigned y = 0; y < 64; y++) {
		const uint32_t *row = (const uint32_t *)(map + (size_t)y * xfer->stride);

		for (unsigned x = 0; x < 64; x++) {
			*na += row[x] == a;
			*nb += row[x] == b;
		}
	}
	*p00 = ((const uint32_t *)map)[0];
	*p_ll = ((const uint32_t *)(map + (size_t)60 * xfer->stride))[3];
	*p_ur = ((const uint32_t *)(map + (size_t)3 * xfer->stride))[60];
	pipe_texture_unmap(ctx, xfer);
	return 1;
}

static int draw_phase(struct pipe_screen *screen, struct pipe_context *ctx)
{
	const uint32_t red = 0xFF0000FFu, green = 0xFF00FF00u;	/* RGBA8 UNORM read as little-endian uint32 */
	struct pipe_resource tmpl, *rt, *vb;
	struct pipe_framebuffer_state fb;
	unsigned nr, ng;
	uint32_t p00, pll, pur;
	int ok = 1;

	memset(&tmpl, 0, sizeof(tmpl));
	tmpl.target = PIPE_TEXTURE_2D;
	tmpl.format = PIPE_FORMAT_R8G8B8A8_UNORM;
	tmpl.width0 = 64;
	tmpl.height0 = 64;
	tmpl.depth0 = 1;
	tmpl.array_size = 1;
	tmpl.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW;
	tmpl.usage = PIPE_USAGE_DEFAULT;
	rt = screen->resource_create(screen, &tmpl);
	if (!rt) {
		say("DRAW FAIL render target");
		return 0;
	}
	memset(&fb, 0, sizeof(fb));
	fb.width = 64;
	fb.height = 64;
	fb.layers = 1;
	fb.nr_cbufs = 1;
	fb.cbufs[0].format = tmpl.format;
	fb.cbufs[0].texture = rt;
	ctx->set_framebuffer_state(ctx, &fb);

	/* A: clear */
	{
		union pipe_color_union c;

		memset(&c, 0, sizeof(c));
		c.f[0] = 1.0f;
		c.f[3] = 1.0f;
		ctx->clear(ctx, PIPE_CLEAR_COLOR0, 0, 0, NULL, &c, 0.0, 0);
	}
	if (!fence_wait(screen, ctx, "clear"))
		return 0;
	if (!rt_count(ctx, rt, red, green, &nr, &ng, &p00, &pll, &pur)) {
		say("DRAW clear: FAIL map");
		return 0;
	}
	say("DRAW clear: %u of 4096 red, px(0,0) %#x", nr, p00);
	ok &= nr == 4096;

	/* B: triangle */
	{
		static const float verts[3][8] = {
			{ -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f },
			{ 1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f },
			{ -1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f },
		};
		const enum tgsi_semantic sem[2] = { TGSI_SEMANTIC_POSITION, TGSI_SEMANTIC_GENERIC };
		const unsigned idx[2] = { 0, 0 };
		struct pipe_vertex_element ve[2];
		struct pipe_vertex_buffer vbuf;
		struct pipe_blend_state blend;
		struct pipe_rasterizer_state rs;
		struct pipe_depth_stencil_alpha_state dsa;
		struct pipe_viewport_state vp;
		struct pipe_draw_info info;
		struct pipe_draw_start_count_bias draw;
		void *vs, *fs, *ves, *bs, *rss, *dsas;

		vs = util_make_vertex_passthrough_shader(ctx, 2, sem, idx, false);
		fs = util_make_fragment_passthrough_shader(ctx, TGSI_SEMANTIC_GENERIC, TGSI_INTERPOLATE_LINEAR, false);
		if (!vs || !fs) {
			say("DRAW triangle: FAIL shaders (vs %p fs %p)", vs, fs);
			return 0;
		}
		say("DRAW triangle: shaders compiled");
		memset(ve, 0, sizeof(ve));
		ve[0].src_offset = 0;
		ve[0].src_format = PIPE_FORMAT_R32G32B32A32_FLOAT;
		ve[0].src_stride = 32;
		ve[1].src_offset = 16;
		ve[1].src_format = PIPE_FORMAT_R32G32B32A32_FLOAT;
		ve[1].src_stride = 32;
		ves = ctx->create_vertex_elements_state(ctx, 2, ve);
		memset(&blend, 0, sizeof(blend));
		blend.rt[0].colormask = PIPE_MASK_RGBA;
		bs = ctx->create_blend_state(ctx, &blend);
		memset(&rs, 0, sizeof(rs));
		rs.cull_face = PIPE_FACE_NONE;
		rs.fill_front = PIPE_POLYGON_MODE_FILL;
		rs.fill_back = PIPE_POLYGON_MODE_FILL;
		rs.half_pixel_center = 1;
		rs.bottom_edge_rule = 1;
		rs.depth_clip_near = 1;
		rs.depth_clip_far = 1;
		rs.line_width = 1.0f;
		rs.point_size = 1.0f;
		rss = ctx->create_rasterizer_state(ctx, &rs);
		memset(&dsa, 0, sizeof(dsa));
		dsas = ctx->create_depth_stencil_alpha_state(ctx, &dsa);
		memset(&vp, 0, sizeof(vp));
		vp.scale[0] = 32.0f;
		vp.scale[1] = 32.0f;
		vp.scale[2] = 0.5f;
		vp.translate[0] = 32.0f;
		vp.translate[1] = 32.0f;
		vp.translate[2] = 0.5f;
		vp.swizzle_x = PIPE_VIEWPORT_SWIZZLE_POSITIVE_X;
		vp.swizzle_y = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Y;
		vp.swizzle_z = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Z;
		vp.swizzle_w = PIPE_VIEWPORT_SWIZZLE_POSITIVE_W;

		vb = pipe_buffer_create(screen, PIPE_BIND_VERTEX_BUFFER, PIPE_USAGE_DEFAULT, sizeof(verts));
		if (!vb || !ves || !bs || !rss || !dsas) {
			say("DRAW triangle: FAIL state objects");
			return 0;
		}
		pipe_buffer_write(ctx, vb, 0, sizeof(verts), verts);

		ctx->bind_vs_state(ctx, vs);
		ctx->bind_fs_state(ctx, fs);
		ctx->bind_blend_state(ctx, bs);
		ctx->bind_rasterizer_state(ctx, rss);
		ctx->bind_depth_stencil_alpha_state(ctx, dsas);
		ctx->set_viewport_states(ctx, 0, 1, &vp);
		ctx->set_sample_mask(ctx, ~0u);
		ctx->bind_vertex_elements_state(ctx, ves);
		memset(&vbuf, 0, sizeof(vbuf));
		vbuf.buffer.resource = NULL;
		pipe_resource_reference(&vbuf.buffer.resource, vb);	/* set_vertex_buffers takes ownership of this reference */
		ctx->set_vertex_buffers(ctx, 1, &vbuf);

		memset(&info, 0, sizeof(info));
		info.mode = MESA_PRIM_TRIANGLES;
		info.instance_count = 1;
		memset(&draw, 0, sizeof(draw));
		draw.start = 0;
		draw.count = 3;
		ctx->draw_vbo(ctx, &info, 0, NULL, &draw, 1);
		say("DRAW triangle: draw_vbo queued, flushing");
	}
	if (!fence_wait(screen, ctx, "triangle"))
		return 0;
	if (!rt_count(ctx, rt, red, green, &nr, &ng, &p00, &pll, &pur)) {
		say("DRAW triangle: FAIL map");
		return 0;
	}
	/* the triangle covers half the target: 2016 pixel centres strictly inside + the 32..64 on the diagonal per the fill rule */
	say("DRAW triangle: %u green, %u red, %u other of 4096; px(3,60) %#x px(60,3) %#x", ng, nr, 4096 - ng - nr, pll, pur);
	ok &= ng >= 1900 && ng <= 2200 && nr + ng == 4096;
	say("DRAW SUMMARY %s", ok ? "PASS" : "FAILED");
	pipe_resource_reference(&vb, NULL);
	pipe_resource_reference(&rt, NULL);
	return ok;
}

int sweet_gl_test(void);	/* sweetgltest.c */

/* stage d5: OpenGL ES in a child process (own SweetMaliCSF client and GPU VM); 0 = its SUMMARY was PASS */
#include <spawn.h>
#include <sys/wait.h>
extern char **environ;
static int gl_child(const char *self)
{
	char *argv[] = { (char *)"sweetcomputetest", (char *)"gl", NULL };
	pid_t pid;
	int st = 0, e = posix_spawn(&pid, self, NULL, NULL, argv, environ);

	if (e) {
		say("GL child: posix_spawn %s failed %d", self, e);
		return 1;
	}
	if (waitpid(pid, &st, 0) < 0) {
		say("GL child: waitpid failed %d", errno);
		return 1;
	}
	say("GL child: exit %d (signal %d)", WIFEXITED(st) ? WEXITSTATUS(st) : -1, WIFSIGNALED(st) ? WTERMSIG(st) : 0);
	return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
	if (argc > 1 && strcmp(argv[1], "gl") == 0) {
		err_capture();
		return sweet_gl_test();
	}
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
		{
			int drawn = draw_phase(screen, ctx), gl;

			/* release this process's GPU objects before the GL child runs (only one VM per client, separate clients) */
			ctx->destroy(ctx);
			screen->destroy(screen);
			gl = gl_child(argc > 0 && argv[0][0] == '/' ? argv[0] : "/usr/local/bin/sweetcomputetest");
			return (fail || !drawn || gl) ? 1 : 0;
		}
	}
}
