/*
 * NextBSD IORegistry graphics family (nextbsd/nextbsd#1066). See
 * iokit_graphics.c.
 *
 * iokit_drm.c forwards each connector hotplug to the device's
 * IOFramebuffer entries through iokit_graphics_message().
 *
 * In-kernel framebuffer drivers register an IOFramebuffer through the ops
 * table below, IOFramebuffer's driver methods in C: the boot framebuffer
 * (PE_Video) is the first. drm.ko links nothing from the kernel: it
 * registers one IOFramebuffer per active CRTC through the by-name
 * iofb_bridge_* eventhandlers (iokit_graphics.c), with a copy of this ops
 * layout (graphics#131). The layout is that contract: append only.
 */

#ifndef _DEV_IOKIT_IOKIT_GRAPHICS_H_
#define	_DEV_IOKIT_IOKIT_GRAPHICS_H_

#ifdef _KERNEL
struct _device;
struct nvlist;

/* May sleep; call from a sleepable context with no lock held. */
void	iokit_graphics_message(struct _device *dev, uint32_t message,
	    uint64_t arg0, uint64_t arg1, const char *devnode);

/* IODisplayModeInformation, reduced: one display mode. */
struct iofb_mode {
	uint32_t	id;		/* IODisplayModeID, nonzero */
	uint32_t	width;		/* nominalWidth, pixels */
	uint32_t	height;		/* nominalHeight, pixels */
	uint32_t	refresh;	/* refreshRate, 16.16 Hz; 0 unknown */
	uint32_t	flags;		/* kDisplayMode* flags */
};

/* IOPixelInformation, reduced: the layout of the current mode. */
struct iofb_pixel_info {
	uint32_t	bytes_per_row;
	uint32_t	bits_per_pixel;
	uint32_t	width;		/* activeWidth */
	uint32_t	height;		/* activeHeight */
	uint32_t	scale;		/* kPEScaleFactor*; 0 unknown */
	char		pixel_format[64]; /* IOPixelEncoding, "" unknown */
};

/* Display power states, IOFramebuffer's kIODisplay*PowerState order. */
#define	IOFB_POWER_OFF		0
#define	IOFB_POWER_DIM		1
#define	IOFB_POWER_ON		2

/*
 * The driver's methods. Any may be NULL: the family answers EOPNOTSUPP.
 * Each returns 0 or an errno. The getters are called when the entry's
 * properties are read and from kernel clients, in a sleepable context
 * with the family's sx lock shared, so they may sleep but must not call
 * back into the registry or the family.
 */
struct iofb_ops {
	int	(*get_current_mode)(void *sc, struct iofb_mode *mode);
	int	(*get_pixel_info)(void *sc, struct iofb_pixel_info *pi);
	/* The aperture: physical base and length of the scanout memory. */
	int	(*get_aperture)(void *sc, uint64_t *base, uint64_t *len);
	/* Fill up to `max' modes and set *count to how many there are. */
	int	(*get_modes)(void *sc, struct iofb_mode *modes, u_int max,
		    u_int *count);
	int	(*get_connection)(void *sc, bool *connected);
	/* Copy up to *len EDID bytes into buf; *len becomes the EDID size. */
	int	(*get_edid)(void *sc, void *buf, size_t *len);
	int	(*set_mode)(void *sc, uint32_t mode_id);
	int	(*set_power)(void *sc, int state);	/* IOFB_POWER_* */
};

struct iofb;

/*
 * iofb_register(): publish an IOFramebuffer named `name' under `parent'
 * (NULL: IOResources) driven by `ops' on `sc'. `props' (may be NULL) holds
 * extra keys; ownership passes in every case. Returns NULL on failure.
 * iofb_unregister() retires it; no op is called once it returns.
 * Both sleep.
 *
 * iofb_connect_change(): a display was connected or disconnected. The
 * hotplug path only increments the connect counter; the family sends
 * kIOMessageServiceIsSuspended later from a task. Safe with sleep mutexes
 * held, not with a spin lock or from an interrupt filter.
 *
 * iofb_set_mode() / iofb_set_power(): kernel clients' calls into the ops.
 */
struct iofb *iofb_register(struct _device *parent, const char *name,
	    const struct iofb_ops *ops, void *sc, struct nvlist *props);
void	iofb_unregister(struct iofb *fb);
void	iofb_connect_change(struct iofb *fb);
uint64_t iofb_registry_id(struct iofb *fb);
int	iofb_set_mode(struct iofb *fb, uint32_t mode_id);
int	iofb_set_power(struct iofb *fb, int state);
#endif

#endif /* !_DEV_IOKIT_IOKIT_GRAPHICS_H_ */
