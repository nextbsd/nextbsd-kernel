/*
 * NextBSD in-kernel IOKit catalogue (K2, nextbsd#215).
 *
 * A flat, in-kernel database of IOKit driver personalities (device-id match
 * records) — the Apple-faithful IOCatalogue. Userland (kextd) parses each kext
 * bundle's Info.plist IOKitPersonalities and PUSHES a flat match-record per
 * personality here via ioctl on /dev/iocatalogue. This is mechanism (a): the
 * kernel never parses XML — userland owns plist parsing, the kernel owns the
 * store + matching. The in-kernel matcher (K3, nextbsd#216) reads these records
 * to bind an unmatched device to its driver bundle.
 *
 * See pkgdemon.github.io/nextbsd-inkernel-iokit-feasibility.html §9.
 */
#ifndef _SYS_IOCATALOGUE_H_
#define _SYS_IOCATALOGUE_H_

#include <sys/types.h>
#include <sys/ioccom.h>

#define	IOCAT_BUNDLE_ID_MAX	128	/* max CFBundleIdentifier incl. NUL */
#define	IOCAT_MAX_MATCH		512	/* max device-id entries per personality */

/* IOProviderClass — stored opaque by K2; interpreted by the K3 matcher. */
#define	IOCAT_PROVIDER_UNKNOWN		0
#define	IOCAT_PROVIDER_IOPCIDEVICE	1
/*
 * Device-tree nodes. Apple's name for this provider, and IONameMatch is the
 * personality key that carries the strings -- so a NextBSD personality reads
 * the same as a Darwin one rather than inventing a NextBSD-only spelling.
 */
#define	IOCAT_PROVIDER_IOPLATFORMDEVICE	2
/*
 * nextbsd-kernel#329: USB and PCI-class personalities. All three ride the
 * existing struct iocat_add (IOCATIOCADD) -- only provider_class and the
 * meaning of match[] differ -- so the kextd ABI does not change size.
 *
 * IOUSBHostDevice: match[] holds 0x<idProduct><idVendor> words (product in the
 *   high 16 bits, vendor low), the USB twin of IOPCIPrimaryMatch.
 * IOUSBHostInterface: match[] holds (value, mask) PAIRS over the interface
 *   triple 0x00<bInterfaceClass><bInterfaceSubClass><bInterfaceProtocol>; a
 *   device matches when (triple & mask) == (value & mask). nmatch is even.
 * IOPCIClassMatch (provider IOPCIDevice in a Darwin plist; its own class here):
 *   match[] holds (value, mask) PAIRS over Darwin's IOPCIClassMatch word
 *   0x<class><subclass><progif><revision>, e.g. 0x01080200&0xffffff00 for NVMe.
 *
 * ACPI _HID personalities (IOACPIPlatformDevice + IONameMatch) use the
 * device-tree string path (IOCATIOCADDCOMPAT) with each name prefixed "acpi:"
 * (e.g. "acpi:PNP0C14"), so an ACPI id can never collide with an FDT
 * compatible string.
 */
#define	IOCAT_PROVIDER_IOUSBHOSTDEVICE	3
#define	IOCAT_PROVIDER_IOUSBHOSTINTERFACE 4
#define	IOCAT_PROVIDER_IOPCICLASS	5
#define	IOCAT_ACPI_PREFIX		"acpi:"

/*
 * nextbsd-kernel#360: devices on the HID bus, virtio and VMBus.
 *
 * IOHIDDevice (Darwin's provider for a HID top-level collection), in two
 *   kinds as Darwin's personalities have:
 *   - VendorID + ProductID: match[] holds 0x<ProductID><VendorID> words;
 *   - PrimaryUsagePage + PrimaryUsage: its own provider class here,
 *     IOCAT_PROVIDER_IOHIDUSAGE, with match[] holding 0x<page><usage> words.
 *   A vendor/product personality wins over a usage one, as on Darwin.
 * IOVirtIODevice (NextBSD; Darwin has no virtio matching): match[] holds
 *   virtio device-type words (VirtIODeviceType: 4 entropy, 3 console, 5
 *   balloon, ...).
 * VMBus (IOVMBusDevice + IONameMatch, NextBSD): the channel class GUIDs go
 *   through the device-tree string path like ACPI ids, prefixed "vmbus:".
 */
#define	IOCAT_PROVIDER_IOHIDDEVICE	6
#define	IOCAT_PROVIDER_IOHIDUSAGE	7
#define	IOCAT_PROVIDER_IOVIRTIODEVICE	8
#define	IOCAT_VMBUS_PREFIX		"vmbus:"

/*
 * nextbsd-kernel#393: an IOUSBHostInterface personality that also names
 * idVendor (but not idProduct), e.g. a vendor-specific class triple such as
 * 0xFF/01/01, which only one vendor's Bluetooth dongles use. Its own provider
 * class so IOUSBHostInterface (4) keeps its meaning and a kextd that predates
 * it keeps working: such a kextd pushes these personalities as plain
 * IOUSBHostInterface, as before.
 *
 * IOUSBInterfaceVendor: match[] holds (vendor, value, mask) TRIPLES. vendor is
 *   idVendor in the low 16 bits (high 16 zero); value and mask are as for
 *   IOUSBHostInterface, over 0x00<class><subclass><protocol>. An interface
 *   matches when its device's idVendor equals vendor and
 *   (triple & mask) == (value & mask). nmatch is a multiple of 3.
 *
 * Precedence for a USB interface, as in Darwin's USB matching (more specific
 * keys win): an IOUSBHostDevice idVendor+idProduct personality, then an
 * IOUSBInterfaceVendor one, then a plain IOUSBHostInterface one. IOProbeScore
 * breaks ties only within a tier.
 */
#define	IOCAT_PROVIDER_IOUSBINTERFACEVENDOR 9

/*
 * nextbsd-kernel#364: disk content, as Darwin loads CoreStorage and AppleRAID.
 * IOMedia (IOProviderClass IOMedia + "Content Mask") personalities go through
 * the device-tree string path like ACPI ids, prefixed "media:". A GEOM
 * provider's content is the GEOM class metadata in its last sector, by its
 * magic ("media:GEOM::ELI", "media:GEOM::MIRROR"), or its GPT partition type
 * GUID in Darwin's upper-case form ("media:53746F72-6167-11AA-AA11-00306543ECAC").
 * No new record, ioctl or provider class: the kextd ABI is unchanged.
 */
#define	IOCAT_MEDIA_PREFIX		"media:"

/*
 * IOResources: Darwin's always-present nub, for kexts without hardware (zram).
 * Same string path, prefixed "resources:" + the personality's own bundle ID,
 * so every such personality matches by itself instead of competing for one
 * shared string. The kernel offers the nub once per pushed personality; no
 * new record, ioctl or provider class. IOResourceMatch is not interpreted:
 * nothing publishes resources here, so every IOResources personality matches
 * as soon as it is pushed.
 */
#define	IOCAT_RESOURCES_PREFIX		"resources:"

/* Longest FDT compatible string we will store, including NUL. */
#define	IOCAT_COMPAT_MAX		128

/*
 * One personality, as pushed from userland. `match` points at an array of
 * `nmatch` uint32_t PCI match words, each encoded 0x<device><vendor> (device in
 * the high 16 bits, vendor in the low 16) — the IOPCIPrimaryMatch form, e.g.
 * 0x24f38086 for the Intel 8260. `match` is a uint64_t so the ABI is identical
 * for 32- and 64-bit userland; `_pad` keeps it 8-byte aligned deterministically.
 */
struct iocat_add {
	char		bundle_id[IOCAT_BUNDLE_ID_MAX];
	uint32_t	provider_class;		/* IOCAT_PROVIDER_* */
	int32_t		probe_score;		/* IOProbeScore; higher wins */
	uint32_t	nmatch;			/* number of entries in match[] */
	uint32_t	_pad;
	uint64_t	match;			/* user ptr to uint32_t[nmatch] */
};

/*
 * Look up the best driver bundle for a PCI match word (0x<device><vendor>).
 * Userland sets `match`; the kernel fills `bundle_id` + `score` and returns 0,
 * or ENOENT if nothing matches. This is the same lookup the in-kernel
 * device_nomatch matcher (K3) uses — exposed so userland can verify it
 * deterministically (e.g. is the 8260 bound to IntelWiFi?).
 */
struct iocat_lookup {
	uint32_t	match;				/* in: 0x<device><vendor> */
	int32_t		score;				/* out: winning IOProbeScore */
	char		bundle_id[IOCAT_BUNDLE_ID_MAX];	/* out: winning bundle */
};

/*
 * A device-tree personality (nextbsd-kernel-extensions-graphics#185).
 *
 * PCI personalities match a 32-bit 0x<device><vendor> word; a device-tree node
 * has no such id, it has a "compatible" string list. So this is a SEPARATE
 * record type rather than a wider `match` in struct iocat_add -- that struct is
 * duplicated verbatim into kextd (nextbsd-userland
 * src/kext_tools/kextd/iocatalogue.h) and is a kernel<->userland ABI. Widening
 * it would silently break a kextd built against the old header; adding a record
 * type leaves the old path byte-identical.
 *
 * `compat` points at `ncompat` fixed-width IOCAT_COMPAT_MAX strings laid end to
 * end -- fixed width rather than packed NUL-separated so the kernel can bound
 * each copyin without walking user memory looking for terminators. A uint64_t
 * for the same 32/64-bit ABI reason as struct iocat_add::match.
 */
struct iocat_add_compat {
	char		bundle_id[IOCAT_BUNDLE_ID_MAX];
	int32_t		probe_score;		/* IOProbeScore; higher wins */
	uint32_t	ncompat;		/* number of strings */
	uint64_t	compat;			/* user ptr to char[ncompat][IOCAT_COMPAT_MAX] */
};

/*
 * Look up the best driver bundle for an FDT compatible string. Userland sets
 * `compat`; the kernel fills `bundle_id` + `score`, or returns ENOENT.
 * The userland-visible half of iocat_lookup_compat(), for the same reason
 * IOCATIOCLOOKUP exists: so the match can be verified deterministically
 * without waiting for a device to go unmatched.
 */
struct iocat_lookup_compat {
	char		compat[IOCAT_COMPAT_MAX];	/* in */
	int32_t		score;				/* out */
	char		bundle_id[IOCAT_BUNDLE_ID_MAX];	/* out */
};

#define	IOCATIOCADD	_IOW('K', 1, struct iocat_add)		/* add a personality */
#define	IOCATIOCFLUSH	_IO('K', 2)				/* drop all (re-push) */
#define	IOCATIOCLOOKUP	_IOWR('K', 3, struct iocat_lookup)	/* match a PCI word */
/*
 * K3b PoC (#216): look up a PCI match word and, on a hit, fire the kernel->kextd
 * Mach load request (HOST_KEXTD_PORT) for the winning bundle — the de-risk test
 * for the matcher's real send. Throwaway: the production matcher sends from its
 * device_nomatch taskqueue, not via an ioctl. Returns 0 / ENOENT (no match) /
 * ENXIO (no kextd registered) / ENOSYS (kernel built without COMPAT_MACH).
 */
#define	IOCATIOCTESTSEND	_IOW('K', 4, uint32_t)
/* Device-tree personalities (#185). New numbers; 1-4 keep their meaning. */
#define	IOCATIOCADDCOMPAT	_IOW('K', 5, struct iocat_add_compat)
#define	IOCATIOCLOOKUPCOMPAT	_IOWR('K', 6, struct iocat_lookup_compat)

#ifdef _KERNEL
#include <sys/queue.h>
#include <sys/sysctl.h>

/*
 * The hw.iokit sysctl node is defined (non-static) in iokit_catalogue.c. K1's
 * iokit_registry.c declares it here so it can add hw.iokit.registry to the same
 * node — the canonical FreeBSD cross-file SYSCTL_NODE pattern.
 */
SYSCTL_DECL(_hw_iokit);

/*
 * In-kernel record (one personality).
 *
 * A PCI record uses match[]/nmatch (0x<device><vendor> words); an FDT record
 * uses compat[]/ncompat (IOCAT_COMPAT_MAX-wide strings). provider_class says
 * which, and only one of the two is ever non-NULL.
 */
struct iocat_record {
	TAILQ_ENTRY(iocat_record) link;
	char		bundle_id[IOCAT_BUNDLE_ID_MAX];
	uint32_t	provider_class;
	int32_t		probe_score;
	uint32_t	nmatch;
	uint32_t       *match;
	uint32_t	ncompat;
	char	       *compat;		/* ncompat * IOCAT_COMPAT_MAX */
};

/*
 * K3 matcher entry point: find the best (highest probe_score) IOPCIDevice
 * personality whose match table contains `match_word` (0x<device><vendor>).
 * On a hit, copies the winning bundle id into buf and returns 0 (and the score
 * via score_out if non-NULL); returns ENOENT if nothing matches. Takes its own
 * lock; caller holds none.
 */
int	iocat_lookup_pci(uint32_t match_word, char *buf, size_t buflen,
	    int32_t *score_out);

/*
 * The device-tree twin of iocat_lookup_pci(): find the best IOFDTDevice
 * personality listing `compat` among its compatible strings. Same contract --
 * takes its own lock, caller holds none, returns 0 on a hit or ENOENT.
 */
int	iocat_lookup_compat(const char *compat, char *buf, size_t buflen,
	    int32_t *score_out);

/*
 * nextbsd-kernel#329: exact word lookup for any word-matched provider
 * (IOPCIDevice, IOUSBHostDevice), and masked (value, mask) pair lookup for the
 * class providers (IOUSBHostInterface, IOPCIClass). Same contract as above.
 */
int	iocat_lookup_word(uint32_t provider, uint32_t word, char *buf,
	    size_t buflen, int32_t *score_out);
int	iocat_lookup_masked(uint32_t provider, uint32_t word, char *buf,
	    size_t buflen, int32_t *score_out);

/*
 * nextbsd-kernel#393: (vendor, value, mask) triple lookup over the
 * IOUSBInterfaceVendor records: `vendor` is the device's idVendor, `word` the
 * interface triple. Same contract as above.
 */
int	iocat_lookup_usb_vendor(uint32_t vendor, uint32_t word, char *buf,
	    size_t buflen, int32_t *score_out);

/*
 * nextbsd-kernel#364: offer a GEOM provider's content (`metadata`, the GEOM
 * class magic in its last sector; `parttype`, its GPT type GUID; either may be
 * NULL) to the matcher. Called by the IOMedia GEOM class from its taste
 * method; may sleep. A hit asks kextd to load the bundle, whose GEOM class
 * then tastes the provider itself.
 */
void	iocat_media_offer(const char *provider, const char *metadata,
	    const char *parttype);
#endif /* _KERNEL */

#endif /* _SYS_IOCATALOGUE_H_ */
