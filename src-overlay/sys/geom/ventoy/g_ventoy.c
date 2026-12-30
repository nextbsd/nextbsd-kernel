/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * NextBSD: the ISO a Ventoy stick booted, as a disk.
 *
 * Ventoy (https://www.ventoy.net) boots an ISO that is an ordinary file on a
 * USB stick. Until the kernel starts, firmware calls show the ISO as a CD.
 * After that only the stick itself exists, and nothing on it looks like our
 * boot medium. This class publishes the ISO's extents on the stick as the
 * read-only provider ventoy/IMAGE. GEOM_LABEL finds the cd9660 volume on it
 * and the live init mounts /dev/iso9660/NEXTBSD as it does from a disc.
 *
 * For FreeBSD, Ventoy injects its own geom_ventoy.ko. That can't work here: it
 * is built for __FreeBSD_version 15xxxxx and our loader rejects it ("module
 * 'kernel' exists but with wrong version"). But if an ISO has a file
 * /boot/kernel/geom_ventoy.ko, Ventoy injects nothing. It looks in that file,
 * at every multiple of 64 KB, for the four magic1 words below and writes the
 * rest of struct g_ventoy_map there as the loader reads it. The live ISO's
 * file (nextbsd's build.sh) is therefore no module: it is an empty map, which
 * the loader preloads as type "ventoy_map". Booted any other way, the map
 * stays empty and this class does nothing.
 *
 * The map's layout is Ventoy's (struct g_ventoy_map in
 * GRUB2/MOD_SRC/grub-2.04/grub-core/ventoy/ventoy_def.h).
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bio.h>
#include <sys/kernel.h>
#include <sys/linker.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/queue.h>
#include <sys/sx.h>

#include <geom/geom.h>
#include <geom/geom_disk.h>

#define	G_VENTOY_CLASS_NAME	"VENTOY"
#define	G_VENTOY_PRELOAD_TYPE	"ventoy_map"

#define	VENTOY_MAX_SEGNUM	40960
/* Where Ventoy keeps the stick's 16-byte ID in the boot sector. */
#define	VENTOY_UUID_OFFSET	0x180

struct g_ventoy_seg {
	uint64_t	start;		/* first byte on the disk */
	uint64_t	end;		/* one past the last byte */
};

struct g_ventoy_map {
	uint32_t	magic1[4];	/* in the file; Ventoy looks for it */
	uint32_t	magic2[4];	/* set by Ventoy: the map is filled */
	uint64_t	segnum;
	uint64_t	disksize;
	uint8_t		diskuuid[16];
	struct g_ventoy_seg seg[];
};
CTASSERT(offsetof(struct g_ventoy_map, seg) == 64);

static const uint32_t g_ventoy_magic[4] = {
	0x11223344, 0x55667788, 0x99aabbcc, 0xddeeff00
};

/* The preloaded map, or NULL when Ventoy did not boot us. Never changes. */
static const struct g_ventoy_map *g_ventoy_map;
static off_t g_ventoy_imagesize;

static g_init_t g_ventoy_init;
static g_taste_t g_ventoy_taste;
static g_ctl_destroy_geom_t g_ventoy_destroy_geom;

static struct g_class g_ventoy_class = {
	.name = G_VENTOY_CLASS_NAME,
	.version = G_VERSION,
	.init = g_ventoy_init,
	.taste = g_ventoy_taste,
	.destroy_geom = g_ventoy_destroy_geom,
};

static void
g_ventoy_init(struct g_class *mp __unused)
{
	const struct g_ventoy_map *map;
	const struct g_ventoy_seg *seg;
	caddr_t mod;
	size_t size;
	uint64_t i, total;

	mod = preload_search_by_type(G_VENTOY_PRELOAD_TYPE);
	if (mod == NULL)
		return;
	map = preload_fetch_addr(mod);
	size = preload_fetch_size(mod);
	if (map == NULL || size < sizeof(*map) ||
	    memcmp(map->magic2, g_ventoy_magic, sizeof(g_ventoy_magic)) != 0)
		return;

	if (map->disksize > INT64_MAX) {
		printf("ventoy: bad disk size %#jx\n", (uintmax_t)map->disksize);
		return;
	}
	/*
	 * Ventoy cuts a list that is too long for the map short. Part of an
	 * ISO is worse than none, so refuse a full one.
	 */
	if (map->segnum == 0 || map->segnum >= VENTOY_MAX_SEGNUM ||
	    map->segnum > (size - sizeof(*map)) / sizeof(map->seg[0])) {
		printf("ventoy: ISO file has %ju extents, can't map it\n",
		    (uintmax_t)map->segnum);
		return;
	}
	total = 0;
	for (i = 0; i < map->segnum; i++) {
		seg = &map->seg[i];
		if (seg->start >= seg->end || seg->end > map->disksize ||
		    seg->end - seg->start > map->disksize - total ||
		    seg->start % DEV_BSIZE != 0 || seg->end % DEV_BSIZE != 0) {
			printf("ventoy: bad extent %ju: %#jx-%#jx\n",
			    (uintmax_t)i, (uintmax_t)seg->start,
			    (uintmax_t)seg->end);
			return;
		}
		total += seg->end - seg->start;
	}
	g_ventoy_imagesize = total;
	g_ventoy_map = map;
}

static void
g_ventoy_orphan(struct g_consumer *cp)
{

	g_topology_assert();
	g_wither_geom(cp->geom, ENXIO);
}

static int
g_ventoy_access(struct g_provider *pp, int dr, int dw, int de)
{
	struct g_consumer *cp;

	if (dw > 0)
		return (EPERM);
	/*
	 * Hold the stick exclusively while the image is open, as Ventoy's own
	 * module does, so nothing repartitions or writes the running system's
	 * boot medium.
	 */
	if (pp->acr == 0 && pp->acw == 0 && pp->ace == 0)
		de++;
	if (pp->acr + dr == 0 && pp->acw + dw == 0 && pp->ace + de == 0)
		de--;
	cp = LIST_FIRST(&pp->geom->consumer);
	return (g_access(cp, dr, dw, de));
}

static void
g_ventoy_start(struct bio *bp)
{
	struct bio_queue_head queue;
	const struct g_ventoy_seg *seg;
	struct g_consumer *cp;
	struct bio *cbp;
	off_t done, len, off, seglen;
	uint64_t i;

	if (bp->bio_cmd != BIO_READ) {
		g_io_deliver(bp, EOPNOTSUPP);
		return;
	}

	/*
	 * Clone for every extent before sending any, so bio_children is final
	 * when g_std_done() first compares it. The provider asks for neither
	 * direct dispatch nor unmapped I/O: g_std_done() then runs only in
	 * g_up, and bio_data is always valid.
	 */
	bioq_init(&queue);
	off = bp->bio_offset;
	done = 0;
	for (i = 0; i < g_ventoy_map->segnum && done < bp->bio_length; i++) {
		seg = &g_ventoy_map->seg[i];
		seglen = seg->end - seg->start;
		if (off >= seglen) {
			off -= seglen;
			continue;
		}
		len = MIN(bp->bio_length - done, seglen - off);
		cbp = g_clone_bio(bp);
		if (cbp == NULL) {
			while ((cbp = bioq_takefirst(&queue)) != NULL)
				g_destroy_bio(cbp);
			g_io_deliver(bp, ENOMEM);
			return;
		}
		cbp->bio_done = g_std_done;
		cbp->bio_offset = seg->start + off;
		cbp->bio_length = len;
		cbp->bio_data = bp->bio_data + done;
		bioq_insert_tail(&queue, cbp);
		done += len;
		off = 0;
	}
	KASSERT(done == bp->bio_length, ("%s: read past the image", __func__));

	cp = LIST_FIRST(&bp->bio_to->geom->consumer);
	while ((cbp = bioq_takefirst(&queue)) != NULL)
		g_io_request(cbp, cp);
}

/* Is this the stick the map describes? */
static bool
g_ventoy_match(struct g_consumer *cp)
{
	struct g_provider *pp;
	uint8_t *buf;
	bool match;

	g_topology_assert();
	pp = cp->provider;
	if (g_access(cp, 1, 0, 0) != 0)
		return (false);
	g_topology_unlock();
	buf = g_read_data(cp, 0, pp->sectorsize, NULL);
	g_topology_lock();
	g_access(cp, -1, 0, 0);
	if (buf == NULL)
		return (false);
	match = memcmp(buf + VENTOY_UUID_OFFSET, g_ventoy_map->diskuuid,
	    sizeof(g_ventoy_map->diskuuid)) == 0;
	g_free(buf);
	return (match);
}

static struct g_geom *
g_ventoy_taste(struct g_class *mp, struct g_provider *pp, int flags __unused)
{
	struct g_consumer *cp;
	struct g_geom *gp;
	struct g_provider *newpp;
	uint64_t i;

	g_topology_assert();
	if (g_ventoy_map == NULL ||
	    strcmp(pp->geom->class->name, G_DISK_CLASS_NAME) != 0 ||
	    pp->mediasize != (off_t)g_ventoy_map->disksize ||
	    pp->sectorsize < DEV_BSIZE)
		return (NULL);
	LIST_FOREACH(gp, &mp->geom, geom)
		if ((gp->flags & G_GEOM_WITHER) == 0)
			return (NULL);
	for (i = 0; i < g_ventoy_map->segnum; i++)
		if (g_ventoy_map->seg[i].start % pp->sectorsize != 0 ||
		    g_ventoy_map->seg[i].end % pp->sectorsize != 0)
			return (NULL);

	gp = g_new_geomf(mp, "%s.ventoy", pp->name);
	gp->start = g_ventoy_start;
	gp->access = g_ventoy_access;
	gp->orphan = g_ventoy_orphan;
	gp->spoiled = g_ventoy_orphan;
	cp = g_new_consumer(gp);
	if (g_attach(cp, pp) != 0) {
		g_destroy_consumer(cp);
		g_destroy_geom(gp);
		return (NULL);
	}
	if (!g_ventoy_match(cp)) {
		g_detach(cp);
		g_destroy_consumer(cp);
		g_destroy_geom(gp);
		return (NULL);
	}

	newpp = g_new_providerf(gp, "ventoy/IMAGE");
	newpp->mediasize = g_ventoy_imagesize;
	newpp->sectorsize = pp->sectorsize;
	g_error_provider(newpp, 0);
	printf("ventoy: ISO file on %s is %s (%ju bytes, %ju extents)\n",
	    pp->name, newpp->name, (uintmax_t)g_ventoy_imagesize,
	    (uintmax_t)g_ventoy_map->segnum);
	return (gp);
}

static int
g_ventoy_destroy_geom(struct gctl_req *req __unused,
    struct g_class *mp __unused, struct g_geom *gp)
{
	struct g_provider *pp;

	g_topology_assert();
	pp = LIST_FIRST(&gp->provider);
	if (pp != NULL && (pp->acr > 0 || pp->acw > 0 || pp->ace > 0))
		return (EBUSY);
	g_wither_geom(gp, ENXIO);
	return (0);
}

DECLARE_GEOM_CLASS(g_ventoy_class, g_ventoy);
MODULE_VERSION(geom_ventoy, 1);
