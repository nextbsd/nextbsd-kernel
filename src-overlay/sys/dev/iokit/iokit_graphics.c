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
 * IODisplay (nextbsd/nextbsd#1058). drm.ko also invokes the
 * drm_connector_probed eventhandler at the end of each connector probe
 * (patch 0018) with the connector's id, name, state and the EDID the probe
 * read. While a connector is connected, an IODisplay entry named after it
 * ("HDMI-A-1") sits under the device's IOFramebuffer with IODisplayEDID
 * (binary, #1064) and Apple's DisplayVendorID / DisplayProductID /
 * DisplaySerialNumber from the EDID. A probe that changes nothing changes
 * nothing here. A different EDID is a different display: the old entry is
 * retired and a new one published, so a client's kIOFirstMatchNotification
 * on IODisplay fires once per display connected. Disconnect retires it.
 * Probes run with modeset locks held, so the handler only copies the event
 * and a taskqueue_thread task publishes, as iokit_drm.c does.
 *
 * Not here yet (rest of #1066): the IOBootFramebuffer entry for the
 * loader's console framebuffer, the driver ops table, connect-change
 * acknowledgements and the exclusive server open. Not here yet (rest of
 * #1058): reading the EDID once per connect inside DRM.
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
#include <sys/mutex.h>
#include <sys/taskqueue.h>
#include <sys/bus.h>
#include <sys/eventhandler.h>
#include <sys/nv.h>
#include <sys/ioregistry.h>

#include <dev/iokit/iokit_graphics.h>

#define	IOKIT_FB_CLASS		"IOFramebuffer"
#define	IOKIT_DISP_CLASS	"IODisplay"
#define	IOKIT_DISP_EDID_MAX	32768	/* 256 extension blocks of 128 */
#define	IOKIT_DISP_QUEUE_MAX	64
#define	IOKIT_DISP_NAME_MAX	32

typedef void (*drm_kms_registered_fn)(void *, device_t, int, const char *,
    const char *);
typedef void (*drm_kms_unregistered_fn)(void *, device_t, int,
    const char *, const char *);
EVENTHANDLER_DECLARE(drm_kms_registered, drm_kms_registered_fn);
EVENTHANDLER_DECLARE(drm_kms_unregistered, drm_kms_unregistered_fn);

typedef void (*drm_connector_probed_fn)(void *, device_t, uint32_t,
    const char *, int, const void *, size_t);
EVENTHANDLER_DECLARE(drm_connector_probed, drm_connector_probed_fn);

static MALLOC_DEFINE(M_IOKITFB, "iokit_graphics", "IORegistry framebuffers");

struct iokit_fb_ent {
	LIST_ENTRY(iokit_fb_ent) link;
	device_t	dev;		/* lookup key only, never dereferenced */
	int		index;		/* primary minor, N in cardN */
	uint64_t	id;		/* registry id of the IOFramebuffer */
};

/* One IODisplay: a connected connector of a device with an IOFramebuffer. */
struct iokit_disp_ent {
	LIST_ENTRY(iokit_disp_ent) link;
	device_t	dev;		/* lookup key only */
	uint32_t	connector_id;
	uint64_t	fb_id;		/* its IOFramebuffer's registry id */
	uint64_t	id;		/* registry id of the IODisplay */
	size_t		edid_len;
	uint8_t		*edid;		/* what it was published with */
};

/* A probe result, queued by the handler for the task. */
struct iokit_disp_ev {
	STAILQ_ENTRY(iokit_disp_ev) link;
	device_t	dev;		/* compared only, never dereferenced */
	uint32_t	connector_id;
	int		connected;
	char		name[IOKIT_DISP_NAME_MAX];
	size_t		edid_len;
	uint8_t		edid[];
};

static LIST_HEAD(, iokit_fb_ent) iokit_fb_list =
    LIST_HEAD_INITIALIZER(iokit_fb_list);
static LIST_HEAD(, iokit_disp_ent) iokit_disp_list =
    LIST_HEAD_INITIALIZER(iokit_disp_list);
static struct sx iokit_graphics_lock;
SX_SYSINIT(iokit_graphics_lock, &iokit_graphics_lock, "iokit graphics");
static eventhandler_tag iokit_fb_reg_tag;
static eventhandler_tag iokit_fb_unreg_tag;
static eventhandler_tag iokit_disp_tag;

static STAILQ_HEAD(, iokit_disp_ev) iokit_disp_queue =
    STAILQ_HEAD_INITIALIZER(iokit_disp_queue);
static u_int iokit_disp_queued;
static struct mtx iokit_disp_mtx;
MTX_SYSINIT(iokit_disp_mtx, &iokit_disp_mtx, "iokit display", MTX_DEF);
static struct task iokit_disp_task;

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

/* Retire and free an IODisplay already off the list. */
static void
iokit_disp_retire(struct iokit_disp_ent *de)
{
	(void)ioreg_retire_virtual(de->id);
	free(de->edid, M_IOKITFB);
	free(de, M_IOKITFB);
}

static void
iokit_fb_unregistered(void *arg __unused, device_t dev, int index,
    const char *name __unused, const char *driver __unused)
{
	struct iokit_fb_ent *fe;
	struct iokit_disp_ent *de, *dn;

	sx_xlock(&iokit_graphics_lock);
	fe = iokit_fb_find_locked(dev, index);
	if (fe == NULL) {
		sx_xunlock(&iokit_graphics_lock);
		return;
	}
	LIST_REMOVE(fe, link);
	/* Children first: the registry doesn't cascade. */
	LIST_FOREACH_SAFE(de, &iokit_disp_list, link, dn) {
		if (de->fb_id == fe->id) {
			LIST_REMOVE(de, link);
			iokit_disp_retire(de);
		}
	}
	sx_xunlock(&iokit_graphics_lock);
	(void)ioreg_retire_virtual(fe->id);
	free(fe, M_IOKITFB);
}

/* The device's IOFramebuffer, or NULL. */
static struct iokit_fb_ent *
iokit_fb_find_dev_locked(device_t dev)
{
	struct iokit_fb_ent *fe;

	LIST_FOREACH(fe, &iokit_fb_list, link) {
		if (fe->dev == dev)
			return (fe);
	}
	return (NULL);
}

static struct iokit_disp_ent *
iokit_disp_find_locked(device_t dev, uint32_t connector_id)
{
	struct iokit_disp_ent *de;

	LIST_FOREACH(de, &iokit_disp_list, link) {
		if (de->dev == dev && de->connector_id == connector_id)
			return (de);
	}
	return (NULL);
}

/*
 * The IODisplay's keys. Apple's DisplayVendorID is the EDID manufacturer
 * code (bytes 8-9, big-endian), DisplayProductID and DisplaySerialNumber
 * the product code and serial (bytes 10-11 and 12-15, little-endian); they
 * are left out when the EDID has no valid base block header.
 */
static nvlist_t *
iokit_disp_props(const struct iokit_disp_ev *ev)
{
	static const uint8_t hdr[8] = { 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	    0 };
	const uint8_t *e = ev->edid;
	nvlist_t *props;

	props = nvlist_create(0);
	nvlist_add_string(props, "org.nextbsd.drm.Connector", ev->name);
	nvlist_add_number(props, "org.nextbsd.drm.ConnectorID",
	    ev->connector_id);
	if (ev->edid_len == 0)
		return (props);
	nvlist_add_binary(props, "IODisplayEDID", e, ev->edid_len);
	if (ev->edid_len >= 128 && memcmp(e, hdr, sizeof(hdr)) == 0) {
		nvlist_add_number(props, "DisplayVendorID",
		    ((uint32_t)e[8] << 8) | e[9]);
		nvlist_add_number(props, "DisplayProductID",
		    (uint32_t)e[10] | ((uint32_t)e[11] << 8));
		nvlist_add_number(props, "DisplaySerialNumber",
		    (uint32_t)e[12] | ((uint32_t)e[13] << 8) |
		    ((uint32_t)e[14] << 16) | ((uint32_t)e[15] << 24));
	}
	return (props);
}

/* One probe result: publish, replace or retire the connector's IODisplay. */
static void
iokit_disp_apply(const struct iokit_disp_ev *ev)
{
	struct iokit_fb_ent *fe;
	struct iokit_disp_ent *de, *nde;

	sx_xlock(&iokit_graphics_lock);
	fe = iokit_fb_find_dev_locked(ev->dev);
	de = iokit_disp_find_locked(ev->dev, ev->connector_id);
	if (de != NULL && ev->connected && fe != NULL &&
	    de->fb_id == fe->id && de->edid_len == ev->edid_len &&
	    (ev->edid_len == 0 ||
	    memcmp(de->edid, ev->edid, ev->edid_len) == 0)) {
		sx_xunlock(&iokit_graphics_lock);	/* nothing changed */
		return;
	}
	if (de != NULL) {			/* gone, or a new display */
		LIST_REMOVE(de, link);
		iokit_disp_retire(de);
	}
	if (!ev->connected || fe == NULL) {
		sx_xunlock(&iokit_graphics_lock);
		return;
	}

	nde = malloc(sizeof(*nde), M_IOKITFB, M_WAITOK | M_ZERO);
	nde->dev = ev->dev;
	nde->connector_id = ev->connector_id;
	nde->fb_id = fe->id;
	if (ev->edid_len > 0) {
		nde->edid = malloc(ev->edid_len, M_IOKITFB, M_WAITOK);
		memcpy(nde->edid, ev->edid, ev->edid_len);
		nde->edid_len = ev->edid_len;
	}
	/* The registry takes ownership of the props, even on failure. */
	nde->id = ioreg_publish_virtual_under(fe->id, ev->name,
	    IOKIT_DISP_CLASS, iokit_disp_props(ev));
	if (nde->id == 0) {
		free(nde->edid, M_IOKITFB);
		free(nde, M_IOKITFB);
	} else
		LIST_INSERT_HEAD(&iokit_disp_list, nde, link);
	sx_xunlock(&iokit_graphics_lock);
}

static void
iokit_disp_deliver(void *arg __unused, int pending __unused)
{
	STAILQ_HEAD(, iokit_disp_ev) drain = STAILQ_HEAD_INITIALIZER(drain);
	struct iokit_disp_ev *ev;

	mtx_lock(&iokit_disp_mtx);
	STAILQ_CONCAT(&drain, &iokit_disp_queue);
	iokit_disp_queued = 0;
	mtx_unlock(&iokit_disp_mtx);

	while ((ev = STAILQ_FIRST(&drain)) != NULL) {
		STAILQ_REMOVE_HEAD(&drain, link);
		iokit_disp_apply(ev);
		free(ev, M_IOKITFB);
	}
}

/*
 * drm_connector_probed: runs with mode_config.mutex and possibly modeset
 * locks held, so only copy the result and queue it. An EDID too big for
 * the cap is passed on without its bytes; a full queue drops the event,
 * and the next probe of that connector brings it up to date.
 */
static void
iokit_disp_probed(void *arg __unused, device_t dev, uint32_t connector_id,
    const char *name, int connected, const void *edid, size_t len)
{
	struct iokit_disp_ev *ev;

	if (dev == NULL || name == NULL || name[0] == '\0')
		return;
	if (edid == NULL || len > IOKIT_DISP_EDID_MAX)
		len = 0;
	ev = malloc(sizeof(*ev) + len, M_IOKITFB, M_NOWAIT | M_ZERO);
	if (ev == NULL)
		return;
	ev->dev = dev;
	ev->connector_id = connector_id;
	ev->connected = connected;
	strlcpy(ev->name, name, sizeof(ev->name));
	if (len > 0)
		memcpy(ev->edid, edid, len);
	ev->edid_len = len;

	mtx_lock(&iokit_disp_mtx);
	if (iokit_disp_queued >= IOKIT_DISP_QUEUE_MAX) {
		mtx_unlock(&iokit_disp_mtx);
		free(ev, M_IOKITFB);
		return;
	}
	STAILQ_INSERT_TAIL(&iokit_disp_queue, ev, link);
	iokit_disp_queued++;
	mtx_unlock(&iokit_disp_mtx);
	taskqueue_enqueue(taskqueue_thread, &iokit_disp_task);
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
	TASK_INIT(&iokit_disp_task, 0, iokit_disp_deliver, NULL);
	iokit_disp_tag = EVENTHANDLER_REGISTER(drm_connector_probed,
	    iokit_disp_probed, NULL, EVENTHANDLER_PRI_ANY);
}
SYSINIT(iokit_graphics, SI_SUB_DRIVERS, SI_ORDER_ANY, iokit_graphics_init,
    NULL);
