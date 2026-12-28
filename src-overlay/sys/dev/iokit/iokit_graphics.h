/*
 * NextBSD IORegistry graphics bridge (nextbsd/nextbsd#1066). Private to
 * sys/dev/iokit: iokit_drm.c forwards each connector hotplug to the
 * device's IOFramebuffer entries through it. See iokit_graphics.c.
 */

#ifndef _DEV_IOKIT_IOKIT_GRAPHICS_H_
#define	_DEV_IOKIT_IOKIT_GRAPHICS_H_

#ifdef _KERNEL
struct _device;

/* May sleep; call from a sleepable context with no lock held. */
void	iokit_graphics_message(struct _device *dev, uint32_t message,
	    uint64_t arg0, uint64_t arg1, const char *devnode);
#endif

#endif /* !_DEV_IOKIT_IOKIT_GRAPHICS_H_ */
