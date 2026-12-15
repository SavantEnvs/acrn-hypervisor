/*
 * Known-answer self-test for acrn-dm's virtio-blk device
 * (devicemodel/hw/pci/virtio/virtio_block.c over virtio.c), built with
 * normal flags and linked with mayhem/harnesses/virtio_shim.c (the same
 * stand-ins as the afl_virtio_blk target: in-memory 1 MiB disk, no PCI core).
 *
 * It plays a legacy virtio guest: reads the offered features and config
 * space, sets up queue 0, puts nine request chains in the avail ring and
 * notifies once. It then checks each request's status byte, the read-back
 * data, the IDENT string (md5 of the backing-file name) and the used ring.
 * Prints "PASS <name>" / "FAIL <name>"; mayhem/test.sh counts them.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <linux/virtio_config.h>
#include <linux/virtio_pci.h>
#include <linux/virtio_ring.h>
#include "types.h"
#include "dm.h"
#include "vmmapi.h"
#include "pci_core.h"

#define GUEST_MEM (16UL * 1024 * 1024)
#define RING_GPA 0x10000UL
#define DESC_GPA RING_GPA
#define AVAIL_GPA (RING_GPA + 0x400)
#define USED_GPA (RING_GPA + 0x1000)
#define BUF_GPA 0x20000UL
#define QSZ 64

#define T_READ 0
#define T_WRITE 1
#define T_FLUSH 4
#define T_IDENT 8
#define T_DISCARD 11
#define F_DISCARD (1u << 13)

extern struct pci_vdev_ops pci_ops_virtio_blk;

static struct vmctx ctx;
static struct pci_vdev dev;
static uint8_t *ram;
static int failed;
static uint16_t ndesc, navail;
static uint64_t next_buf = BUF_GPA;

static void check(const char *name, int ok)
{
	if (ok)
		printf("PASS %s\n", name);
	else {
		printf("FAIL %s\n", name);
		failed++;
	}
}

static void bar_w(uint64_t off, int size, uint64_t val)
{
	pci_ops_virtio_blk.vdev_barwrite(&ctx, 0, &dev, 0, off, size, val);
}

static uint64_t bar_r(uint64_t off, int size)
{
	return pci_ops_virtio_blk.vdev_barread(&ctx, 0, &dev, 0, off, size);
}

static uint64_t alloc_buf(size_t len)
{
	uint64_t g = next_buf;

	next_buf += (len + 15) & ~15UL;
	return g;
}

static uint16_t add_desc(uint64_t gpa, uint32_t len, uint16_t flags)
{
	struct vring_desc *d = (struct vring_desc *)(ram + DESC_GPA) + ndesc;

	d->addr = gpa;
	d->len = len;
	d->flags = flags;
	d->next = 0;
	return ndesc++;
}

static void link_desc(uint16_t from, uint16_t to)
{
	struct vring_desc *d = (struct vring_desc *)(ram + DESC_GPA) + from;

	d->flags |= VRING_DESC_F_NEXT;
	d->next = to;
}

/*
 * Queue one request: header, optional data buffer, status byte. Returns the
 * head descriptor; *status_gpa / *data_gpa tell where they live.
 */
static uint16_t submit(uint32_t type, uint64_t sector, uint32_t dlen, int data_dev_writes,
		       const void *data, uint64_t *data_gpa, uint64_t *status_gpa)
{
	struct { uint32_t type; uint32_t ioprio; uint64_t sector; } hdr = { type, 0, sector };
	uint64_t hg = alloc_buf(sizeof(hdr)), dg = 0, sg;
	uint16_t head, prev, d;
	struct vring_avail *av = (struct vring_avail *)(ram + AVAIL_GPA);

	memcpy(ram + hg, &hdr, sizeof(hdr));
	head = prev = add_desc(hg, sizeof(hdr), 0);
	if (dlen) {
		dg = alloc_buf(dlen);
		if (data)
			memcpy(ram + dg, data, dlen);
		else
			memset(ram + dg, 0xEE, dlen);
		d = add_desc(dg, dlen, data_dev_writes ? VRING_DESC_F_WRITE : 0);
		link_desc(prev, d);
		prev = d;
	}
	sg = alloc_buf(1);
	ram[sg] = 0xFF;
	d = add_desc(sg, 1, VRING_DESC_F_WRITE);
	link_desc(prev, d);
	av->ring[navail++ % QSZ] = head;
	if (data_gpa)
		*data_gpa = dg;
	*status_gpa = sg;
	return head;
}

int main(void)
{
	static char opts[] = "virtio-blk-fuzz.img";
	static const char ident_expect[] = "ACRN--8E3C-37C5-740B"; /* md5("virtio-blk-fuzz.img") */
	uint8_t pattern[1024], zero[512];
	struct { uint64_t sector; uint32_t num; uint32_t flags; } dr_ok = { 2, 1, 0 }, dr_bad = { 4000, 1, 0 };
	uint64_t st[9], d_read1, d_ident, d_read2;
	uint16_t heads[9];
	uint32_t host_features;
	uint64_t cap;
	struct vring_avail *av;
	struct vring_used *used;
	int i, ok;

	ctx.lowmem = GUEST_MEM;
	ctx.lowmem_limit = GUEST_MEM;
	ctx.baseaddr = mmap(NULL, GUEST_MEM, PROT_READ | PROT_WRITE,
			    MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (ctx.baseaddr == MAP_FAILED) {
		printf("FAIL mmap\nDONE failed=1\n");
		return 1;
	}
	ram = (uint8_t *)ctx.baseaddr;
	dev.vmctx = &ctx;
	dev.slot = 4;
	snprintf(dev.name, sizeof(dev.name), "virtio-blk");
	ok = pci_ops_virtio_blk.vdev_init(&ctx, &dev, opts) == 0;
	check("vblk_init", ok);
	if (!ok) {
		printf("DONE failed=%d\n", failed);
		return 1;
	}

	host_features = (uint32_t)bar_r(VIRTIO_PCI_HOST_FEATURES, 4);
	check("vblk_feature_discard_offered", (host_features & F_DISCARD) != 0);
	cap = bar_r(VIRTIO_PCI_CONFIG_OFF(0), 4) | (bar_r(VIRTIO_PCI_CONFIG_OFF(0) + 4, 4) << 32);
	check("vblk_config_capacity_2048", cap == 2048);
	check("vblk_queue_size_64", bar_r(VIRTIO_PCI_QUEUE_NUM, 2) == QSZ);

	bar_w(VIRTIO_PCI_STATUS, 1, VIRTIO_CONFIG_S_ACKNOWLEDGE | VIRTIO_CONFIG_S_DRIVER);
	bar_w(VIRTIO_PCI_GUEST_FEATURES, 4, host_features);
	bar_w(VIRTIO_PCI_QUEUE_SEL, 2, 0);
	bar_w(VIRTIO_PCI_QUEUE_PFN, 4, RING_GPA >> VIRTIO_PCI_QUEUE_ADDR_SHIFT);
	bar_w(VIRTIO_PCI_STATUS, 1, VIRTIO_CONFIG_S_ACKNOWLEDGE | VIRTIO_CONFIG_S_DRIVER |
	      VIRTIO_CONFIG_S_DRIVER_OK);

	for (i = 0; i < (int)sizeof(pattern); i++)
		pattern[i] = (uint8_t)(i * 7 + 3);
	memset(zero, 0, sizeof(zero));

	heads[0] = submit(T_WRITE, 2, sizeof(pattern), 0, pattern, NULL, &st[0]);
	heads[1] = submit(T_READ, 2, sizeof(pattern), 1, NULL, &d_read1, &st[1]);
	heads[2] = submit(T_IDENT, 0, 20, 1, NULL, &d_ident, &st[2]);
	heads[3] = submit(T_FLUSH, 0, 0, 0, NULL, NULL, &st[3]);
	heads[4] = submit(T_READ, 2047, 1024, 1, NULL, NULL, &st[4]);  /* past capacity */
	heads[5] = submit(99, 0, 0, 0, NULL, NULL, &st[5]);             /* unknown type */
	heads[6] = submit(T_DISCARD, 0, sizeof(dr_ok), 0, &dr_ok, NULL, &st[6]);
	heads[7] = submit(T_READ, 2, sizeof(pattern), 1, NULL, &d_read2, &st[7]);
	heads[8] = submit(T_DISCARD, 0, sizeof(dr_bad), 0, &dr_bad, NULL, &st[8]);
	av = (struct vring_avail *)(ram + AVAIL_GPA);
	av->idx = navail;

	bar_w(VIRTIO_PCI_QUEUE_NOTIFY, 2, 0);

	check("vblk_write_status_ok", ram[st[0]] == 0);
	check("vblk_read_status_ok", ram[st[1]] == 0);
	check("vblk_read_back_matches_write", memcmp(ram + d_read1, pattern, sizeof(pattern)) == 0);
	check("vblk_ident_status_ok", ram[st[2]] == 0);
	check("vblk_ident_string", memcmp(ram + d_ident, ident_expect, 20) == 0);
	check("vblk_flush_status_ok", ram[st[3]] == 0);
	check("vblk_read_past_capacity_ioerr", ram[st[4]] == 1);
	check("vblk_unknown_type_unsupp", ram[st[5]] == 2);
	check("vblk_discard_status_ok", ram[st[6]] == 0);
	check("vblk_discarded_sector_reads_zero",
	      ram[st[7]] == 0 && memcmp(ram + d_read2, zero, 512) == 0 &&
	      memcmp(ram + d_read2 + 512, pattern + 512, 512) == 0);
	check("vblk_discard_out_of_range_ioerr", ram[st[8]] == 1);

	used = (struct vring_used *)(ram + USED_GPA);
	check("vblk_used_idx_9", used->idx == 9);
	ok = 1;
	for (i = 0; i < 9; i++)
		ok &= used->ring[i].id == heads[i] && used->ring[i].len == 1;
	check("vblk_used_ring_ids_in_order", ok);

	printf("DONE failed=%d\n", failed);
	return failed ? 1 : 0;
}
