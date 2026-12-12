// SPDX-License-Identifier: GPL-2.0
/*
 * ksym-insmod MODULE [PARAMS]: load a module whose undefined symbols are
 * bound to their /proc/kallsyms addresses, as KernelSU's ksud insmod does.
 * Each SHN_UNDEF symbol becomes SHN_ABS with the kernel's address, so the
 * kernel neither resolves it nor checks its CRC; non-exported functions can
 * be called. Needs root and kptr_restrict 0 (it sets it).
 */
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

struct ksym {
	char *name;
	unsigned long long addr;
};

static struct ksym *syms;
static size_t nsyms;

static int load_kallsyms(void)
{
	FILE *f = fopen("/proc/kallsyms", "r");
	char line[512];
	size_t cap = 0;

	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f)) {
		unsigned long long a;
		char type, name[256];

		/* module symbols carry a [module] suffix: only the kernel's are wanted */
		if (strchr(line, '['))
			continue;
		if (sscanf(line, "%llx %c %255s", &a, &type, name) != 3 || !a)
			continue;
		if (nsyms == cap) {
			cap = cap ? cap * 2 : 65536;
			syms = realloc(syms, cap * sizeof(*syms));
			if (!syms)
				return -1;
		}
		syms[nsyms].name = strdup(name);
		syms[nsyms].addr = a;
		nsyms++;
	}
	fclose(f);
	return 0;
}

static unsigned long long lookup(const char *name)
{
	for (size_t i = 0; i < nsyms; i++)
		if (!strcmp(syms[i].name, name))
			return syms[i].addr;
	return 0;
}

int main(int argc, char **argv)
{
	const char *params = argc > 2 ? argv[2] : "";
	struct stat st;
	unsigned char *buf;
	Elf64_Ehdr *eh;
	Elf64_Shdr *sh;
	int fd, missing = 0;

	if (argc < 2) {
		fprintf(stderr, "usage: %s MODULE [PARAMS]\n", argv[0]);
		return 2;
	}
	fd = open("/proc/sys/kernel/kptr_restrict", O_WRONLY);
	if (fd >= 0) {
		(void)!write(fd, "0", 1);
		close(fd);
	}
	if (load_kallsyms() || !nsyms) {
		fputs("cannot read /proc/kallsyms\n", stderr);
		return 1;
	}
	fd = open(argv[1], O_RDONLY);
	if (fd < 0 || fstat(fd, &st) || !(buf = malloc(st.st_size)) ||
	    read(fd, buf, st.st_size) != st.st_size) {
		perror(argv[1]);
		return 1;
	}
	close(fd);
	eh = (Elf64_Ehdr *)buf;
	if (memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_ident[EI_CLASS] != ELFCLASS64) {
		fputs("not an ELF64 module\n", stderr);
		return 1;
	}
	sh = (Elf64_Shdr *)(buf + eh->e_shoff);
	for (int i = 0; i < eh->e_shnum; i++) {
		Elf64_Sym *sym;
		const char *str;
		size_t n;

		if (sh[i].sh_type != SHT_SYMTAB)
			continue;
		sym = (Elf64_Sym *)(buf + sh[i].sh_offset);
		str = (const char *)(buf + sh[sh[i].sh_link].sh_offset);
		n = sh[i].sh_size / sizeof(*sym);
		for (size_t k = 1; k < n; k++) {
			unsigned long long a;

			if (sym[k].st_shndx != SHN_UNDEF || !sym[k].st_name)
				continue;
			a = lookup(str + sym[k].st_name);
			if (!a) {
				fprintf(stderr, "unresolved: %s\n", str + sym[k].st_name);
				missing++;
				continue;
			}
			sym[k].st_shndx = SHN_ABS;
			sym[k].st_value = a;
		}
	}
	if (missing)
		return 1;
	if (syscall(SYS_init_module, buf, st.st_size, params)) {
		fprintf(stderr, "init_module: %s\n", strerror(errno));
		return 1;
	}
	printf("loaded %s (%zu kernel symbols read)\n", argv[1], nsyms);
	return 0;
}
