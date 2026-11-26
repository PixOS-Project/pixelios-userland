/*
 * sweetgltest: OpenGL ES 3 through Mesa's GL state tracker on the cheetah Mali-G710 (stage d5, 2026-11-26).
 * Runs as `sweetcomputetest gl` (a child process of the compute/draw test, so it has its own SweetMaliCSF client and GPU VM).
 * The context comes from sweetgl-eagl (eagl_core + eagl_mesa: st_api_create_context on a panfrost screen); the screen fd is the
 * CSF emulation's (eagl_csf_compat.c maps sweet_drm_mali_open to sweet_drm_csf_open). GL is called through the _mesa_* entry
 * points of the static libmesa.a, the way the GLI table of libsweetgl does it.
 * Steps: context + GL_RENDERER; FBO with a 64x64 RGBA8 texture; glClear red + glReadPixels; GLSL ES 3.00 triangle (lower-left
 * half of NDC) in green + glReadPixels. Output: GLTEST lines through the kernel log (sweet_drm_csf_log).
 */
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <GLES3/gl3.h>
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

	r = sgl_flush(c);
	sgl_set_current(NULL);
	sgl_context_destroy(c);
	gsay("SUMMARY %s", ok && !r ? "PASS" : "FAILED");
	return ok && !r ? 0 : 1;
}
