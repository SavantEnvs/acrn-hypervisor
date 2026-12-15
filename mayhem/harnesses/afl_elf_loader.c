/*
 * AFL file-input harness: acrn-dm's ELF / multiboot guest image loader
 * (--elf_file, devicemodel/core/sw_load_elf.c). Mirrors acrn-dm main():
 * acrn_parse_elf(path) on the option, then acrn_sw_load(ctx) once the VM's
 * guest RAM is mapped. Guest RAM is an anonymous mapping standing in for the
 * HSM-mapped memory (ctx->baseaddr / ctx->lowmem, as vm_setup_memory sets
 * them). sw_load_elf.c keeps a file-static "multiboot_image" flag that is
 * never reset, so each input runs in its own process (AFL fork server).
 */
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include "types.h"
#include "dm.h"
#include "vmmapi.h"
#include "sw_load.h"

#define GUEST_LOWMEM (64UL * 1024 * 1024)

int main(int argc, char **argv)
{
	struct vmctx ctx;

	if (argc < 2) {
		fprintf(stderr, "usage: %s <elf image>\n", argv[0]);
		return 2;
	}
	memset(&ctx, 0, sizeof(ctx));
	ctx.lowmem = GUEST_LOWMEM;
	ctx.lowmem_limit = GUEST_LOWMEM;
	ctx.baseaddr = mmap(NULL, GUEST_LOWMEM, PROT_READ | PROT_WRITE,
			    MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (ctx.baseaddr == MAP_FAILED)
		return 2;
	if (acrn_parse_elf(argv[1]) != 0)
		return 1;
	return acrn_sw_load(&ctx) == 0 ? 0 : 1;
}
