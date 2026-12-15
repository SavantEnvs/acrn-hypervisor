/*
 * AFL file-input harness: acrn-dm's virtio-blk device as a guest drives it
 * (devicemodel/hw/pci/virtio/virtio_block.c over the virtqueue core in
 * devicemodel/hw/pci/virtio/virtio.c).
 *
 * The guest controls everything below the PCI BAR: it writes the legacy
 * virtio registers (BAR 0) and owns the descriptor table, avail ring and
 * request buffers in its RAM. This harness plays that guest:
 *   1. pci_ops_virtio_blk.vdev_init() creates the device, as acrn-dm does for
 *      "-s <slot>,virtio-blk,<file>".
 *   2. Legacy BAR writes through virtio_pci_write(): STATUS=ACK|DRIVER,
 *      GUEST_FEATURES = first 4 input bytes (little endian), QUEUE_SEL=0,
 *      QUEUE_PFN = ring page, STATUS |= DRIVER_OK.
 *   3. The rest of the input is copied verbatim into guest RAM at the ring
 *      page: descriptor table at +0x0, avail ring at +0x400, used ring at
 *      +0x1000 (the legacy virtio layout for the 64-entry queue); any
 *      descriptor may point anywhere in the 16 MiB of guest RAM, including
 *      at other input bytes.
 *   4. QUEUE_NOTIFY=0 runs virtio_blk_notify() inline, which walks the
 *      guest's chains through vq_getchain() and parses each request.
 *
 * Guest RAM is an anonymous mapping standing in for the HSM-mapped memory
 * (ctx->baseaddr / ctx->lowmem, as vm_setup_memory sets them). The host-side
 * block backend (hw/block_if.c: liburing + worker threads) is replaced by a
 * synchronous in-memory disk in virtio_shim.c, so each request completes
 * inside the notify. virtio_block.c keeps a never-reset file-static flag
 * (register_vm_monitor_blkrescan), so each input runs in its own process.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <linux/virtio_config.h>
#include <linux/virtio_pci.h>
#include "types.h"
#include "dm.h"
#include "vmmapi.h"
#include "pci_core.h"

#define GUEST_MEM (16UL * 1024 * 1024)
#define RING_GPA 0x10000UL
#define MAX_INPUT (GUEST_MEM - RING_GPA + 4)

extern struct pci_vdev_ops pci_ops_virtio_blk;

static void bar0_write(struct vmctx *ctx, struct pci_vdev *dev, uint64_t off, int size, uint64_t val)
{
	pci_ops_virtio_blk.vdev_barwrite(ctx, 0, dev, 0, off, size, val);
}

int main(int argc, char **argv)
{
	static struct vmctx ctx;
	static struct pci_vdev dev;
	static char opts[] = "virtio-blk-fuzz.img";
	uint8_t *buf;
	size_t len;
	uint32_t features;
	FILE *f;

	if (argc < 2) {
		fprintf(stderr, "usage: %s <input>\n", argv[0]);
		return 2;
	}
	f = fopen(argv[1], "rb");
	if (!f)
		return 2;
	buf = malloc(MAX_INPUT);
	if (!buf)
		return 2;
	len = fread(buf, 1, MAX_INPUT, f);
	fclose(f);
	if (len < 4)
		return 1;

	ctx.lowmem = GUEST_MEM;
	ctx.lowmem_limit = GUEST_MEM;
	ctx.baseaddr = mmap(NULL, GUEST_MEM, PROT_READ | PROT_WRITE,
			    MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (ctx.baseaddr == MAP_FAILED)
		return 2;
	dev.vmctx = &ctx;
	dev.slot = 4;
	snprintf(dev.name, sizeof(dev.name), "virtio-blk");
	if (pci_ops_virtio_blk.vdev_init(&ctx, &dev, opts) != 0)
		return 2;

	memcpy(&features, buf, 4);
	bar0_write(&ctx, &dev, VIRTIO_PCI_STATUS, 1,
		   VIRTIO_CONFIG_S_ACKNOWLEDGE | VIRTIO_CONFIG_S_DRIVER);
	bar0_write(&ctx, &dev, VIRTIO_PCI_GUEST_FEATURES, 4, features);
	bar0_write(&ctx, &dev, VIRTIO_PCI_QUEUE_SEL, 2, 0);
	bar0_write(&ctx, &dev, VIRTIO_PCI_QUEUE_PFN, 4, RING_GPA >> VIRTIO_PCI_QUEUE_ADDR_SHIFT);
	bar0_write(&ctx, &dev, VIRTIO_PCI_STATUS, 1,
		   VIRTIO_CONFIG_S_ACKNOWLEDGE | VIRTIO_CONFIG_S_DRIVER |
		   VIRTIO_CONFIG_S_DRIVER_OK);

	memcpy((uint8_t *)ctx.baseaddr + RING_GPA, buf + 4, len - 4);
	free(buf);
	bar0_write(&ctx, &dev, VIRTIO_PCI_QUEUE_NOTIFY, 2, 0);
	return 0;
}
