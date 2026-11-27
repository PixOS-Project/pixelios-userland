/*
 * sweetgl-eagl's Mesa backend (eagl_mesa.c) opens its screen with sweet_drm_mali_open() and imports IOSurfaces through the SweetMali
 * (gs101, JM) emulation. On cheetah (gs201, CSF) both go to the CSF emulation (sweet_drm_csf.c): the screen fd, and the stand-in fd
 * registration that drmPrimeFDToHandle turns into SweetMaliCSF selector 11 (importSurface, stage d6).
 */
#include <errno.h>
#include <stdint.h>

int sweet_drm_csf_open(void);
int sweet_drm_csf_register_surface(int fd, uint32_t id, uint64_t size);
void sweet_drm_csf_unregister_surface(int fd);

int sweet_drm_mali_open(void)
{
	return sweet_drm_csf_open();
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
