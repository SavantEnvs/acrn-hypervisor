/*
 * Link shim for the acrn-dm virtio-blk harness. It stands in for the parts
 * of acrn-dm around a virtio device that need the hypervisor or the host:
 *  - guest memory translation (paddr_guest2host, same bounds as
 *    core/vmmapi.c:vm_map_gpa over ctx->lowmem);
 *  - the PCI core's BAR/capability allocation and interrupt delivery
 *    (hw/pci/core.c: needs the HSM ioctls), which become no-ops; the device
 *    runs with legacy INTx/MSI, no MSI-X, as with virtio_msix=0;
 *  - acrn-dm globals and services the device registers with (timers,
 *    iothreads, the VM monitor, ioeventfd), none of which run here;
 *  - the host block backend (hw/block_if.c: liburing + worker threads), as
 *    a synchronous 1 MiB in-memory disk that completes each request inline
 *    through the request's own callback (virtio_blk_done). It supports
 *    discard as block_if.c does with "discard" in the drive options
 *    (VIRTIO_BLK_F_DISCARD offered, ranges validated like
 *    blockif_process_discard, the discarded bytes read back as zeroes).
 * The guest-facing code (virtio.c, virtio_block.c) is the real thing.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include "types.h"
#include "dm.h"
#include "vmmapi.h"
#include "pci_core.h"
#include "block_if.h"
#include "timer.h"
#include "iothread.h"
#include "monitor.h"

bool is_winvm = false;

void *paddr_guest2host(struct vmctx *ctx, uintptr_t gaddr, size_t len)
{
	if (ctx->lowmem > 0 && gaddr < ctx->lowmem && len <= ctx->lowmem &&
	    gaddr + len <= ctx->lowmem)
		return ctx->baseaddr + gaddr;
	return NULL;
}

int virtio_uses_msix(void) { return 0; }
int guest_cpu_num(void) { return 1; }

void output_log(uint8_t level, const char *fmt, ...)
{
	va_list args;

	if (!getenv("ACRN_FUZZ_LOG"))
		return;
	(void)level;
	va_start(args, fmt);
	vfprintf(stderr, fmt, args);
	va_end(args);
}

/* PCI core (hw/pci/core.c) */
int pci_emul_alloc_bar(struct pci_vdev *pdi, int idx, enum pcibar_type type, uint64_t size)
{
	(void)type;
	if (idx >= 0 && idx <= PCI_BARMAX) {
		pdi->bar[idx].type = type;
		pdi->bar[idx].size = size;
	}
	return 0;
}
int pci_emul_add_capability(struct pci_vdev *dev, u_char *capdata, int caplen)
{ (void)dev; (void)capdata; (void)caplen; return 0; }
int pci_emul_find_capability(struct pci_vdev *dev, uint8_t capid, int *p_capoff)
{ (void)dev; (void)capid; (void)p_capoff; return -1; }
int pci_emul_add_msicap(struct pci_vdev *pi, int msgnum) { (void)pi; (void)msgnum; return 0; }
int pci_emul_add_msixcap(struct pci_vdev *pi, int msgnum, int barnum)
{ (void)pi; (void)msgnum; (void)barnum; return -1; }
uint64_t pci_emul_msix_tread(struct pci_vdev *pi, uint64_t offset, int size)
{ (void)pi; (void)offset; (void)size; return 0; }
int pci_emul_msix_twrite(struct pci_vdev *pi, uint64_t offset, int size, uint64_t value)
{ (void)pi; (void)offset; (void)size; (void)value; return 0; }
void pci_generate_msi(struct pci_vdev *dev, int index) { (void)dev; (void)index; }
void pci_generate_msix(struct pci_vdev *dev, int index) { (void)dev; (void)index; }
void pci_lintr_assert(struct pci_vdev *dev) { (void)dev; }
void pci_lintr_deassert(struct pci_vdev *dev) { (void)dev; }
void pci_lintr_request(struct pci_vdev *pi) { (void)pi; }
int pci_msix_enabled(struct pci_vdev *pi) { (void)pi; return 0; }
int pci_msix_table_bar(struct pci_vdev *pi) { (void)pi; return -1; }
int pci_msix_pba_bar(struct pci_vdev *pi) { (void)pi; return -1; }
struct pci_vdev *pci_get_vdev_info(int slot) { (void)slot; return NULL; }

/* acrn-dm services (timer.c, iothread.c, monitor.c, vmmapi.c) */
int acrn_timer_init(struct acrn_timer *timer, void (*cb)(void *, uint64_t), void *param)
{ (void)timer; (void)cb; (void)param; return 0; }
void acrn_timer_deinit(struct acrn_timer *timer) { (void)timer; }
int acrn_timer_settime(struct acrn_timer *timer, const struct itimerspec *new_value)
{ (void)timer; (void)new_value; return 0; }
int iothread_add(struct iothread_ctx *ioctx_x, int fd, struct iothread_mevent *aevt)
{ (void)ioctx_x; (void)fd; (void)aevt; return -1; }
int iothread_del(struct iothread_ctx *ioctx_x, int fd) { (void)ioctx_x; (void)fd; return -1; }
struct iothread_ctx *iothread_create(struct iothreads_option *iothr_opt) { (void)iothr_opt; return NULL; }
void iothread_free_options(struct iothreads_option *iothr_opt) { (void)iothr_opt; }
int iothread_parse_options(char *str, struct iothreads_option *iothr_opt)
{ (void)str; (void)iothr_opt; return -1; }
int monitor_register_vm_ops(struct monitor_vm_ops *ops, void *arg, const char *name)
{ (void)ops; (void)arg; (void)name; return 0; }
int vm_ioeventfd(struct vmctx *ctx, struct acrn_ioeventfd *args) { (void)ctx; (void)args; return -1; }

/* Host block backend (hw/block_if.c): synchronous in-memory disk */
#define DISK_SIZE (1024 * 1024)
static uint8_t disk[DISK_SIZE];
static uint8_t wce = 1;
struct blockif_ctxt { int unused; };
static struct blockif_ctxt the_bc;

struct blockif_ctxt *blockif_open(const char *optstr, const char *ident, int queue_num,
				  struct iothreads_info *iothrds_info)
{ (void)optstr; (void)ident; (void)queue_num; (void)iothrds_info; return &the_bc; }
int blockif_close(struct blockif_ctxt *bc) { (void)bc; return 0; }
off_t blockif_size(struct blockif_ctxt *bc) { (void)bc; return DISK_SIZE; }
int blockif_sectsz(struct blockif_ctxt *bc) { (void)bc; return 512; }
void blockif_psectsz(struct blockif_ctxt *bc, int *size, int *off) { (void)bc; *size = 512; *off = 0; }
int blockif_is_ro(struct blockif_ctxt *bc) { (void)bc; return 0; }
#define MAX_DISCARD_SECTORS (DISK_SIZE / 512)
#define MAX_DISCARD_SEG 32
int blockif_candiscard(struct blockif_ctxt *bc) { (void)bc; return 1; }
int blockif_max_discard_sectors(struct blockif_ctxt *bc) { (void)bc; return MAX_DISCARD_SECTORS; }
int blockif_max_discard_seg(struct blockif_ctxt *bc) { (void)bc; return MAX_DISCARD_SEG; }
int blockif_discard_sector_alignment(struct blockif_ctxt *bc) { (void)bc; return 0; }
uint8_t blockif_get_wce(struct blockif_ctxt *bc) { (void)bc; return wce; }
void blockif_set_wce(struct blockif_ctxt *bc, uint8_t v) { (void)bc; wce = v; }
int blockif_flush_all(struct blockif_ctxt *bc) { (void)bc; return 0; }

static int disk_rw(struct blockif_req *br, int write)
{
	off_t off = br->offset;
	int i, err = 0;

	for (i = 0; i < br->iovcnt; i++) {
		size_t n = br->iov[i].iov_len;

		if (off < 0 || off > DISK_SIZE || n > (size_t)(DISK_SIZE - off)) {
			err = EINVAL;
			break;
		}
		if (write)
			memcpy(disk + off, br->iov[i].iov_base, n);
		else
			memcpy(br->iov[i].iov_base, disk + off, n);
		off += n;
	}
	br->resid = 0;
	br->callback(br, err);
	return 0;
}
int blockif_read(struct blockif_ctxt *bc, struct blockif_req *breq) { (void)bc; return disk_rw(breq, 0); }
int blockif_write(struct blockif_ctxt *bc, struct blockif_req *breq) { (void)bc; return disk_rw(breq, 1); }
int blockif_flush(struct blockif_ctxt *bc, struct blockif_req *breq)
{ (void)bc; breq->callback(breq, 0); return 0; }
/* virtio-blk discard: one iov holding struct virtio_blk_discard_write_zeroes
 * ranges, checked as block_if.c's discard_range_validate does */
struct discard_range { uint64_t sector; uint32_t num_sectors; uint32_t flags; };
int blockif_discard(struct blockif_ctxt *bc, struct blockif_req *breq)
{
	struct discard_range r;
	size_t i, n;
	int err = 0;

	(void)bc;
	if (breq->iovcnt != 1) {
		err = EINVAL;
		goto done;
	}
	n = breq->iov[0].iov_len / sizeof(r);
	if (n > MAX_DISCARD_SEG) {
		err = EINVAL;
		goto done;
	}
	for (i = 0; i < n; i++) {
		memcpy(&r, (uint8_t *)breq->iov[0].iov_base + i * sizeof(r), sizeof(r));
		if (r.num_sectors == 0 || r.num_sectors > MAX_DISCARD_SECTORS ||
		    r.sector > DISK_SIZE / 512 ||
		    r.num_sectors > DISK_SIZE / 512 - r.sector) {
			err = EINVAL;
			goto done;
		}
	}
	for (i = 0; i < n; i++) {
		memcpy(&r, (uint8_t *)breq->iov[0].iov_base + i * sizeof(r), sizeof(r));
		memset(disk + r.sector * 512, 0, (size_t)r.num_sectors * 512);
	}
	breq->resid = 0;
done:
	breq->callback(breq, err);
	return 0;
}
