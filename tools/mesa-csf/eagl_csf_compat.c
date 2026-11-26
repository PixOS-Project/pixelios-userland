/*
 * sweetgl-eagl's Mesa backend (eagl_mesa.c) opens its screen with sweet_drm_mali_open() and imports IOSurfaces through the
 * SweetMali (gs101, JM) user client. On cheetah (gs201, CSF) the screen comes from the CSF emulation instead; IOSurface import has
 * no CSF counterpart yet, so those calls fail cleanly (the offscreen GL test does not use them).
 */
#include <errno.h>
#include <stdint.h>

int sweet_drm_csf_open(void);

int sweet_drm_mali_open(void)
{
	return sweet_drm_csf_open();
}

int sweet_drm_mali_register_surface(int fd, uint32_t iosurface_id, uint64_t size)
{
	(void)fd;
	(void)iosurface_id;
	(void)size;
	errno = ENOSYS;
	return -1;
}

void sweet_drm_mali_unregister_surface(int fd)
{
	(void)fd;
}

int sweet_drm_mali_release_surface(uint32_t id)
{
	(void)id;
	errno = ENOSYS;
	return -1;
}
