/*
 * Link shim for the acrn-dm loader harness: the globals acrn-dm's main.c
 * owns, and stubs for the parts of acrn-dm that sw_load_common.c references
 * but that are not linked in (vSBL/OVMF loaders, GPU/vSSRAM reservations,
 * the logger linker set). None of these are reached on the --elf_file path:
 * vsbl_file_name/kernel_file_name stay NULL and ovmf_loaded false.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

struct vmctx;

char *vsbl_file_name;
char *kernel_file_name;
char *elf_file_name;
bool ovmf_loaded = false;

int acrn_sw_load_vsbl(struct vmctx *ctx) { (void)ctx; return -1; }
int acrn_sw_load_ovmf(struct vmctx *ctx) { (void)ctx; return -1; }
int acrn_sw_load_bzimage(struct vmctx *ctx) { (void)ctx; return -1; }
uint32_t get_gpu_rsvmem_base_gpa(void) { return 0; }
uint32_t get_gpu_rsvmem_size(void) { return 0; }
uint64_t get_vssram_gpa_base(void) { return 0; }
uint64_t get_vssram_size(void) { return 0; }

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
