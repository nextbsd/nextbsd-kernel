/*
 * NextBSD IORegistry graphics bridge (nextbsd/nextbsd#1066, part of E93).
 *
 * Publishes an IOFramebuffer entry in the in-kernel IORegistry for every
 * DRM device that does modesetting, so a display server learns that a
 * display device exists from an IOKit matching notification
 * (IOServiceAddMatchingNotification(kIOFirstMatchNotification) on
 * IOServiceMatching("IOFramebuffer")), the way XNU's WindowServer finds its
 * framebuffers, instead of polling /dev/dri until a card appears. The GPU
 * driver is a kext that kextd loads whenever it loads it; the client sleeps
 * in mach_msg until the kernel tells it, however late that is.
 *
 * Hook. drm.ko (drm-kmod, a kext) invokes the drm_kms_registered
 * eventhandler at the end of a successful drm_dev_register() for a device
 * with DRIVER_MODESET, and drm_kms_unregistered as drm_dev_unregister()
 * starts; the patch is graphics/drm-kmod-patches/0017 in
 * nextbsd-kernel-extensions-graphics. A render-only device (v3d) is not
 * announced, so the entry means "a display device", which the generic DRM
 * minors can't say. EVENTHANDLER_INVOKE finds the lists by name at run time,
 * so drm.ko links nothing from here. The declarations below are the
 * contract and must stay identical to the ones in that patch:
 *
 *   dev     the newbus device the driver attached to (NULL for a virtual
 *           device)
 *   index   the primary minor's number, N in /dev/dri/cardN
 *   name    the primary minor's name, "card0"
 *   driver  the DRM driver's name, "vc4" or "i915"
 *
 * Entry. Name "cardN", class IOFramebuffer, under the GPU's newbus node, or
 * under IOResources for a virtual device. Properties use the IOBSD keys plus
 * org.nextbsd.* extras; the registry adds its own (id, name, class, path).
 * When the device unregisters the entry is retired, which sends
 * kIOMessageServiceIsTerminated to interest watches and DEPART to
 * kIOTerminatedNotification watches.
 *
 * Hotplug. iokit_drm.c already turns each connector hotplug into
 * kIOMessageServicePropertyChange on the GPU's newbus entry; it also calls
 * iokit_graphics_message() from its taskqueue task, which sends the same
 * message to the device's IOFramebuffer entry. A client that matched the
 * IOFramebuffer can then wait for a display to be connected with an
 * interest notification on that entry, again without polling.
 *
 * Context. drm_dev_register() and drm_dev_unregister() sleep already and
 * hold at most drm_global_mutex (sleepable), so the handlers publish and
 * retire directly; ioreg_publish_virtual() and ioreg_retire_virtual() take
 * sx locks and allocate M_WAITOK. Lock order: drm -> iokit_graphics_lock ->
 * registry. The device_t is kept only as a lookup key and never
 * dereferenced after the handler returns.
 *
 * Not here yet (rest of #1066): the IOBootFramebuffer entry for the
 * loader's console framebuffer, the driver ops table, connect-change
 * acknowledgements and the exclusive server open.
 *
 * Nothing here prints: a normal boot stays silent on the console.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/queue.h>
#include <sys/lock.h>
#include <sys/sx.h>
#include <sys/bus.h>
#include <sys/eventhandler.h>
#include <sys/nv.h>
#include <sys/ioregistry.h>

#include <dev/iokit/iokit_graphics.h>

#define	IOKIT_FB_CLASS		"IOFramebuffer"

typedef void (*drm_kms_registered_fn)(void *, device_t, int, const char *,
    const char *);
typedef void (*drm_kms_unregistered_fn)(void *, device_t, int,
    const char *, const char *);
EVENTHANDLER_DECLARE(drm_kms_registered, drm_kms_registered_fn);
EVENTHANDLER_DECLARE(drm_kms_unregistered, drm_kms_unregistered_fn);

static MALLOC_DEFINE(M_IOKITFB, "iokit_graphics", "IORegistry framebuffers");

struct iokit_fb_ent {
	LIST_ENTRY(iokit_fb_ent) link;
	device_t	dev;		/* lookup key only, never dereferenced */
	int		index;		/* primary minor, N in cardN */
	uint64_t	id;		/* registry id of the IOFramebuffer */
};

static LIST_HEAD(, iokit_fb_ent) iokit_fb_list =
    LIST_HEAD_INITIALIZER(iokit_fb_list);
static struct sx iokit_graphics_lock;
SX_SYSINIT(iokit_graphics_lock, &iokit_graphics_lock, "iokit graphics");
static eventhandler_tag iokit_fb_reg_tag;
static eventhandler_tag iokit_fb_unreg_tag;

static struct iokit_fb_ent *
iokit_fb_find_locked(device_t dev, int index)
{
	struct iokit_fb_ent *fe;

	sx_assert(&iokit_graphics_lock, SA_LOCKED);
	LIST_FOREACH(fe, &iokit_fb_list, link) {
		if (fe->dev == dev && fe->index == index)
			return (fe);
	}
	return (NULL);
}

static void
iokit_fb_registered(void *arg __unused, device_t dev, int index,
    const char *name, const char *driver)
{
	struct iokit_fb_ent *fe;
	nvlist_t *props;
	char bsdname[32], devnode[40];

	if (name == NULL || name[0] == '\0')
		return;
	snprintf(bsdname, sizeof(bsdname), "dri/%s", name);
	snprintf(devnode, sizeof(devnode), "/dev/%s", bsdname);

	props = nvlist_create(0);
	nvlist_add_string(props, "BSD Name", bsdname);
	nvlist_add_number(props, "BSD Unit", (uint64_t)index);
	nvlist_add_string(props, "org.nextbsd.DevNode", devnode);
	if (driver != NULL && driver[0] != '\0')
		nvlist_add_string(props, "org.nextbsd.drm.Driver", driver);

	fe = malloc(sizeof(*fe), M_IOKITFB, M_WAITOK | M_ZERO);
	fe->dev = dev;
	fe->index = index;

	sx_xlock(&iokit_graphics_lock);
	if (iokit_fb_find_locked(dev, index) != NULL) {
		sx_xunlock(&iokit_graphics_lock);
		nvlist_destroy(props);
		free(fe, M_IOKITFB);
		return;
	}
	/* The registry takes ownership of props, even on failure. */
	fe->id = ioreg_publish_virtual(dev, name, IOKIT_FB_CLASS, props);
	if (fe->id == 0) {
		sx_xunlock(&iokit_graphics_lock);
		free(fe, M_IOKITFB);
		return;
	}
	LIST_INSERT_HEAD(&iokit_fb_list, fe, link);
	sx_xunlock(&iokit_graphics_lock);
}

static void
iokit_fb_unregistered(void *arg __unused, device_t dev, int index,
    const char *name __unused, const char *driver __unused)
{
	struct iokit_fb_ent *fe;

	sx_xlock(&iokit_graphics_lock);
	fe = iokit_fb_find_locked(dev, index);
	if (fe != NULL)
		LIST_REMOVE(fe, link);
	sx_xunlock(&iokit_graphics_lock);
	if (fe == NULL)
		return;
	(void)ioreg_retire_virtual(fe->id);
	free(fe, M_IOKITFB);
}

/*
 * Called by iokit_drm.c's task for each connector hotplug on `dev`: send
 * the same message to that device's IOFramebuffer entries. Taskqueue
 * context, sleepable, no other lock held. The ids are copied out first so
 * no lock is held across the Mach send; a retired id matches nothing.
 */
void
iokit_graphics_message(device_t dev, uint32_t message, uint64_t arg0,
    uint64_t arg1, const char *devnode)
{
	struct iokit_fb_ent *fe;
	uint64_t ids[4];
	int i, n;

	if (dev == NULL)
		return;
	n = 0;
	sx_slock(&iokit_graphics_lock);
	LIST_FOREACH(fe, &iokit_fb_list, link) {
		if (fe->dev == dev && n < (int)nitems(ids))
			ids[n++] = fe->id;
	}
	sx_sunlock(&iokit_graphics_lock);
	for (i = 0; i < n; i++)
		ioreg_message_entry(ids[i], message, arg0, arg1, devnode);
}

/*
 * The kernel is up before any GPU kext loads, so there is nothing to catch
 * up on: every drm_dev_register() comes after this subscription.
 */
static void
iokit_graphics_init(void *arg __unused)
{
	iokit_fb_reg_tag = EVENTHANDLER_REGISTER(drm_kms_registered,
	    iokit_fb_registered, NULL, EVENTHANDLER_PRI_ANY);
	iokit_fb_unreg_tag = EVENTHANDLER_REGISTER(drm_kms_unregistered,
	    iokit_fb_unregistered, NULL, EVENTHANDLER_PRI_ANY);
}
SYSINIT(iokit_graphics, SI_SUB_DRIVERS, SI_ORDER_ANY, iokit_graphics_init,
    NULL);
