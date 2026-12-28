/*
 * NextBSD in-kernel IORegistry (K1, nextbsd#214).
 *
 * A read-only, on-demand in-kernel view of the live newbus device_t tree,
 * presented as IOKit-style nodes + property bags and queryable from userland
 * via ioctl on /dev/ioregistry. This is the kernel-served replacement for
 * hwregd's tree: hwregd is merely a userland cache of hw.bus sysctls plus
 * /dev/devctl events, whereas this walks the real device_t tree directly.
 *
 * PR1 (#214) is kernel-only and read-only: it builds no shadow tree, it walks
 * the live newbus topology on demand. A stable uint64 registry id is minted per
 * device_t (and lingers, marked detached, after the device goes away) so a
 * userland iterator never dangles. A lingering id still reads back as the
 * device it was (name, class, driver, path, PCI ids; snapshotted at detach,
 * #334) until it ages out, after which it returns ENOENT. The libIOKit migration (later PR) consumes
 * this ABI; keep these structs frozen once shipped.
 *
 * See pkgdemon.github.io/nextbsd-inkernel-iokit-feasibility.html.
 */
#ifndef _SYS_IOREGISTRY_H_
#define _SYS_IOREGISTRY_H_

#include <sys/types.h>
#include <sys/ioccom.h>

#define	IOREG_NAME_MAX		32	/* device name / class / driver field */
#define	IOREG_PATH_MAX		256	/* full newbus path, incl. NUL */

/*
 * Flat, fixed-size device match criteria (nextbsd#218). Replaces the former
 * packed-nvlist criteria bag that IOREGIOCLOOKUP / IOREGIOCWATCH carried: the
 * userland packer (libxpc's nvlist) and the kernel reader (base libnv) use
 * incompatible wire formats, so a packed bag round-tripped through the ioctl
 * never unpacked. A flat struct has NO serialization, so there is nothing to
 * mismatch — both sides simply read the same fixed fields.
 *
 * Match semantics: a field that is the empty string (for the char[] fields) or
 * zero (for the numeric fields) is a WILDCARD and does not constrain the match;
 * any non-empty / non-zero field MUST equal the candidate node's corresponding
 * value (strcmp for strings, == for numerics). All set fields are AND-ed; an
 * all-zero criteria therefore matches every node. Self-contained / fixed-size,
 * so the ABI is identical for 32- and 64-bit userland.
 */
struct ioreg_criteria {
	char		name[IOREG_NAME_MAX];	/* device_get_name(); "" = any */
	char		classname[IOREG_NAME_MAX]; /* devclass name; "" = any */
	char		driver[IOREG_NAME_MAX];	/* bound driver name; "" = any */
	uint32_t	pci_vendor;		/* PCI vendor id; 0 = any */
	uint32_t	pci_device;		/* PCI device id; 0 = any */
	uint32_t	pci_subvendor;		/* PCI subsystem vendor; 0 = any */
	uint32_t	pci_class;		/* PCI base class (low 8 bits); 0 = any */
	uint32_t	match_flags;		/* reserved; 0 (zero-as-wildcard) */
};

/*
 * Node lifecycle state (ioreg_node.state). Distinct from the newbus
 * device_state_t: this is the registry id's own liveness, so a userland
 * iterator can tell a live node from one that detached but has not yet aged
 * out (linger-until-unreferenced, mirroring hwregd). A DETACHED node carries
 * the snapshot taken at departure, with devstate DS_NOTPRESENT.
 */
#define	IOREG_STATE_LIVE	0	/* device_t currently present */
#define	IOREG_STATE_DETACHED	1	/* device gone; id lingering */

/*
 * One registry node. Fixed-size and self-contained so the ABI is identical for
 * 32- and 64-bit userland. `id` is the stable registry id (never reused while
 * lingering); `parent_id` is 0 for the root. The pci_* fields are 0 unless the
 * node is a PCI nub (its parent bus is "pci"); pci_class holds the 8-bit PCI
 * base class in its low bits.
 */
struct ioreg_node {
	uint64_t	id;			/* stable registry id; 0 = invalid */
	uint64_t	parent_id;		/* parent's id, 0 if root */
	int32_t		state;			/* IOREG_STATE_* */
	int32_t		devstate;		/* newbus device_state_t (DS_*) */
	char		name[IOREG_NAME_MAX];	/* device_get_name() */
	char		classname[IOREG_NAME_MAX]; /* devclass name */
	char		driver[IOREG_NAME_MAX];	/* bound driver name, "" if none */
	char		path[IOREG_PATH_MAX];	/* nameunit path from root */
	uint32_t	pci_vendor;		/* PCI vendor id, 0 if n/a */
	uint32_t	pci_device;		/* PCI device id, 0 if n/a */
	uint32_t	pci_subvendor;		/* PCI subsystem vendor, 0 if n/a */
	uint32_t	pci_class;		/* PCI base class (low 8 bits) */
};

/*
 * Enumerate a node's immediate children. Userland sets `id` (the parent) and
 * `max` (capacity of the `children` array, a user ptr to uint64_t[max]); the
 * kernel writes up to `max` child ids and sets `count` to the number of
 * children that exist. If count > max the array was truncated — userland should
 * grow the buffer and retry. `children` is a uint64_t for 32/64 ABI parity.
 */
struct ioreg_children {
	uint64_t	id;		/* in: parent node id */
	uint32_t	max;		/* in: capacity of children[] */
	uint32_t	count;		/* out: number of children that exist */
	uint64_t	children;	/* in: user ptr to uint64_t[max] */
};

/*
 * Fetch a node's property bag as a packed nvlist(9). Userland sets `id` and
 * `len` (capacity of `buf`, a user ptr); the kernel packs the bag, writes it
 * (up to `len` bytes) to buf, and sets `len` to the full packed size. If the
 * returned len > the input len the buffer was too small — userland grows it and
 * retries. A NULL buf (len ignored) just sizes the bag. The bag carries the
 * same keys as ioreg_node plus any device_has_property()-visible scalars.
 */
struct ioreg_props {
	uint64_t	id;		/* in: node id */
	uint32_t	len;		/* in: buf capacity; out: full packed size */
	uint32_t	_pad;
	uint64_t	buf;		/* in: user ptr to packed nvlist bytes */
};

/*
 * Look up nodes matching a flat criteria struct (e.g. {.name = "pci"} or
 * {.pci_vendor = 0x8086}). Userland fills `criteria` (zero-as-wildcard,
 * AND-matched against each node; see struct ioreg_criteria) and `max` (capacity
 * of the `matches` array, user ptr to uint64_t[max]); the kernel writes up to
 * `max` matching ids and sets `count` to the total number of matches. count >
 * max means truncation. An all-zero criteria matches every live node.
 */
struct ioreg_lookup {
	struct ioreg_criteria criteria;	/* in: flat match criteria */
	uint32_t	max;		/* in: capacity of matches[] */
	uint32_t	count;		/* out: total number of matches */
	uint64_t	matches;	/* in: user ptr to uint64_t[max] */
};

/*
 * Device-event notification (K-PR2, nextbsd#225). A userland client (e.g.
 * DiskArbitration, the IOKitNotify migration) creates a Mach receive right,
 * then registers it here so the kernel pushes a message to that port whenever a
 * device whose newbus identity matches `criteria` arrives or departs. This is
 * the kernel-served replacement for hwregd watching /dev/devctl: the kernel
 * emits the events itself from the device_attach / device_detach eventhandlers.
 *
 * The faithful IOKit shape: the client owns the receive right; the kernel holds
 * a copied send right and sends the on-the-wire event message (struct
 * ioreg_event_msg, defined in <sys/mach/iokit_notify.h> with the wire msgid) on
 * each matching event whose kind is in `event_mask`. The send right is dropped
 * (and the watch retired) when the client's port goes dead.
 */

/* event_mask bits and ioreg_event_msg.kind values (faithful to IOKit's notion
 * of matched/published vs. terminated). A watch with event_mask == 0 receives
 * nothing; the common case is IOREG_EVENT_ARRIVE | IOREG_EVENT_DEPART. */
#define	IOREG_EVENT_ARRIVE	0x00000001	/* device attached (published) */
#define	IOREG_EVENT_DEPART	0x00000002	/* device detached (terminated) */
#define	IOREG_EVENT_MATCHED	0x00000004	/* device bound a driver */

/*
 * IOREGIOCWATCH argument. `criteria` is the same flat AND-match struct used by
 * IOREGIOCLOOKUP (fields name/class/driver/pci_*; zero-as-wildcard, an all-zero
 * criteria means "match every device"). `event_mask` is the OR of the
 * IOREG_EVENT_* kinds to deliver. `notify_port` is the *name*, in the calling
 * task's IPC space, of the receive right whose send right the kernel copies and
 * keeps; the client keeps the receive right and reads ioreg_event_msg from it.
 * Self-contained / fixed-size for 32- and 64-bit ABI parity.
 */
struct ioreg_watch_reg {
	struct ioreg_criteria criteria;	/* in: flat match criteria */
	uint32_t	event_mask;	/* in: OR of IOREG_EVENT_* to deliver */
	uint32_t	notify_port;	/* in: mach_port_name_t (recv right name) */
};

/*
 * IOREGIOCTESTEVENT (PR4/C1.2, nextbsd#225/#218): deterministic test injection
 * of a synthetic device event. The notify channel (IOREGIOCWATCH) normally
 * pushes only on real device_attach / device_detach, which CI cannot easily
 * synthesize without a physical device. This ioctl feeds a caller-supplied
 * fake event {kind, id, name, classname, pci_vendor, pci_device} through the
 * SAME watch match + ioreg_event_msg emission path a real device_attach takes,
 * so any registered watch whose criteria match receives a genuine
 * ioreg_event_msg. It exercises match + Mach send end-to-end with no device.
 *
 * `kind` is exactly ONE IOREG_EVENT_* bit (the event being injected). The
 * string fields are NUL-terminated (the kernel re-bounds them). This mirrors
 * the catalogue's IOCATIOCTESTSEND de-risk ioctl: a test affordance, inert in
 * the build until a userland test fires it. Returns 0 on success, EINVAL for a
 * malformed event, ENOSYS on a kernel built without COMPAT_MACH (no Mach
 * channel). Self-contained / fixed-size for 32- and 64-bit ABI parity.
 */
struct ioreg_test_event {
	uint32_t	kind;			/* in: exactly one IOREG_EVENT_* */
	uint32_t	pci_vendor;		/* in: synthetic PCI vendor, 0 if n/a */
	uint32_t	pci_device;		/* in: synthetic PCI device, 0 if n/a */
	uint32_t	_pad;
	uint64_t	id;			/* in: synthetic registry node id */
	char		name[IOREG_NAME_MAX];	/* in: device name */
	char		classname[IOREG_NAME_MAX]; /* in: devclass name */
};

/*
 * IOREGIOCINTEREST (#338): Darwin's IOServiceAddInterestNotification. Where
 * IOREGIOCWATCH follows entries that match criteria as they come and go, this
 * follows ONE existing entry, `id`: the kernel pushes an ioreg_interest_msg
 * (<sys/mach/iokit_notify.h>, msgid IOKIT_NOTIFY_INTEREST_MSGID) to
 * `notify_port` each time the entry's provider messages its clients, for
 * example kIOMessageServicePropertyChange when a DRM connector is plugged or
 * unplugged on a drmn entry. When the entry departs the watch receives
 * kIOMessageServiceIsTerminated and is dropped. As with IOREGIOCWATCH the
 * kernel keeps a send right, and the watch also ends when the client's
 * receive right dies.
 *
 * `interest` is the interest type. IOREG_INTEREST_GENERAL
 * (kIOGeneralInterest) hears what the entry's provider sends all its
 * clients. IOREG_INTEREST_APP_POWER (kIOAppPowerStateInterest, #243) is what
 * IORegisterForSystemPower registers on the IOPMrootDomain entry: the root
 * domain sends each such client the system sleep/wake messages itself, with
 * that client's acknowledgement id in argument[0] (see <sys/iopmroot.h>).
 * The two are separate watches: a general watch hears no sleep/wake
 * messages and an app power watch no property changes; both hear
 * kIOMessageServiceIsTerminated. Returns 0, EINVAL for a bad port or interest
 * type, ENOENT if `id` is not a live entry, ENOSYS on a kernel built without
 * COMPAT_MACH. Self-contained / fixed-size for 32- and 64-bit ABI parity.
 */
#define	IOREG_INTEREST_GENERAL	1	/* kIOGeneralInterest */
#define	IOREG_INTEREST_APP_POWER 2	/* kIOAppPowerStateInterest */

struct ioreg_interest_reg {
	uint64_t	id;		/* in: registry id of the entry */
	uint32_t	interest;	/* in: IOREG_INTEREST_* */
	uint32_t	notify_port;	/* in: mach_port_name_t (recv right name) */
};

/*
 * IOREGIOCACK (#1066): Darwin's IOServiceAcknowledgeNotification. Some
 * interest messages wait for an answer: an IOFramebuffer's
 * kIOMessageServiceIsSuspended (a display was connected or disconnected)
 * carries a reference in argument[1], and the framebuffer sends no further
 * one until a client acknowledges that reference. `id` is the entry the
 * message came from and `ref` the reference it carried. The caller must
 * hold a live IOREG_INTEREST_GENERAL watch on `id` that its own process
 * registered. Returns 0, ENOENT if `id` is not a live entry, EOPNOTSUPP if
 * the entry takes no acknowledgements, EPERM if the caller has no watch on
 * it, EINVAL if `ref` is not the outstanding one, ENOSYS on a kernel built
 * without COMPAT_MACH. Self-contained / fixed-size for 32- and 64-bit ABI
 * parity.
 */
struct ioreg_ack {
	uint64_t	id;		/* in: registry id of the entry */
	uint64_t	ref;		/* in: the message's reference */
};

#define	IOREGIOCROOT	_IOR('R', 1, uint64_t)		   /* get root node id */
#define	IOREGIOCCHILDREN _IOWR('R', 2, struct ioreg_children) /* enum children */
#define	IOREGIOCNODE	_IOWR('R', 3, struct ioreg_node)   /* node by id (in id) */
#define	IOREGIOCPROPS	_IOWR('R', 4, struct ioreg_props)  /* node property bag */
#define	IOREGIOCLOOKUP	_IOWR('R', 5, struct ioreg_lookup) /* match by criteria */
#define	IOREGIOCWATCH	_IOW('R', 6, struct ioreg_watch_reg) /* register notify */
#define	IOREGIOCTESTEVENT _IOW('R', 7, struct ioreg_test_event) /* inject event */
#define	IOREGIOCINTEREST _IOW('R', 8, struct ioreg_interest_reg) /* interest */
#define	IOREGIOCACK	_IOW('R', 9, struct ioreg_ack)	   /* acknowledge */

#ifdef _KERNEL
/*
 * Virtual registry entries (#333, part of #331). An entry with no newbus
 * device_t behind it — e.g. an evdev input node — published by an in-kernel
 * producer. The registry owns a snapshot of the entry (name, class, path and
 * an optional property bag) and serves it through IOREGIOCCHILDREN,
 * IOREGIOCLOOKUP, IOREGIOCNODE, IOREGIOCPROPS, IOREGIOCWATCH and
 * hw.iokit.registry exactly like a newbus node; userland sees no new ABI.
 *
 * ioreg_publish_virtual() inserts a live entry under `parent` (its newbus
 * node), or under the synthetic "IOResources" node (a child of the root,
 * created on first use, as on Darwin) when `parent` is NULL. `props` is an
 * optional bag of extra keys (strings, numbers, bools and binary data, which
 * libIOKit turns into CFString, CFNumber, CFBoolean and CFData); ownership
 * passes to the registry in every case. The registry's own keys (id, name,
 * class, ...) win over a caller key of the same name. Returns the new entry's
 * stable id, or 0 on bad arguments. ARRIVE+MATCHED go to matching watches,
 * coalesced with an in-flight newbus probe/attach like a device_attach.
 *
 * ioreg_retire_virtual() sends DEPART and marks the entry detached. Its
 * snapshot stays readable (IOREGIOCNODE / IOREGIOCPROPS) while it lingers;
 * the oldest lingering entries (virtual and departed newbus alike) are freed
 * past a fixed cap, after which the id returns ENOENT. Ids are never reused. Returns 0, or ENOENT if `id`
 * is not a live virtual entry.
 *
 * Both may sleep (sx + M_WAITOK); call them from a sleepable context.
 */
struct _device;
struct nvlist;
uint64_t ioreg_publish_virtual(struct _device *parent, const char *name,
	    const char *classname, struct nvlist *props);
/*
 * ioreg_publish_virtual_under() is ioreg_publish_virtual() with a live
 * virtual entry as the parent, given by its registry id: IODisplay under
 * IOFramebuffer (nextbsd/nextbsd#1058). Returns 0, and frees `props`, if
 * `parent_id` is not a live virtual entry. The caller retires the children
 * before their parent; the registry doesn't cascade.
 */
uint64_t ioreg_publish_virtual_under(uint64_t parent_id, const char *name,
	    const char *classname, struct nvlist *props);
int	ioreg_retire_virtual(uint64_t id);

/*
 * Interest messages (#338), IOService::messageClients() on Darwin.
 * ioreg_message_device() sends `message` (a kIOMessage* value, see
 * IOKIT_NOTIFY_MSG_* in <sys/mach/iokit_notify.h>) with its two arguments and
 * an optional devnode to every IOREGIOCINTEREST watch on `dev`'s live newbus
 * entry. `dev` is only compared against the id map, never dereferenced, so a
 * caller that queued the pointer may pass it after the device has gone; it
 * then matches nothing. No-op without COMPAT_MACH or with no interest watch.
 * May sleep (sx + M_WAITOK).
 */
void	ioreg_message_device(struct _device *dev, uint32_t message,
	    uint64_t arg0, uint64_t arg1, const char *devnode);

/*
 * Live property updates (#241), IORegistryEntry::setProperty() on Darwin.
 * ioreg_update_virtual() merges `props` (strings, numbers, bools, binary;
 * other types are dropped) into the bag of the live virtual entry `id`: a key
 * in `props` replaces the entry's earlier value for that key, keys it does not
 * name are kept, and the registry's own keys (id, name, class, ...) still win.
 * The new bag is swapped in whole, so IOREGIOCPROPS never sees a partial
 * update. Ownership of `props` passes to the registry in every case. On
 * success kIOMessageServicePropertyChange (arguments 0, 0) then goes to every
 * IOREGIOCINTEREST watch on the entry. Returns 0, EINVAL for a NULL or errored
 * `props`, ENOENT if `id` is not a live virtual entry, ENOMEM.
 *
 * ioreg_message_entry() is ioreg_message_device() by registry id, for any
 * live entry (virtual ones included); a stale or retired id matches nothing.
 *
 * Both may sleep (sx + M_WAITOK); call them from a sleepable context with no
 * non-sleepable lock held.
 */
int	ioreg_update_virtual(uint64_t id, struct nvlist *props);
void	ioreg_message_entry(uint64_t id, uint32_t message, uint64_t arg0,
	    uint64_t arg1, const char *devnode);

/*
 * Computed properties (nextbsd-userland#239), OSSerializer::forTarget() on
 * Darwin: a key whose value is made when it is read. IOHIDSystem's
 * HIDIdleTime is one. ioreg_set_serializer() gives the live virtual entry
 * `id` a function that IOREGIOCPROPS calls on every read, with `arg` and an
 * empty bag to fill (strings, numbers, bools, binary; others dropped). Its
 * keys win over the entry's stored keys of the same name; the registry's
 * own keys still win over both. It is called with no registry lock held,
 * in the reader's thread, so it may sleep but must not call back into the
 * registry. It is not called once the entry is retired, but a read already
 * under way may still be in it, so `arg` must outlive the entry. A NULL
 * `fn` removes it. Returns 0, or ENOENT if `id` is not a live virtual
 * entry. May sleep (sx).
 */
typedef void	ioreg_serializer_t(void *arg, struct nvlist *bag);
int	ioreg_set_serializer(uint64_t id, ioreg_serializer_t *fn, void *arg);

/*
 * Acknowledgements (#1066), the producer side of IOREGIOCACK.
 * ioreg_set_ack_handler() gives the live virtual entry `id` a function
 * that IOREGIOCACK calls, in the caller's thread with no registry lock
 * held, with `arg`, the caller's watch handle (`client`, as in
 * ioreg_interest_clients()) and the reference it acknowledges; its return
 * value is the ioctl's. Lifetime rules as for ioreg_set_serializer(). A
 * NULL `fn` removes it. Returns 0, or ENOENT if `id` is not a live virtual
 * entry. May sleep (sx).
 */
typedef int	ioreg_ack_handler_t(void *arg, uint64_t client, uint64_t ref);
int	ioreg_set_ack_handler(uint64_t id, ioreg_ack_handler_t *fn, void *arg);

/*
 * Per-client interest messages (#243), for a sender that messages each
 * client on its own, as the root domain does with kIOAppPowerStateInterest.
 * ioreg_message_entry() reaches only IOREG_INTEREST_GENERAL watches.
 *
 * ioreg_interest_clients() fills `out` with up to `max` of the live
 * `interest` watches on entry `id` and returns how many there are (more than
 * `max` means `out` was too small). `client` is a stable handle for the
 * watch, never reused; `pid` and `comm` name the process that registered it.
 *
 * ioreg_message_client() sends `message` with its two arguments to the one
 * watch `client` (devnode ""): 0, ENOENT if the watch is gone (its port died
 * or its entry departed), or the send's ENXIO / ENOMEM.
 *
 * ioreg_interest_client_live() is true while the watch `client` exists and
 * its receive right is alive.
 *
 * All may sleep (sx + M_WAITOK); call them with no non-sleepable lock held.
 * Without COMPAT_MACH there are no clients.
 */
struct ioreg_interest_client {
	uint64_t	client;		/* watch handle */
	pid_t		pid;		/* registering process */
	char		comm[MAXCOMLEN + 1]; /* its p_comm */
};
u_int	ioreg_interest_clients(uint64_t id, uint32_t interest,
	    struct ioreg_interest_client *out, u_int max);
int	ioreg_message_client(uint64_t client, uint32_t message, uint64_t arg0,
	    uint64_t arg1);
bool	ioreg_interest_client_live(uint64_t client);
#endif /* _KERNEL */

#endif /* _SYS_IOREGISTRY_H_ */
