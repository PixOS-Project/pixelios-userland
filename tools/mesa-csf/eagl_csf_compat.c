/*
 * sweetgl-eagl's Mesa backend (eagl_mesa.c) opens its screen with sweet_drm_mali_open() and imports IOSurfaces through the SweetMali
 * (gs101, JM) emulation. On cheetah (gs201, CSF) both go to the CSF emulation (sweet_drm_csf.c): the screen fd, and the stand-in fd
 * registration that drmPrimeFDToHandle turns into SweetMaliCSF selector 11 (importSurface, stage d6).
 */
#include <errno.h>
#include <stdint.h>
#include <unistd.h>

int sweet_drm_csf_open(void);
int sweet_drm_csf_register_surface(int fd, uint32_t id, uint64_t size);
void sweet_drm_csf_unregister_surface(int fd);

/* A dup, as the gs101 emulation returns: callers close it (dylib_main.m's probe does), and the CSF emulation's own device fd must stay open. */
int sweet_drm_mali_open(void)
{
	int fd = sweet_drm_csf_open();

	return fd < 0 ? -1 : dup(fd);
}

int sweet_drm_mali_register_surface(int fd, uint32_t iosurface_id, uint64_t size)
{
	return sweet_drm_csf_register_surface(fd, iosurface_id, size);
}

void sweet_drm_mali_unregister_surface(int fd)
{
	sweet_drm_csf_unregister_surface(fd);
}

/*
 * The gs101 emulation imports on the ObjC side too (selector 5) and closes such a BO here unless Mesa took it. On CSF only
 * drmPrimeFDToHandle imports, so Mesa owns every import (GEM_CLOSE when its resource dies): nothing to do.
 */
int sweet_drm_mali_release_surface(uint32_t id)
{
	(void)id;
	return 0;
}

/*
 * The EAGL shim's import hook (eagl_objc.m import_surface): on gs101 kernel selector 5 maps the surface and returns its GPU VA. On CSF Mesa binds
 * the imported BO itself (drmPrimeFDToHandle -> selector 11 at first use), so eagl only needs a nonzero value that is stable per surface
 * (eagl_core surf_ok and the eagl_mesa import cache key): the surface id. Nothing is imported here, so there is nothing to release.
 */
int sweet_gl_kernel_import(uint32_t surface_id, uint64_t *va)
{
	if (!va || surface_id == 0)
		return -EINVAL;
	*va = surface_id;
	return 0;
}

/* eagl_mesa.c's weak hook after a texImageIOSurface import: CA drew the surface with the CPU (cached mapping), the CSF GPU reads DRAM
 * non-coherently (gs201's DT has no dma-coherent on the GPU, research 2026-11-27): clean+invalidate it (SweetMaliCSF selector 9). */
int sweet_drm_csf_surface_sync(uint32_t id);
int sweet_gl_surface_cpu_written(uint32_t id)
{
	return sweet_drm_csf_surface_sync(id);
}

/* gli_table.c's glFlush/glFinish exit hook (weak there) feeds the gs101 lag-phase witness of sweet_drm_mali.c; nothing to record on CSF. */
void sweet_lagph_flush_exit(void)
{
}
