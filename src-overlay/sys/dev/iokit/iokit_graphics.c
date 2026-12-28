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
 * Driver ops (#1066). An in-kernel framebuffer driver registers its
 * IOFramebuffer with iofb_register() and a struct iofb_ops
 * (iokit_graphics.h), IOFramebuffer's driver methods in C: current mode,
 * pixel information, aperture, modes, connection status, EDID, set mode
 * and power. The entry's properties come from the getters each time they
 * are read (ioreg_set_serializer()), so they never go stale and no driver
 * has to push updates. The cardN entries drm.ko announces carry only the
 * connect counter.
 *
 * drm.ko's bridge (nextbsd-kernel-extensions-graphics#131). drm.ko is a GPL
 * kext and links nothing from here, so it reaches iofb_register() through
 * three eventhandlers it invokes by name, like the ones above:
 * iofb_bridge_register publishes one IOFramebuffer per active CRTC, driven
 * by drm.ko's own struct iofb_ops (a copy of the layout in
 * iokit_graphics.h, the contract), and hands back an opaque handle;
 * iofb_bridge_unregister retires it; iofb_bridge_connect_change is the
 * hotplug hook, which only increments the connect counter. The entries sit
 * under the GPU's newbus node next to cardN, named by drm.ko
 * ("bochs-drmfb@0"), with org.nextbsd.drm.{Driver,Card,CRTC}. They have no
 * devnode: a display server still opens the card through cardN.
 *
 * EDID. An ops driver with get_edid shows the EDID of the display on its
 * output as IODisplayEDID (binary) on the IOFramebuffer itself.
 *
 * Connect counter (#1066), IOFramebuffer's connectChange. The hotplug path
 * only increments it: iofb_connect_change() for an ops driver, and each
 * connection change (property id 0) iokit_drm.c forwards for a DRM device.
 * A task then sends kIOMessageServiceIsSuspended to the entry's
 * kIOGeneralInterest clients with argument[0] = 1 (Apple's "true") and
 * argument[1] = the count it carries, its reference. Exactly one is
 * outstanding at a time: changes that arrive before a client acknowledges
 * it (IOREGIOCACK with that reference, IOServiceAcknowledgeNotification)
 * collapse into one follow-up carrying the newest count. With no client,
 * nobody is waited for and the count is simply taken as seen. If every
 * client the message went to has died, the next change or acknowledgement
 * stops waiting for it. No timers. The keys
 * org.nextbsd.fb.ConnectChangeCount, ...ConnectChangeAcknowledged and
 * ...ConnectChangePending show the state. The DRM entries keep sending
 * kIOMessageServicePropertyChange as well, which WindowServer follows
 * today (apps-windowserver fbwait.c).
 *
 * Boot framebuffer (#1066), IOGraphics' IOBootFramebuffer. At mountroot,
 * after every in-kernel driver has attached (a loader-less Pi finds its
 * firmware framebuffer only then) and before kextd loads any GPU kext, an
 * IOFramebuffer named IOBootFramebuffer is published under IOResources
 * when the platform expert has a console framebuffer (PE_state.video),
 * on a graphics boot or a text one. Its ops read PE_current_console(), so
 * it follows the console when a GPU driver moves it
 * (kPEBaseAddressChange). It has no devnode, so a display server that
 * opens /dev/dri/cardN skips it. AAPL,boot-display marks it.
 *
 * Exclusive server open: not here. The console follows the display
 * server's DRM master instead (kernel #500, nextbsd/nextbsd#1073): the
 * first master is kPEReleaseScreen and the last one dropped, including by
 * the holder's death, kPEAcquireScreen.
 *
 * Self-test: writing 1 to hw.iokit.framebuffer.selftest runs the counter
 * and the registration against a test framebuffer and leaves 0 (pass) or
 * the failing step in it; CI's ci/iofb-smoke.sh does that.
 *
 * Not here yet (rest of #1058): reading the EDID once per connect inside
 * DRM.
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
#include <sys/sysctl.h>
#include <sys/priv.h>
#include <sys/nv.h>
#include <sys/ioregistry.h>
#include <sys/iocatalogue.h>		/* SYSCTL_DECL(_hw_iokit) */
#include <sys/pexpert.h>

#include <dev/iokit/iokit_graphics.h>

#define	IOKIT_FB_CLASS		"IOFramebuffer"
#define	IOKIT_DISP_CLASS	"IODisplay"
#define	IOKIT_DISP_EDID_MAX	32768	/* 256 extension blocks of 128 */
#define	IOKIT_DISP_QUEUE_MAX	64
#define	IOKIT_DISP_NAME_MAX	32
#define	IOKIT_BOOTFB_NAME	"IOBootFramebuffer"

/* Darwin's kIOMessageServicePropertyChange and kIOMessageServiceIsSuspended,
 * iokit_common_msg(0x130) and (0x020); see <sys/mach/iokit_notify.h>. */
#define	IOKIT_FB_MSG_PROPERTY_CHANGE	0xe0000130
#define	IOKIT_FB_MSG_IS_SUSPENDED	0xe0000020

/* Clients one kIOMessageServiceIsSuspended is remembered as sent to. */
#define	IOFB_CC_CLIENTS		8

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

/*
 * The connect counter. count is bumped by the hotplug path; sent is the
 * count the outstanding kIOMessageServiceIsSuspended carries (its
 * reference), and acked the last count a client acknowledged or nobody
 * had to. clients[] are the watches that message went to.
 */
struct iofb_cc {
	uint64_t	count;
	uint64_t	sent;
	uint64_t	acked;
	bool		pending;	/* one message outstanding */
	u_int		nclients;
	uint64_t	clients[IOFB_CC_CLIENTS];
};

/* One IOFramebuffer: a DRM device's, or an ops driver's. */
struct iofb {
	LIST_ENTRY(iofb) link;
	bool		drm;		/* announced by drm.ko */
	device_t	dev;		/* lookup key only, never dereferenced */
	int		index;		/* DRM: primary minor, N in cardN */
	uint64_t	id;		/* registry id of the IOFramebuffer */
	char		devnode[40];	/* interest messages' devnode, or "" */
	const struct iofb_ops *ops;	/* NULL for a DRM device */
	void		*sc;
	struct mtx	cc_mtx;		/* guards cc */
	struct iofb_cc	cc;
	struct task	cc_task;	/* sends kIOMessageServiceIsSuspended */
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

static LIST_HEAD(, iofb) iokit_fb_list =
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

static struct iofb *iokit_bootfb;	/* under iokit_graphics_lock */
static eventhandler_tag iokit_bootfb_tag;

static struct iofb *
iokit_fb_find_locked(device_t dev, int index)
{
	struct iofb *fe;

	sx_assert(&iokit_graphics_lock, SA_LOCKED);
	LIST_FOREACH(fe, &iokit_fb_list, link) {
		if (fe->drm && fe->dev == dev && fe->index == index)
			return (fe);
	}
	return (NULL);
}

static struct iofb *
iokit_fb_find_id_locked(uint64_t id)
{
	struct iofb *fe;

	sx_assert(&iokit_graphics_lock, SA_LOCKED);
	LIST_FOREACH(fe, &iokit_fb_list, link) {
		if (fe->id == id)
			return (fe);
	}
	return (NULL);
}

/* ------------------------------------------------ connect counter ---- */

static bool
iofb_cc_has(const uint64_t *set, u_int n, uint64_t client)
{
	u_int i;

	for (i = 0; i < n; i++) {
		if (set[i] == client)
			return (true);
	}
	return (false);
}

/*
 * One step of the counter, given the entry's live general interest
 * clients. Returns true, with the reference in *ref, when a
 * kIOMessageServiceIsSuspended is to be sent now. Pure: the self-test
 * drives it directly.
 */
static bool
iofb_cc_step(struct iofb_cc *cc, const uint64_t *live, u_int nlive,
    uint64_t *ref)
{
	u_int i;

	if (cc->pending) {
		for (i = 0; i < cc->nclients; i++) {
			if (iofb_cc_has(live, nlive, cc->clients[i]))
				return (false);	/* still waiting on someone */
		}
		/* Everyone it went to is gone: nobody will answer. */
		cc->pending = false;
		cc->acked = cc->sent;
	}
	if (cc->count == cc->acked)
		return (false);
	if (nlive == 0) {
		cc->acked = cc->count;	/* nobody to tell or wait for */
		return (false);
	}
	cc->pending = true;
	cc->sent = cc->count;
	cc->nclients = MIN(nlive, IOFB_CC_CLIENTS);
	memcpy(cc->clients, live, cc->nclients * sizeof(cc->clients[0]));
	*ref = cc->sent;
	return (true);
}

/* A client's acknowledgement of `ref'. Pure, as iofb_cc_step(). */
static int
iofb_cc_ack(struct iofb_cc *cc, uint64_t client, uint64_t ref)
{
	if (!cc->pending || ref != cc->sent)
		return (EINVAL);
	if (!iofb_cc_has(cc->clients, cc->nclients, client))
		return (EPERM);
	cc->pending = false;
	cc->acked = cc->sent;
	return (0);
}

/*
 * The counter's task: send the next kIOMessageServiceIsSuspended if one is
 * due. taskqueue_thread, sleepable, no lock held; the entry outlives it
 * (removal drains the task before freeing).
 */
static void
iofb_cc_task(void *arg, int pending __unused)
{
	struct iofb *fe = arg;
	struct ioreg_interest_client cl[IOFB_CC_CLIENTS];
	uint64_t live[IOFB_CC_CLIENTS], ref;
	u_int i, n;
	bool send;

	n = ioreg_interest_clients(fe->id, IOREG_INTEREST_GENERAL, cl,
	    nitems(cl));
	n = MIN(n, nitems(cl));
	for (i = 0; i < n; i++)
		live[i] = cl[i].client;
	mtx_lock(&fe->cc_mtx);
	send = iofb_cc_step(&fe->cc, live, n, &ref);
	mtx_unlock(&fe->cc_mtx);
	if (send)
		ioreg_message_entry(fe->id, IOKIT_FB_MSG_IS_SUSPENDED, 1, ref,
		    fe->devnode[0] != '\0' ? fe->devnode : NULL);
}

/* IOREGIOCACK on an IOFramebuffer. `arg' is its registry id. */
static int
iofb_ack_handler(void *arg, uint64_t client, uint64_t ref)
{
	struct iofb *fe;
	int error;

	sx_slock(&iokit_graphics_lock);
	fe = iokit_fb_find_id_locked((uint64_t)(uintptr_t)arg);
	if (fe == NULL) {
		sx_sunlock(&iokit_graphics_lock);
		return (ENOENT);
	}
	mtx_lock(&fe->cc_mtx);
	error = iofb_cc_ack(&fe->cc, client, ref);
	mtx_unlock(&fe->cc_mtx);
	if (error == 0)		/* a follow-up, if changes came meanwhile */
		taskqueue_enqueue(taskqueue_thread, &fe->cc_task);
	sx_sunlock(&iokit_graphics_lock);
	return (error);
}

/* --------------------------------------------------- properties ---- */

/*
 * IODisplayEDID from get_edid: ask for the size, then the bytes. An EDID
 * larger than the cap, or one that changed size in between, is left out.
 */
static void
iofb_serialize_edid(struct iofb *fe, nvlist_t *bag)
{
	size_t len, got;
	void *buf;

	if (fe->ops->get_edid == NULL)
		return;
	len = 0;
	if (fe->ops->get_edid(fe->sc, NULL, &len) != 0 || len == 0 ||
	    len > IOKIT_DISP_EDID_MAX)
		return;
	buf = malloc(len, M_IOKITFB, M_WAITOK);
	got = len;
	if (fe->ops->get_edid(fe->sc, buf, &got) == 0 && got == len)
		nvlist_add_binary(bag, "IODisplayEDID", buf, len);
	free(buf, M_IOKITFB);
}

/*
 * The IOFramebuffer's computed keys, made on every read: the counter, and
 * for an ops driver what its getters say. Apple's IOFBMemorySize is the
 * aperture's length; the physical base stays in the kernel.
 */
static void
iofb_serialize(void *arg, nvlist_t *bag)
{
	struct iofb_pixel_info pi;
	struct iofb_mode mode;
	struct iofb *fe;
	uint64_t base, len;
	u_int count;
	bool connected;

	sx_slock(&iokit_graphics_lock);
	fe = iokit_fb_find_id_locked((uint64_t)(uintptr_t)arg);
	if (fe == NULL) {
		sx_sunlock(&iokit_graphics_lock);
		return;
	}
	mtx_lock(&fe->cc_mtx);
	nvlist_add_number(bag, "org.nextbsd.fb.ConnectChangeCount",
	    fe->cc.count);
	nvlist_add_number(bag, "org.nextbsd.fb.ConnectChangeAcknowledged",
	    fe->cc.acked);
	nvlist_add_bool(bag, "org.nextbsd.fb.ConnectChangePending",
	    fe->cc.pending);
	mtx_unlock(&fe->cc_mtx);

	if (fe->ops != NULL) {
		if (fe->ops->get_pixel_info != NULL &&
		    fe->ops->get_pixel_info(fe->sc, &pi) == 0) {
			nvlist_add_number(bag, "org.nextbsd.fb.Width",
			    pi.width);
			nvlist_add_number(bag, "org.nextbsd.fb.Height",
			    pi.height);
			nvlist_add_number(bag, "org.nextbsd.fb.Depth",
			    pi.bits_per_pixel);
			nvlist_add_number(bag, "org.nextbsd.fb.RowBytes",
			    pi.bytes_per_row);
			nvlist_add_number(bag, "org.nextbsd.fb.Scale", pi.scale);
			if (pi.pixel_format[0] != '\0')
				nvlist_add_string(bag,
				    "org.nextbsd.fb.PixelFormat",
				    pi.pixel_format);
		}
		if (fe->ops->get_current_mode != NULL &&
		    fe->ops->get_current_mode(fe->sc, &mode) == 0)
			nvlist_add_number(bag, "org.nextbsd.fb.CurrentModeID",
			    mode.id);
		if (fe->ops->get_modes != NULL &&
		    fe->ops->get_modes(fe->sc, NULL, 0, &count) == 0)
			nvlist_add_number(bag, "org.nextbsd.fb.ModeCount",
			    count);
		if (fe->ops->get_aperture != NULL &&
		    fe->ops->get_aperture(fe->sc, &base, &len) == 0)
			nvlist_add_number(bag, "IOFBMemorySize", len);
		if (fe->ops->get_connection != NULL &&
		    fe->ops->get_connection(fe->sc, &connected) == 0)
			nvlist_add_bool(bag, "org.nextbsd.fb.Connected",
			    connected);
		iofb_serialize_edid(fe, bag);
	}
	sx_sunlock(&iokit_graphics_lock);
}

/* ------------------------------------------------- registration ---- */

static struct iofb *
iofb_alloc(void)
{
	struct iofb *fe;

	fe = malloc(sizeof(*fe), M_IOKITFB, M_WAITOK | M_ZERO);
	mtx_init(&fe->cc_mtx, "iofb connect", NULL, MTX_DEF);
	TASK_INIT(&fe->cc_task, 0, iofb_cc_task, fe);
	return (fe);
}

static void
iofb_free(struct iofb *fe)
{
	mtx_destroy(&fe->cc_mtx);
	free(fe, M_IOKITFB);
}

/* Hook the published entry up to the family. Lock held exclusive. */
static void
iofb_hook_locked(struct iofb *fe)
{
	sx_assert(&iokit_graphics_lock, SA_XLOCKED);
	(void)ioreg_set_serializer(fe->id, iofb_serialize,
	    (void *)(uintptr_t)fe->id);
	(void)ioreg_set_ack_handler(fe->id, iofb_ack_handler,
	    (void *)(uintptr_t)fe->id);
	LIST_INSERT_HEAD(&iokit_fb_list, fe, link);
}

/*
 * Retire an entry already off the list: drain its task (nothing can queue
 * it once it is off the list), then retire and free it. No lock held.
 */
static void
iofb_teardown(struct iofb *fe)
{
	taskqueue_drain(taskqueue_thread, &fe->cc_task);
	(void)ioreg_retire_virtual(fe->id);
	iofb_free(fe);
}

struct iofb *
iofb_register(device_t parent, const char *name, const struct iofb_ops *ops,
    void *sc, nvlist_t *props)
{
	struct iofb *fe;

	if (name == NULL || name[0] == '\0' || ops == NULL) {
		if (props != NULL)
			nvlist_destroy(props);
		return (NULL);
	}
	fe = iofb_alloc();
	fe->dev = parent;
	fe->index = -1;
	fe->ops = ops;
	fe->sc = sc;
	sx_xlock(&iokit_graphics_lock);
	/* The registry takes ownership of props, even on failure. */
	fe->id = ioreg_publish_virtual(parent, name, IOKIT_FB_CLASS, props);
	if (fe->id == 0) {
		sx_xunlock(&iokit_graphics_lock);
		iofb_free(fe);
		return (NULL);
	}
	iofb_hook_locked(fe);
	sx_xunlock(&iokit_graphics_lock);
	return (fe);
}

void
iofb_unregister(struct iofb *fe)
{
	if (fe == NULL)
		return;
	sx_xlock(&iokit_graphics_lock);
	LIST_REMOVE(fe, link);
	if (iokit_bootfb == fe)
		iokit_bootfb = NULL;
	sx_xunlock(&iokit_graphics_lock);
	iofb_teardown(fe);
}

void
iofb_connect_change(struct iofb *fe)
{
	if (fe == NULL)
		return;
	mtx_lock(&fe->cc_mtx);
	fe->cc.count++;
	mtx_unlock(&fe->cc_mtx);
	taskqueue_enqueue(taskqueue_thread, &fe->cc_task);
}

uint64_t
iofb_registry_id(struct iofb *fe)
{
	return (fe != NULL ? fe->id : 0);
}

int
iofb_set_mode(struct iofb *fe, uint32_t mode_id)
{
	int error;

	sx_slock(&iokit_graphics_lock);
	error = (fe->ops == NULL || fe->ops->set_mode == NULL) ? EOPNOTSUPP :
	    fe->ops->set_mode(fe->sc, mode_id);
	sx_sunlock(&iokit_graphics_lock);
	return (error);
}

int
iofb_set_power(struct iofb *fe, int state)
{
	int error;

	if (state < IOFB_POWER_OFF || state > IOFB_POWER_ON)
		return (EINVAL);
	sx_slock(&iokit_graphics_lock);
	error = (fe->ops == NULL || fe->ops->set_power == NULL) ? EOPNOTSUPP :
	    fe->ops->set_power(fe->sc, state);
	sx_sunlock(&iokit_graphics_lock);
	return (error);
}

/* ------------------------------------------------------ DRM devices ---- */

static void
iokit_fb_registered(void *arg __unused, device_t dev, int index,
    const char *name, const char *driver)
{
	struct iofb *fe;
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

	fe = iofb_alloc();
	fe->drm = true;
	fe->dev = dev;
	fe->index = index;
	strlcpy(fe->devnode, bsdname, sizeof(fe->devnode));

	sx_xlock(&iokit_graphics_lock);
	if (iokit_fb_find_locked(dev, index) != NULL) {
		sx_xunlock(&iokit_graphics_lock);
		nvlist_destroy(props);
		iofb_free(fe);
		return;
	}
	/* The registry takes ownership of props, even on failure. */
	fe->id = ioreg_publish_virtual(dev, name, IOKIT_FB_CLASS, props);
	if (fe->id == 0) {
		sx_xunlock(&iokit_graphics_lock);
		iofb_free(fe);
		return;
	}
	iofb_hook_locked(fe);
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
	struct iofb *fe;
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
	iofb_teardown(fe);
}

/* The device's IOFramebuffer, or NULL. */
static struct iofb *
iokit_fb_find_dev_locked(device_t dev)
{
	struct iofb *fe;

	LIST_FOREACH(fe, &iokit_fb_list, link) {
		if (fe->drm && fe->dev == dev)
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
	struct iofb *fe;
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
 * A connection change (arg1, the property id, 0) also bumps each entry's
 * connect counter, whose task sends kIOMessageServiceIsSuspended.
 */
void
iokit_graphics_message(device_t dev, uint32_t message, uint64_t arg0,
    uint64_t arg1, const char *devnode)
{
	struct iofb *fe;
	uint64_t ids[4];
	int i, n;

	if (dev == NULL)
		return;
	n = 0;
	sx_slock(&iokit_graphics_lock);
	LIST_FOREACH(fe, &iokit_fb_list, link) {
		if (!fe->drm || fe->dev != dev)
			continue;
		if (n < (int)nitems(ids))
			ids[n++] = fe->id;
		if (message == IOKIT_FB_MSG_PROPERTY_CHANGE && arg1 == 0) {
			mtx_lock(&fe->cc_mtx);
			fe->cc.count++;
			mtx_unlock(&fe->cc_mtx);
			taskqueue_enqueue(taskqueue_thread, &fe->cc_task);
		}
	}
	sx_sunlock(&iokit_graphics_lock);
	for (i = 0; i < n; i++)
		ioreg_message_entry(ids[i], message, arg0, arg1, devnode);
}

/* ------------------------------------------------- drm.ko's bridge ---- */

/*
 * The contract with drm.ko (graphics drm-kmod patch 0022,
 * drivers/gpu/drm/drm_iofb_freebsd.c); keep the two identical. drm.ko
 * invokes these by name, so it loads on a kernel without them and its
 * handle then stays NULL.
 *
 *   iofb_bridge_register(dev, name, driver, card, crtc, ops, sc, &handle)
 *     dev      the GPU's newbus device (NULL: under IOResources)
 *     name     the entry's name, "bochs-drmfb@0"
 *     driver   the DRM driver's name
 *     card     N in /dev/dri/cardN
 *     crtc     the CRTC's index
 *     ops, sc  drm.ko's struct iofb_ops and its argument; they must stay
 *              valid until iofb_bridge_unregister returns
 *     handle   in: NULL; out: the entry, or NULL if it couldn't be made
 *   iofb_bridge_unregister(handle)
 *     retires the entry; no op is called once it returns
 *   iofb_bridge_connect_change(handle)
 *     the hotplug hook: counts one connect change
 *
 * Register and unregister sleep, and take this file's sx lock exclusive,
 * which the getters run under: call them with no DRM lock held that a
 * getter could need. Connect change takes only a mutex.
 */
typedef void (*iofb_bridge_register_fn)(void *, device_t, const char *,
    const char *, int, int, const struct iofb_ops *, void *, void **);
typedef void (*iofb_bridge_unregister_fn)(void *, void *);
typedef void (*iofb_bridge_connect_change_fn)(void *, void *);
EVENTHANDLER_DECLARE(iofb_bridge_register, iofb_bridge_register_fn);
EVENTHANDLER_DECLARE(iofb_bridge_unregister, iofb_bridge_unregister_fn);
EVENTHANDLER_DECLARE(iofb_bridge_connect_change,
    iofb_bridge_connect_change_fn);

static eventhandler_tag iofb_bridge_reg_tag;
static eventhandler_tag iofb_bridge_unreg_tag;
static eventhandler_tag iofb_bridge_cc_tag;

static void
iofb_bridge_register(void *arg __unused, device_t dev, const char *name,
    const char *driver, int card, int crtc, const struct iofb_ops *ops,
    void *sc, void **handle)
{
	nvlist_t *props;

	if (handle == NULL || *handle != NULL || name == NULL || ops == NULL)
		return;
	props = nvlist_create(0);
	if (driver != NULL && driver[0] != '\0')
		nvlist_add_string(props, "org.nextbsd.drm.Driver", driver);
	if (card >= 0)
		nvlist_add_number(props, "org.nextbsd.drm.Card",
		    (uint64_t)card);
	if (crtc >= 0)
		nvlist_add_number(props, "org.nextbsd.drm.CRTC",
		    (uint64_t)crtc);
	*handle = iofb_register(dev, name, ops, sc, props);
}

static void
iofb_bridge_unregister(void *arg __unused, void *handle)
{
	iofb_unregister(handle);
}

static void
iofb_bridge_connect_change(void *arg __unused, void *handle)
{
	iofb_connect_change(handle);
}

/* ------------------------------------------------ boot framebuffer ---- */

/*
 * IOBootFramebuffer's ops: the platform expert's console record, read
 * each time, so the entry follows the console wherever a GPU driver moves
 * it. One mode, the one the booter set; it can't be changed.
 */
#define	IOKIT_BOOTFB_MODE_ID	1
/* kDisplayModeValidFlag | kDisplayModeSafeFlag | kDisplayModeDefaultFlag */
#define	IOKIT_BOOTFB_MODE_FLAGS	0x00000007

/*
 * The console record, if it describes a framebuffer. Its base may be 0:
 * a GPU driver's shadow-buffered fbdev (bochs, virtio_gpu) has no
 * physical scanout address, and the record keeps the geometry.
 */
static int
iokit_bootfb_video(PE_Video *v)
{
	if (PE_current_console(v) != 0 || v->v_width == 0 ||
	    v->v_height == 0 || v->v_rowBytes == 0 || v->v_depth == 0)
		return (ENXIO);
	return (0);
}

static int
iokit_bootfb_current_mode(void *sc __unused, struct iofb_mode *mode)
{
	PE_Video v;
	int error;

	if ((error = iokit_bootfb_video(&v)) != 0)
		return (error);
	bzero(mode, sizeof(*mode));
	mode->id = IOKIT_BOOTFB_MODE_ID;
	mode->width = v.v_width;
	mode->height = v.v_height;
	mode->flags = IOKIT_BOOTFB_MODE_FLAGS;
	return (0);
}

static int
iokit_bootfb_pixel_info(void *sc __unused, struct iofb_pixel_info *pi)
{
	PE_Video v;
	int error;

	if ((error = iokit_bootfb_video(&v)) != 0)
		return (error);
	bzero(pi, sizeof(*pi));
	pi->bytes_per_row = v.v_rowBytes;
	pi->bits_per_pixel = v.v_depth;
	pi->width = v.v_width;
	pi->height = v.v_height;
	pi->scale = v.v_scale;
	if (v.v_pixelFormat[0] != '\0')
		strlcpy(pi->pixel_format, v.v_pixelFormat,
		    sizeof(pi->pixel_format));
	else if (v.v_depth == 32)	/* IO32BitDirectPixels */
		strlcpy(pi->pixel_format, "--------RRRRRRRRGGGGGGGGBBBBBBBB",
		    sizeof(pi->pixel_format));
	else if (v.v_depth == 16)	/* IO16BitDirectPixels */
		strlcpy(pi->pixel_format, "-RRRRRGGGGGBBBBB",
		    sizeof(pi->pixel_format));
	return (0);
}

static int
iokit_bootfb_aperture(void *sc __unused, uint64_t *base, uint64_t *len)
{
	PE_Video v;
	int error;

	if ((error = iokit_bootfb_video(&v)) != 0)
		return (error);
	if (v.v_baseAddr == 0)
		return (ENXIO);
	*base = v.v_baseAddr;
	*len = v.v_length != 0 ? v.v_length :
	    (uint64_t)v.v_rowBytes * v.v_height;
	return (0);
}

static int
iokit_bootfb_modes(void *sc, struct iofb_mode *modes, u_int max,
    u_int *count)
{
	struct iofb_mode mode;
	int error;

	if ((error = iokit_bootfb_current_mode(sc, &mode)) != 0)
		return (error);
	if (max > 0)
		modes[0] = mode;
	*count = 1;
	return (0);
}

/* The firmware drew on it, so a display is there. */
static int
iokit_bootfb_connection(void *sc __unused, bool *connected)
{
	*connected = true;
	return (0);
}

static int
iokit_bootfb_set_mode(void *sc __unused, uint32_t mode_id)
{
	return (mode_id == IOKIT_BOOTFB_MODE_ID ? 0 : EINVAL);
}

static const struct iofb_ops iokit_bootfb_ops = {
	.get_current_mode = iokit_bootfb_current_mode,
	.get_pixel_info = iokit_bootfb_pixel_info,
	.get_aperture = iokit_bootfb_aperture,
	.get_modes = iokit_bootfb_modes,
	.get_connection = iokit_bootfb_connection,
	.set_mode = iokit_bootfb_set_mode,
	/* No EDID (the booter read none it hands on), no power control. */
};

/*
 * mountroot: every in-kernel driver has attached, so a framebuffer found
 * only at attach (bcm2835 on a loader-less Pi, virtio_gpu) is in
 * PE_state.video by now, and kextd has loaded nothing yet.
 */
static void
iokit_bootfb_publish(void *arg __unused)
{
	struct iofb *fe;
	nvlist_t *props;
	PE_Video v;

	if (iokit_bootfb_video(&v) != 0)
		return;
	sx_slock(&iokit_graphics_lock);
	fe = iokit_bootfb;
	sx_sunlock(&iokit_graphics_lock);
	if (fe != NULL)			/* reroot */
		return;

	props = nvlist_create(0);
	nvlist_add_bool(props, "AAPL,boot-display", true);
	nvlist_add_bool(props, "org.nextbsd.fb.Boot", true);
	nvlist_add_number(props, "org.nextbsd.fb.BootDisplay",
	    (uint64_t)PE_boot_display());
	fe = iofb_register(NULL, IOKIT_BOOTFB_NAME, &iokit_bootfb_ops, NULL,
	    props);
	sx_xlock(&iokit_graphics_lock);
	iokit_bootfb = fe;
	sx_xunlock(&iokit_graphics_lock);
}

/* ------------------------------------------------------- sysctls ---- */

static SYSCTL_NODE(_hw_iokit, OID_AUTO, framebuffer,
    CTLFLAG_RD | CTLFLAG_MPSAFE, 0, "IOFramebuffer family (#1066)");

static int
iokit_sysctl_bootfb(SYSCTL_HANDLER_ARGS)
{
	uint64_t id;

	sx_slock(&iokit_graphics_lock);
	id = iofb_registry_id(iokit_bootfb);
	sx_sunlock(&iokit_graphics_lock);
	return (sysctl_handle_64(oidp, &id, 0, req));
}
SYSCTL_PROC(_hw_iokit_framebuffer, OID_AUTO, boot,
    CTLTYPE_U64 | CTLFLAG_RD | CTLFLAG_MPSAFE, NULL, 0, iokit_sysctl_bootfb,
    "QU", "Registry id of IOBootFramebuffer, 0 if there is none");

/*
 * Test affordance, like IOREGIOCTESTEVENT: writing an IOFramebuffer's
 * registry id counts one connect change on it, exactly as the hotplug
 * path does, so a userland test can follow the kIOMessageServiceIsSuspended
 * and IOREGIOCACK round trip on a machine whose display never changes.
 * Root only.
 */
static int
iokit_sysctl_test_cc(SYSCTL_HANDLER_ARGS)
{
	struct iofb *fe;
	uint64_t id;
	int error;

	id = 0;
	error = sysctl_handle_64(oidp, &id, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	sx_slock(&iokit_graphics_lock);
	fe = iokit_fb_find_id_locked(id);
	if (fe != NULL) {
		mtx_lock(&fe->cc_mtx);
		fe->cc.count++;
		mtx_unlock(&fe->cc_mtx);
		taskqueue_enqueue(taskqueue_thread, &fe->cc_task);
	}
	sx_sunlock(&iokit_graphics_lock);
	return (fe != NULL ? 0 : ENOENT);
}
SYSCTL_PROC(_hw_iokit_framebuffer, OID_AUTO, test_connect_change,
    CTLTYPE_U64 | CTLFLAG_RW | CTLFLAG_MPSAFE, NULL, 0, iokit_sysctl_test_cc,
    "QU", "Write an IOFramebuffer's registry id to count a connect change "
    "on it (test)");

/*
 * Self-test. The counter is driven directly with made-up client handles;
 * the registration with a test framebuffer, IOFramebufferSelfTest under
 * IOResources, retired again before it returns. 0 on success, else the
 * number of the step that failed.
 */
struct iofb_selftest_sc {
	int	power;
	uint32_t mode;
};

static int
iofb_selftest_pixel_info(void *sc __unused, struct iofb_pixel_info *pi)
{
	bzero(pi, sizeof(*pi));
	pi->width = 640;
	pi->height = 480;
	pi->bits_per_pixel = 32;
	pi->bytes_per_row = 640 * 4;
	return (0);
}

static int
iofb_selftest_aperture(void *sc __unused, uint64_t *base, uint64_t *len)
{
	*base = 0;
	*len = 640 * 4 * 480;
	return (0);
}

static int
iofb_selftest_set_mode(void *sc, uint32_t mode_id)
{
	((struct iofb_selftest_sc *)sc)->mode = mode_id;
	return (0);
}

static int
iofb_selftest_set_power(void *sc, int state)
{
	((struct iofb_selftest_sc *)sc)->power = state;
	return (0);
}

static const struct iofb_ops iofb_selftest_ops = {
	.get_pixel_info = iofb_selftest_pixel_info,
	.get_aperture = iofb_selftest_aperture,
	.set_mode = iofb_selftest_set_mode,
	.set_power = iofb_selftest_set_power,
};

static int
iofb_selftest_counter(void)
{
	struct iofb_cc cc;
	uint64_t a[1] = { 7 }, b[1] = { 8 }, ref;

	bzero(&cc, sizeof(cc));
	ref = 0;
	if (iofb_cc_step(&cc, a, 1, &ref))
		return (1);		/* no change, nothing to send */
	cc.count += 3;			/* three changes in a row */
	if (!iofb_cc_step(&cc, a, 1, &ref) || ref != 3 || !cc.pending)
		return (2);		/* one message, carrying 3 */
	cc.count += 2;			/* two more while it's outstanding */
	if (iofb_cc_step(&cc, a, 1, &ref))
		return (3);		/* still one outstanding */
	if (iofb_cc_ack(&cc, 9, 3) != EPERM)
		return (4);		/* not a client it went to */
	if (iofb_cc_ack(&cc, 7, 2) != EINVAL)
		return (5);		/* not the outstanding reference */
	if (iofb_cc_ack(&cc, 7, 3) != 0 || cc.pending || cc.acked != 3)
		return (6);
	if (!iofb_cc_step(&cc, a, 1, &ref) || ref != 5)
		return (7);		/* the flaps collapse into one */
	if (iofb_cc_ack(&cc, 7, 5) != 0 || iofb_cc_step(&cc, a, 1, &ref))
		return (8);		/* and then nothing */
	if (iofb_cc_ack(&cc, 7, 5) != EINVAL)
		return (9);		/* nothing outstanding */
	cc.count++;			/* no client: taken as seen */
	if (iofb_cc_step(&cc, a, 0, &ref) || cc.pending || cc.acked != 6)
		return (10);
	cc.count++;
	if (!iofb_cc_step(&cc, a, 1, &ref) || ref != 7)
		return (11);
	/* Client 7 dies; 8 is new: stop waiting for 7. */
	if (iofb_cc_step(&cc, b, 1, &ref) || cc.pending || cc.acked != 7)
		return (12);
	cc.count++;
	if (!iofb_cc_step(&cc, b, 1, &ref) || ref != 8)
		return (13);
	return (0);
}

static int
iofb_selftest_register(void)
{
	struct iofb_selftest_sc sc = { -1, 0 };
	struct iofb *fe;
	nvlist_t *bag;
	uint64_t id;
	int rv;

	fe = iofb_register(NULL, "IOFramebufferSelfTest", &iofb_selftest_ops,
	    &sc, NULL);
	if (fe == NULL || (id = iofb_registry_id(fe)) == 0)
		return (20);
	rv = 0;
	iofb_connect_change(fe);
	iofb_connect_change(fe);
	iofb_connect_change(fe);
	taskqueue_drain(taskqueue_thread, &fe->cc_task);
	mtx_lock(&fe->cc_mtx);
	/*
	 * Three changes, one count. With nobody watching (CI) all three are
	 * taken as seen; a client that matched it meanwhile holds one
	 * message outstanding instead.
	 */
	if (fe->cc.count != 3 || (fe->cc.acked != 3 && !fe->cc.pending))
		rv = 21;
	mtx_unlock(&fe->cc_mtx);
	if (rv == 0 && iofb_ack_handler((void *)(uintptr_t)id, 1, 2) !=
	    EINVAL)
		rv = 22;		/* never the outstanding reference */
	if (rv == 0) {
		bag = nvlist_create(0);
		iofb_serialize((void *)(uintptr_t)id, bag);
		if (!nvlist_exists_number(bag, "org.nextbsd.fb.Width") ||
		    nvlist_get_number(bag, "org.nextbsd.fb.Width") != 640 ||
		    !nvlist_exists_number(bag, "IOFBMemorySize") ||
		    nvlist_get_number(bag, "IOFBMemorySize") != 640 * 4 * 480 ||
		    !nvlist_exists_number(bag,
		    "org.nextbsd.fb.ConnectChangeCount") ||
		    nvlist_get_number(bag,
		    "org.nextbsd.fb.ConnectChangeCount") != 3 ||
		    nvlist_exists(bag, "org.nextbsd.fb.ModeCount"))
			rv = 23;
		nvlist_destroy(bag);
	}
	if (rv == 0 && (iofb_set_mode(fe, 2) != 0 || sc.mode != 2))
		rv = 24;
	if (rv == 0 && (iofb_set_power(fe, 5) != EINVAL ||
	    iofb_set_power(fe, IOFB_POWER_ON) != 0 || sc.power != IOFB_POWER_ON))
		rv = 25;
	iofb_unregister(fe);
	if (rv == 0) {
		sx_slock(&iokit_graphics_lock);
		if (iokit_fb_find_id_locked(id) != NULL)
			rv = 26;
		sx_sunlock(&iokit_graphics_lock);
	}
	return (rv);
}

/* A fake EDID: the base block header and 120 bytes of anything. */
static int
iofb_selftest_edid(void *sc __unused, void *buf, size_t *len)
{
	static const uint8_t hdr[8] = { 0, 0xff, 0xff, 0xff, 0xff, 0xff,
	    0xff, 0 };
	size_t want = 128, n;

	if (buf != NULL) {
		n = MIN(*len, want);
		memset(buf, 0x5a, n);
		memcpy(buf, hdr, MIN(n, sizeof(hdr)));
	}
	*len = want;
	return (0);
}

static const struct iofb_ops iofb_selftest_bridge_ops = {
	.get_pixel_info = iofb_selftest_pixel_info,
	.get_edid = iofb_selftest_edid,
};

/*
 * drm.ko's path: register, count a change and retire through the
 * eventhandlers, by name, as drm.ko does.
 */
static int
iofb_selftest_bridge(void)
{
	struct iofb_selftest_sc sc = { -1, 0 };
	struct iofb *fe;
	void *handle;
	nvlist_t *bag;
	const void *edid;
	size_t len;
	uint64_t id;
	int rv;

	handle = NULL;
	EVENTHANDLER_INVOKE(iofb_bridge_register, NULL,
	    "IOFramebufferBridgeSelfTest", "selftest", 9, 3,
	    &iofb_selftest_bridge_ops, &sc, &handle);
	fe = handle;
	if (fe == NULL || (id = iofb_registry_id(fe)) == 0)
		return (30);
	rv = 0;
	EVENTHANDLER_INVOKE(iofb_bridge_connect_change, handle);
	taskqueue_drain(taskqueue_thread, &fe->cc_task);
	bag = nvlist_create(0);
	iofb_serialize((void *)(uintptr_t)id, bag);
	if (!nvlist_exists_number(bag, "org.nextbsd.fb.ConnectChangeCount") ||
	    nvlist_get_number(bag, "org.nextbsd.fb.ConnectChangeCount") != 1)
		rv = 31;
	else if (!nvlist_exists_binary(bag, "IODisplayEDID"))
		rv = 32;
	else {
		edid = nvlist_get_binary(bag, "IODisplayEDID", &len);
		if (len != 128 || ((const uint8_t *)edid)[1] != 0xff ||
		    ((const uint8_t *)edid)[127] != 0x5a)
			rv = 33;
	}
	nvlist_destroy(bag);
	EVENTHANDLER_INVOKE(iofb_bridge_unregister, handle);
	if (rv == 0) {
		sx_slock(&iokit_graphics_lock);
		if (iokit_fb_find_id_locked(id) != NULL)
			rv = 34;
		sx_sunlock(&iokit_graphics_lock);
	}
	return (rv);
}

static int iofb_selftest_result = -1;	/* -1: never run */

static int
iokit_sysctl_selftest(SYSCTL_HANDLER_ARGS)
{
	int error, val;

	val = iofb_selftest_result;
	error = sysctl_handle_int(oidp, &val, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (val != 1)
		return (EINVAL);
	val = iofb_selftest_counter();
	if (val == 0)
		val = iofb_selftest_register();
	if (val == 0)
		val = iofb_selftest_bridge();
	iofb_selftest_result = val;
	return (0);
}
SYSCTL_PROC(_hw_iokit_framebuffer, OID_AUTO, selftest,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE, NULL, 0,
    iokit_sysctl_selftest, "I",
    "Write 1 to run the IOFramebuffer self-test; 0 passed, -1 not run, "
    "else the failing step");

/*
 * The kernel is up before any GPU kext loads, so there is nothing to catch
 * up on: every drm_dev_register() comes after this subscription.
 */
static void
iokit_graphics_init(void *arg __unused)
{
	iokit_bootfb_tag = EVENTHANDLER_REGISTER(mountroot,
	    iokit_bootfb_publish, NULL, EVENTHANDLER_PRI_ANY);
	iokit_fb_reg_tag = EVENTHANDLER_REGISTER(drm_kms_registered,
	    iokit_fb_registered, NULL, EVENTHANDLER_PRI_ANY);
	iokit_fb_unreg_tag = EVENTHANDLER_REGISTER(drm_kms_unregistered,
	    iokit_fb_unregistered, NULL, EVENTHANDLER_PRI_ANY);
	TASK_INIT(&iokit_disp_task, 0, iokit_disp_deliver, NULL);
	iokit_disp_tag = EVENTHANDLER_REGISTER(drm_connector_probed,
	    iokit_disp_probed, NULL, EVENTHANDLER_PRI_ANY);
	iofb_bridge_reg_tag = EVENTHANDLER_REGISTER(iofb_bridge_register,
	    iofb_bridge_register, NULL, EVENTHANDLER_PRI_ANY);
	iofb_bridge_unreg_tag = EVENTHANDLER_REGISTER(iofb_bridge_unregister,
	    iofb_bridge_unregister, NULL, EVENTHANDLER_PRI_ANY);
	iofb_bridge_cc_tag = EVENTHANDLER_REGISTER(iofb_bridge_connect_change,
	    iofb_bridge_connect_change, NULL, EVENTHANDLER_PRI_ANY);
}
SYSINIT(iokit_graphics, SI_SUB_DRIVERS, SI_ORDER_ANY, iokit_graphics_init,
    NULL);
