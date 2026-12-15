/*
 * Known-answer tests for acrn-dm's --elf_file loader (sw_load_elf.c):
 * builds small ELF32 images, loads them through acrn_parse_elf() +
 * acrn_sw_load() into a fake guest RAM and checks what landed where.
 * Each case runs in a forked child, since sw_load_elf.c keeps file-static
 * state. Prints "PASS <name>" / "FAIL <name>"; mayhem/test.sh counts them.
 */
#include <elf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include "types.h"
#include "dm.h"
#include "vmmapi.h"
#include "sw_load.h"

#define LOWMEM (64UL * 1024 * 1024)
#define PAYLOAD "ACRN-ELF-PAYLOAD"

static struct vmctx ctx;
static char path[256];

static void write_image(int multiboot, int cls, uint32_t vaddr, uint32_t memsz)
{
	static unsigned char img[0x3000];
	Elf32_Ehdr *eh = (Elf32_Ehdr *)img;
	Elf32_Phdr *ph = (Elf32_Phdr *)(img + sizeof(*eh));
	FILE *fp;

	memset(img, 0, sizeof(img));
	memcpy(eh->e_ident, ELFMAG, SELFMAG);
	eh->e_ident[EI_CLASS] = cls;
	eh->e_entry = 0x100010;
	eh->e_phoff = sizeof(*eh);
	eh->e_phentsize = sizeof(*ph);
	eh->e_phnum = 1;
	ph->p_type = PT_LOAD;
	ph->p_offset = 0x2000;
	ph->p_vaddr = vaddr;
	ph->p_filesz = sizeof(PAYLOAD);
	ph->p_memsz = memsz;
	memcpy(img + 0x2000, PAYLOAD, sizeof(PAYLOAD));
	if (multiboot) {
		uint32_t mb[3] = { 0x1BADB002U, 1U << 1, 0 };
		mb[2] = -(mb[0] + mb[1]);
		memcpy(img + 0x100, mb, sizeof(mb));
	}
	fp = fopen(path, "wb");
	fwrite(img, 1, sizeof(img), fp);
	fclose(fp);
}

static int load(void)
{
	memset(&ctx, 0, sizeof(ctx));
	ctx.lowmem = LOWMEM;
	ctx.baseaddr = mmap(NULL, LOWMEM, PROT_READ | PROT_WRITE,
			    MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (ctx.baseaddr == MAP_FAILED || acrn_parse_elf(path) != 0)
		return -1;
	return acrn_sw_load(&ctx);
}

/* each case returns 1 on success; run in a child */
static int case_plain(void)
{
	write_image(0, ELFCLASS32, 0x100000, 0x1000);
	return load() == 0 &&
	       memcmp(ctx.baseaddr + 0x100000, PAYLOAD, sizeof(PAYLOAD)) == 0 &&
	       ctx.baseaddr[0x100000 + 0x800] == 0 &&
	       ctx.bsp_regs.vcpu_regs.rip == 0x100010 &&
	       ctx.bsp_regs.vcpu_regs.gprs.rax == 0x2BADB002U &&
	       ctx.bsp_regs.vcpu_regs.gprs.rbx == 0 &&
	       ctx.bsp_regs.vcpu_regs.gdt.base == LOWMEM - 64 * 1024;
}

static int case_multiboot(void)
{
	write_image(1, ELFCLASS32, 0x200000, 0x100);
	return load() == 0 &&
	       memcmp(ctx.baseaddr + 0x200000, PAYLOAD, sizeof(PAYLOAD)) == 0 &&
	       ctx.bsp_regs.vcpu_regs.gprs.rbx == 0x20000 &&
	       *(uint32_t *)(ctx.baseaddr + 0x20000) == 1U &&
	       *(uint32_t *)(ctx.baseaddr + 0x20008) == (LOWMEM - 64 * 1024) / 1024;
}

static int case_elf64_rejected(void)
{
	write_image(0, ELFCLASS64, 0x100000, 0x100);
	return load() == -1;
}

static int case_too_big_rejected(void)
{
	write_image(0, ELFCLASS32, LOWMEM - 0x100, 0x1000);
	return load() == -1;
}

static int case_not_elf_rejected(void)
{
	FILE *fp = fopen(path, "wb");

	fputs("this is not an ELF image at all", fp);
	fclose(fp);
	return load() == -1;
}

static int failed;

static void run(int (*fn)(void), const char *name)
{
	int st = 0;
	pid_t pid = fork();

	if (pid == 0)
		_exit(fn() ? 42 : 1);
	waitpid(pid, &st, 0);
	if (WIFEXITED(st) && WEXITSTATUS(st) == 42) {
		printf("PASS %s\n", name);
	} else {
		printf("FAIL %s\n", name);
		failed++;
	}
}

int main(void)
{
	const char *tmp = getenv("TMPDIR");
	int fd;

	snprintf(path, sizeof(path), "%s/elfselftestXXXXXX", tmp ? tmp : "/tmp");
	fd = mkstemp(path);
	if (fd < 0)
		return 2;
	close(fd);
	run(case_plain, "elf_load_plain");
	run(case_multiboot, "elf_load_multiboot");
	run(case_elf64_rejected, "elf_reject_elf64");
	run(case_too_big_rejected, "elf_reject_too_big");
	run(case_not_elf_rejected, "elf_reject_not_elf");
	unlink(path);
	printf("DONE failed=%d\n", failed);
	return failed ? 1 : 0;
}
