/*
 * sweetgltest: OpenGL ES 3 through Mesa's GL state tracker on the cheetah Mali-G710 (stage d5, 2026-11-26).
 * Runs as `sweetcomputetest gl` (a child process of the compute/draw test, so it has its own SweetMaliCSF client and GPU VM).
 * The context comes from sweetgl-eagl (eagl_core + eagl_mesa: st_api_create_context on a panfrost screen); the screen fd is the
 * CSF emulation's (eagl_csf_compat.c maps sweet_drm_mali_open to sweet_drm_csf_open). GL is called through the _mesa_* entry
 * points of the static libmesa.a, the way the GLI table of libsweetgl does it.
 * Steps: context + GL_RENDERER; FBO with a 64x64 RGBA8 texture; glClear red + glReadPixels; GLSL ES 3.00 triangle (lower-left
 * half of NDC) in green + glReadPixels. Output: GLTEST lines through the kernel log (sweet_drm_csf_log).
 * Stage d6 (2026-11-27): an IOSurface (64x64 BGRA, IOSurface.framework, CPU-filled blue) becomes texture storage through
 * sgl_tex_image_surface (eagl_mesa import_resource -> drmPrimeFDToHandle -> SweetMaliCSF selector 11). (a) The GPU samples it into
 * the d5 FBO (expect blue); (b) the GPU renders into it (clear red + green triangle) and the CPU reads the surface memory (the path
 * a display surface needs). SURF lines.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <GLES3/gl3.h>
#include <dlfcn.h>
#include "eagl_core.h"
#include "eagl_mesa.h"

int sweet_drm_csf_log(const char *line, size_t n);

/* GL entry points of libmesa.a (GL_GLEXT_PROTOTYPES-free: declared here with the gl3.h types) */
extern void _mesa_GenTextures(GLsizei, GLuint *);
extern void _mesa_BindTexture(GLenum, GLuint);
extern void _mesa_TexImage2D(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
extern void _mesa_GenFramebuffers(GLsizei, GLuint *);
extern void _mesa_BindFramebuffer(GLenum, GLuint);
extern void _mesa_FramebufferTexture2D(GLenum, GLenum, GLenum, GLuint, GLint);
extern GLenum _mesa_CheckFramebufferStatus(GLenum);
extern void _mesa_Viewport(GLint, GLint, GLsizei, GLsizei);
extern void _mesa_ClearColor(GLfloat, GLfloat, GLfloat, GLfloat);
extern void _mesa_Clear(GLbitfield);
extern void _mesa_ReadPixels(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
extern GLuint _mesa_CreateShader(GLenum);
extern void _mesa_ShaderSource(GLuint, GLsizei, const GLchar *const *, const GLint *);
extern void _mesa_CompileShader(GLuint);
extern void _mesa_GetShaderiv(GLuint, GLenum, GLint *);
extern void _mesa_GetShaderInfoLog(GLuint, GLsizei, GLsizei *, GLchar *);
extern GLuint _mesa_CreateProgram(void);
extern void _mesa_AttachShader(GLuint, GLuint);
extern void _mesa_LinkProgram(GLuint);
extern void _mesa_GetProgramiv(GLuint, GLenum, GLint *);
extern void _mesa_GetProgramInfoLog(GLuint, GLsizei, GLsizei *, GLchar *);
extern void _mesa_UseProgram(GLuint);
extern void _mesa_GenBuffers(GLsizei, GLuint *);
extern void _mesa_BindBuffer(GLenum, GLuint);
extern void _mesa_BufferData(GLenum, GLsizeiptr, const void *, GLenum);
extern void _mesa_VertexAttribPointer(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
extern void _mesa_EnableVertexAttribArray(GLuint);
extern void _mesa_DrawArrays(GLenum, GLint, GLsizei);
extern GLenum _mesa_GetError(void);
extern void _mesa_TexParameteri(GLenum, GLenum, GLint);

int sweet_drm_csf_surface_sync(uint32_t id);

/* libsweetgl's gli_table.c provides these in the dylib (same stubs as eagl_mesa_link_test.c) */
void sweet_gli_note_tex_size(unsigned tex, unsigned w, unsigned h) { (void)tex; (void)w; (void)h; }
void sweet_th_note_attach(unsigned tex, unsigned surf_id, unsigned w, unsigned h, unsigned fmt)
{
	(void)tex; (void)surf_id; (void)w; (void)h; (void)fmt;
}
void sweet_gap(const char *area, const char *fmt, ...) { (void)area; (void)fmt; }

static void gsay(const char *fmt, ...)
{
	char b[256];
	va_list ap;
	int n;

	memcpy(b, "GLTEST ", 7);
	va_start(ap, fmt);
	n = vsnprintf(b + 7, sizeof(b) - 9, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if (n > (int)sizeof(b) - 9)
		n = (int)sizeof(b) - 9;
	n += 7;
	b[n++] = '\n';
	(void)sweet_drm_csf_log(b, (size_t)n);
}

static GLuint shader(GLenum type, const char *src, const char *name)
{
	GLuint s = _mesa_CreateShader(type);
	GLint ok = 0;

	_mesa_ShaderSource(s, 1, &src, NULL);
	_mesa_CompileShader(s);
	_mesa_GetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[200] = "";

		_mesa_GetShaderInfoLog(s, sizeof(log), NULL, log);
		gsay("FAIL compile %s: %s", name, log);
		return 0;
	}
	return s;
}

static void count(const uint32_t *px, unsigned *red, unsigned *green)
{
	*red = *green = 0;
	for (unsigned i = 0; i < 64 * 64; i++) {
		*red += px[i] == 0xFF0000FFu;
		*green += px[i] == 0xFF00FF00u;
	}
}

/* ---- stage d6: IOSurface (opaque CF/IOSurface types: the SDK headers clash with Mesa's) ---- */
static struct {
	void *(*DictCreateMutable)(void *, long, const void *, const void *);
	void (*DictSetValue)(void *, const void *, const void *);
	void *(*NumberCreate)(void *, long, const void *);
	void *(*StringCreate)(void *, const char *, uint32_t);
	void (*Release)(const void *);
	const void *keycb, *valcb;
	void *(*Create)(void *);
	uint32_t (*GetID)(void *);
	int (*Lock)(void *, uint32_t, uint32_t *);
	int (*Unlock)(void *, uint32_t, uint32_t *);
	void *(*Base)(void *);
	size_t (*AllocSize)(void *), (*Bpr)(void *), (*Width)(void *), (*Height)(void *);
	uint32_t (*Format)(void *);
} SF;

static int sf_load(void)
{
	void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_NOW);
	void *io = dlopen("/System/Library/Frameworks/IOSurface.framework/IOSurface", RTLD_NOW);

	if (!cf || !io)
		return -1;
#define L(h, f, n) (*(void **)&SF.f = dlsym(h, n))
	L(cf, DictCreateMutable, "CFDictionaryCreateMutable");
	L(cf, DictSetValue, "CFDictionarySetValue");
	L(cf, NumberCreate, "CFNumberCreate");
	L(cf, StringCreate, "CFStringCreateWithCString");
	L(cf, Release, "CFRelease");
	SF.keycb = dlsym(cf, "kCFTypeDictionaryKeyCallBacks");
	SF.valcb = dlsym(cf, "kCFTypeDictionaryValueCallBacks");
	L(io, Create, "IOSurfaceCreate");
	L(io, GetID, "IOSurfaceGetID");
	L(io, Lock, "IOSurfaceLock");
	L(io, Unlock, "IOSurfaceUnlock");
	L(io, Base, "IOSurfaceGetBaseAddress");
	L(io, AllocSize, "IOSurfaceGetAllocSize");
	L(io, Bpr, "IOSurfaceGetBytesPerRow");
	L(io, Width, "IOSurfaceGetWidth");
	L(io, Height, "IOSurfaceGetHeight");
	L(io, Format, "IOSurfaceGetPixelFormat");
#undef L
	return SF.DictCreateMutable && SF.DictSetValue && SF.NumberCreate && SF.StringCreate && SF.Release && SF.keycb && SF.valcb &&
	    SF.Create && SF.GetID && SF.Lock && SF.Unlock && SF.Base && SF.AllocSize && SF.Bpr && SF.Width && SF.Height && SF.Format ? 0 : -1;
}

static void sf_set(void *d, const char *key, int32_t v)
{
	void *k = SF.StringCreate(NULL, key, 0x08000100u);	/* kCFStringEncodingUTF8 */
	void *n = SF.NumberCreate(NULL, 3, &v);			/* kCFNumberSInt32Type */

	SF.DictSetValue(d, k, n);
	SF.Release(k);
	SF.Release(n);
}

/* BGRA words as the CPU reads them (little endian B, G, R, A) */
#define SF_BLUE		0xFF0000FFu
#define SF_GREEN	0xFF00FF00u
#define SF_RED		0xFFFF0000u

static void sf_count(void *surf, unsigned *red, unsigned *green, unsigned *blue, uint32_t *p0)
{
	const uint8_t *base = SF.Base(surf);
	size_t bpr = SF.Bpr(surf);

	*red = *green = *blue = 0;
	*p0 = *(const uint32_t *)base;
	for (unsigned y = 0; y < 64; y++)
		for (unsigned x = 0; x < 64; x++) {
			uint32_t v = ((const uint32_t *)(base + y * bpr))[x];

			*red += v == SF_RED;
			*green += v == SF_GREEN;
			*blue += v == SF_BLUE;
		}
}

static int surface_test(sgl_ctx *c, GLuint fbo_d5, GLuint prog_green)
{
	static uint32_t px[64 * 64];
	static const GLfloat quad[] = { -1, -1, 0, 1, 1, -1, 0, 1, -1, 1, 0, 1, 1, 1, 0, 1 };
	static const GLfloat tri[] = { -1, -1, 0, 1, 1, -1, 0, 1, -1, 1, 0, 1 };
	static const char *vs_src = "#version 300 es\nlayout(location = 0) in vec4 pos;\nout vec2 uv;\n"
	    "void main() { uv = pos.xy * 0.5 + 0.5; gl_Position = pos; }\n";
	static const char *fs_src = "#version 300 es\nprecision mediump float;\nuniform sampler2D t;\nin vec2 uv;\nout vec4 color;\n"
	    "void main() { color = texture(t, uv); }\n";
	struct sweet_gl_surface ss;
	unsigned red, green, blue, other;
	uint32_t p0;
	GLuint tex, fbo, vs, fs, prog, vbo;
	GLint linked = 0;
	void *d, *surf;
	int r, ok = 1;

	if (sf_load()) {
		gsay("SURF FAIL dlopen/dlsym of CoreFoundation / IOSurface");
		return 1;
	}
	d = SF.DictCreateMutable(NULL, 0, SF.keycb, SF.valcb);
	sf_set(d, "IOSurfaceWidth", 64);
	sf_set(d, "IOSurfaceHeight", 64);
	sf_set(d, "IOSurfaceBytesPerElement", 4);
	sf_set(d, "IOSurfaceBytesPerRow", 256);
	sf_set(d, "IOSurfacePixelFormat", 0x42475241);	/* 'BGRA' */
	surf = SF.Create(d);
	SF.Release(d);
	if (!surf) {
		gsay("SURF FAIL IOSurfaceCreate");
		return 1;
	}
	/* va: on gs101 the GPU VA of the ObjC layer's import (selector 5); on CSF Mesa binds the BO itself, so eagl only needs a nonzero
	 * value that is stable per surface (surf_ok, and the import cache key): the id */
	ss = (struct sweet_gl_surface){ .id = SF.GetID(surf), .va = SF.GetID(surf), .len = SF.AllocSize(surf), .bytes_per_row = (uint32_t)SF.Bpr(surf),
	    .w = (uint32_t)SF.Width(surf), .h = (uint32_t)SF.Height(surf), .format = SF.Format(surf), .cpu = NULL };
	gsay("SURF created id %u %ux%u bpr %u len %llu fmt %#x", ss.id, ss.w, ss.h, ss.bytes_per_row, (unsigned long long)ss.len, ss.format);

	/* CPU fill blue before the import (the import cleans the CPU caches) */
	if (SF.Lock(surf, 0, NULL)) {
		gsay("SURF FAIL IOSurfaceLock");
		return 1;
	}
	for (unsigned y = 0; y < 64; y++)
		for (unsigned x = 0; x < 64; x++)
			((uint32_t *)((uint8_t *)SF.Base(surf) + y * ss.bytes_per_row))[x] = SF_BLUE;
	SF.Unlock(surf, 0, NULL);

	_mesa_GenTextures(1, &tex);
	_mesa_BindTexture(GL_TEXTURE_2D, tex);
	r = sgl_tex_image_surface(c, &ss, GL_TEXTURE_2D, GL_RGBA, 64, 64, 0x80E1 /* GL_BGRA_EXT */, GL_UNSIGNED_BYTE, 0, 0);
	gsay("SURF texImageIOSurface -> %d, error %#x", r, _mesa_GetError());
	if (r)
		return 1;
	_mesa_BindTexture(GL_TEXTURE_2D, tex);
	_mesa_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	_mesa_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

	/* (a) sample the surface into the d5 FBO */
	vs = shader(GL_VERTEX_SHADER, vs_src, "surf vs");
	fs = shader(GL_FRAGMENT_SHADER, fs_src, "surf fs");
	if (!vs || !fs)
		return 1;
	prog = _mesa_CreateProgram();
	_mesa_AttachShader(prog, vs);
	_mesa_AttachShader(prog, fs);
	_mesa_LinkProgram(prog);
	_mesa_GetProgramiv(prog, GL_LINK_STATUS, &linked);
	if (!linked) {
		gsay("SURF FAIL link sampler program");
		return 1;
	}
	_mesa_BindFramebuffer(GL_FRAMEBUFFER, fbo_d5);
	_mesa_Viewport(0, 0, 64, 64);
	_mesa_UseProgram(prog);
	_mesa_GenBuffers(1, &vbo);
	_mesa_BindBuffer(GL_ARRAY_BUFFER, vbo);
	_mesa_BufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
	_mesa_VertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, NULL);
	_mesa_EnableVertexAttribArray(0);
	_mesa_DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	memset(px, 0xEE, sizeof(px));
	_mesa_ReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, px);
	blue = 0;
	for (unsigned i = 0; i < 64 * 64; i++)
		blue += px[i] == 0xFFFF0000u;	/* RGBA bytes 00 00 FF FF */
	gsay("SURF sample: %u of 4096 blue, px0 %#x, error %#x", blue, px[0], _mesa_GetError());
	ok &= blue == 4096;

	/* (b) render into the surface: clear red, green triangle, then the CPU reads the surface memory */
	_mesa_GenFramebuffers(1, &fbo);
	_mesa_BindFramebuffer(GL_FRAMEBUFFER, fbo);
	_mesa_FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
	r = (int)_mesa_CheckFramebufferStatus(GL_FRAMEBUFFER);
	gsay("SURF render fbo status %#x", r);
	if (r != GL_FRAMEBUFFER_COMPLETE)
		return 1;
	_mesa_Viewport(0, 0, 64, 64);
	_mesa_ClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	_mesa_Clear(GL_COLOR_BUFFER_BIT);
	_mesa_UseProgram(prog_green);
	_mesa_BufferData(GL_ARRAY_BUFFER, sizeof(tri), tri, GL_STATIC_DRAW);
	_mesa_VertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, NULL);
	_mesa_DrawArrays(GL_TRIANGLES, 0, 3);
	r = sgl_flush(c);	/* glFinish: returns when the GPU wrote the pixels */
	gsay("SURF render flush -> %d, error %#x, cache sync -> %d", r, _mesa_GetError(), sweet_drm_csf_surface_sync(ss.id));
	if (SF.Lock(surf, 1 /* kIOSurfaceLockReadOnly */, NULL)) {
		gsay("SURF FAIL IOSurfaceLock (read)");
		return 1;
	}
	sf_count(surf, &red, &green, &blue, &p0);
	SF.Unlock(surf, 1, NULL);
	other = 4096 - red - green - blue;
	gsay("SURF render, CPU view: %u green, %u red, %u blue, %u other of 4096; word0 %#x", green, red, blue, other, p0);
	ok &= green >= 1900 && green <= 2200 && red + green == 4096;
	gsay("SURF SUMMARY %s", ok ? "PASS" : "FAILED");
	_mesa_BindFramebuffer(GL_FRAMEBUFFER, 0);
	return ok ? 0 : 1;
}

int sweet_gl_test(void)
{
	static uint32_t px[64 * 64];
	static const GLfloat tri[] = { -1, -1, 0, 1, 1, -1, 0, 1, -1, 1, 0, 1 };
	static const char *vs_src = "#version 300 es\nlayout(location = 0) in vec4 pos;\nvoid main() { gl_Position = pos; }\n";
	static const char *fs_src = "#version 300 es\nprecision mediump float;\nout vec4 color;\nvoid main() { color = vec4(0.0, 1.0, 0.0, 1.0); }\n";
	GLuint tex, fbo, vs, fs, prog, vbo;
	GLint linked = 0;
	unsigned red, green;
	int r, ok = 1;
	sgl_ctx *c;

	r = sgl_set_backend(sweet_gl_mesa_backend());
	if (r) {
		gsay("FAIL set_backend %d", r);
		return 1;
	}
	c = sgl_context_create(SGL_API_ES3);
	if (!c) {
		gsay("FAIL context_create errno %d", errno);
		return 1;
	}
	r = sgl_set_current(c);
	if (r) {
		gsay("FAIL set_current %d", r);
		return 1;
	}
	gsay("context: %s / %s", sweet_gl_mesa_get_string(GL_RENDERER) ?: "(null)", sweet_gl_mesa_get_string(GL_VERSION) ?: "(null)");

	_mesa_GenTextures(1, &tex);
	_mesa_BindTexture(GL_TEXTURE_2D, tex);
	_mesa_TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	_mesa_GenFramebuffers(1, &fbo);
	_mesa_BindFramebuffer(GL_FRAMEBUFFER, fbo);
	_mesa_FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
	r = (int)_mesa_CheckFramebufferStatus(GL_FRAMEBUFFER);
	gsay("fbo status %#x (complete = %#x)", r, GL_FRAMEBUFFER_COMPLETE);
	if (r != GL_FRAMEBUFFER_COMPLETE)
		return 1;
	_mesa_Viewport(0, 0, 64, 64);

	/* glClear */
	_mesa_ClearColor(1.0f, 0.0f, 0.0f, 1.0f);
	_mesa_Clear(GL_COLOR_BUFFER_BIT);
	memset(px, 0xEE, sizeof(px));
	_mesa_ReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, px);
	count(px, &red, &green);
	gsay("glClear: %u of 4096 red, px0 %#x, error %#x", red, px[0], _mesa_GetError());
	ok &= red == 4096;

	/* triangle */
	vs = shader(GL_VERTEX_SHADER, vs_src, "vs");
	fs = shader(GL_FRAGMENT_SHADER, fs_src, "fs");
	if (!vs || !fs)
		return 1;
	prog = _mesa_CreateProgram();
	_mesa_AttachShader(prog, vs);
	_mesa_AttachShader(prog, fs);
	_mesa_LinkProgram(prog);
	_mesa_GetProgramiv(prog, GL_LINK_STATUS, &linked);
	if (!linked) {
		char log[200] = "";

		_mesa_GetProgramInfoLog(prog, sizeof(log), NULL, log);
		gsay("FAIL link: %s", log);
		return 1;
	}
	gsay("GLSL ES 3.00 program linked");
	_mesa_UseProgram(prog);
	_mesa_GenBuffers(1, &vbo);
	_mesa_BindBuffer(GL_ARRAY_BUFFER, vbo);
	_mesa_BufferData(GL_ARRAY_BUFFER, sizeof(tri), tri, GL_STATIC_DRAW);
	_mesa_VertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, NULL);
	_mesa_EnableVertexAttribArray(0);
	_mesa_DrawArrays(GL_TRIANGLES, 0, 3);
	memset(px, 0xEE, sizeof(px));
	_mesa_ReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, px);
	count(px, &red, &green);
	gsay("glDrawArrays: %u green, %u red, %u other of 4096; error %#x", green, red, 4096 - red - green, _mesa_GetError());
	ok &= green >= 1900 && green <= 2200 && red + green == 4096;

	ok &= surface_test(c, fbo, prog) == 0;

	r = sgl_flush(c);
	sgl_set_current(NULL);
	sgl_context_destroy(c);
	gsay("SUMMARY %s", ok && !r ? "PASS" : "FAILED");
	return ok && !r ? 0 : 1;
}
