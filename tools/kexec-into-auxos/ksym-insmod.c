// SPDX-License-Identifier: GPL-2.0
/*
 * ksym-insmod MODULE [PARAMS]: load a module whose undefined symbols are
 * bound to their /proc/kallsyms addresses, as KernelSU's ksud insmod does.
 * Each SHN_UNDEF symbol becomes SHN_ABS with the kernel's address, so the
 * kernel neither resolves it nor checks its CRC; non-exported functions can
 * be called. Needs root with CAP_SYSLOG. A kptr_restrict of 2 hides the
 * addresses from everybody: it is 1 while kallsyms is read, and 2 again
 * before anything else happens.
 */
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

struct ksym {
	char *name;
	unsigned long long addr;
};

static const char kptr_restrict[] = "/proc/sys/kernel/kptr_restrict";
static struct ksym *syms;
static size_t nsyms;

static int open_regular(const char *path, int flags)
{
	struct stat st;
	int fd = open(path, flags | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);

	if (fd < 0)
		return -errno;
	if (fstat(fd, &st) < 0) {
		int r = -errno;

		close(fd);
		return r;
	}
	if (!S_ISREG(st.st_mode)) {
		close(fd);
		return -EINVAL;
	}
	return fd;
}

static bool in_file(uint64_t offset, uint64_t size, size_t len)
{
	return offset <= len && size <= len - offset;
}

static int load_kallsyms(void)
{
	int fd = open_regular("/proc/kallsyms", O_RDONLY);
	FILE *f;
	char line[512];
	size_t cap = 0;

	if (fd < 0)
		return fd;
	f = fdopen(fd, "r");
	if (!f) {
		int r = -errno;

		close(fd);
		return r;
	}
	while (fgets(line, sizeof(line), f)) {
		unsigned long long a;
		char type, name[256];

		/* module symbols carry a [module] suffix: only the kernel's are wanted */
		if (strchr(line, '['))
			continue;
		if (sscanf(line, "%llx %c %255s", &a, &type, name) != 3 || !a)
			continue;
		if (nsyms == cap) {
			struct ksym *next;

			cap = cap ? cap * 2 : 65536;
			next = realloc(syms, cap * sizeof(*syms));
			if (!next) {
				fclose(f);
				return -ENOMEM;
			}
			syms = next;
		}
		syms[nsyms].name = strdup(name);
		if (!syms[nsyms].name) {
			fclose(f);
			return -ENOMEM;
		}
		syms[nsyms].addr = a;
		nsyms++;
	}
	fclose(f);
	return 0;
}

static int write_kptr_restrict(int fd, char value)
{
	ssize_t n;

	do n = pwrite(fd, &value, 1, 0);
	while (n < 0 && errno == EINTR);
	if (n < 0)
		return -errno;
	return n == 1 ? 0 : -EIO;
}

/*
 * Wait for any other loader, the app's too, to finish with kptr_restrict:
 * its restore would hide the addresses from us halfway. Closing the
 * descriptor lets the next one in. Without a lock the load goes on as is.
 */
static int lock_kptr_restrict(void)
{
	int fd = open_regular(kptr_restrict, O_RDONLY);

	if (fd >= 0)
		(void)!flock(fd, LOCK_EX);
	return fd;
}

/*
 * Set a kptr_restrict of 2 to 1, the value that shows the addresses to
 * CAP_SYSLOG only. Returns the descriptor that puts it back, or -1 with
 * nothing changed: any other value is left alone.
 */
static int lower_kptr_restrict(int lock)
{
	char old[8];
	ssize_t n;
	int fd;

	if (lock < 0)
		return -1;
	n = pread(lock, old, sizeof(old), 0);
	if (n < 1 || old[0] != '2' || (n > 1 && old[1] != '\n'))
		return -1;
	fd = open_regular(kptr_restrict, O_WRONLY);
	if (fd < 0)
		return -1;
	if (write_kptr_restrict(fd, '1')) {
		close(fd);
		return -1;
	}
	return fd;
}

/*
 * Read kallsyms. Signals wait until kptr_restrict is back; only SIGKILL can
 * still end the process with the value lowered.
 */
static int load_live_kallsyms(void)
{
	sigset_t all, before;
	int lock, fd, r, restore = 0;

	lock = lock_kptr_restrict();
	sigfillset(&all);
	if (sigprocmask(SIG_SETMASK, &all, &before)) {
		r = -errno;
		if (lock >= 0)
			close(lock);
		return r;
	}
	fd = lower_kptr_restrict(lock);
	r = load_kallsyms();
	if (fd >= 0) {
		restore = write_kptr_restrict(fd, '2');
		close(fd);
	}
	if (lock >= 0)
		close(lock);
	sigprocmask(SIG_SETMASK, &before, NULL);
	if (restore) {
		fprintf(stderr, "cannot set kptr_restrict back to 2: %s\n", strerror(-restore));
		return restore;
	}
	return r;
}

static unsigned long long lookup(const char *name)
{
	for (size_t i = 0; i < nsyms; i++)
		if (!strcmp(syms[i].name, name))
			return syms[i].addr;
	return 0;
}

static int load_module(const char *path, const char *params)
{
	struct stat st;
	unsigned char *buf;
	Elf64_Ehdr *eh;
	Elf64_Shdr *sh;
	size_t len, got = 0;
	ssize_t n;
	int fd = open_regular(path, O_RDONLY), missing = 0;

	if (fd < 0) {
		fprintf(stderr, "%s: %s\n", path, strerror(-fd));
		return 1;
	}
	if (fstat(fd, &st) < 0 || st.st_size < (off_t)sizeof(*eh) ||
	    (uintmax_t)st.st_size > SIZE_MAX) {
		fputs("module is not a complete ELF64 file\n", stderr);
		close(fd);
		return 1;
	}
	len = st.st_size;
	buf = malloc(len);
	if (!buf) {
		close(fd);
		return 1;
	}
	while (got < len) {
		n = read(fd, buf + got, len - got);
		if (n > 0) {
			got += n;
			continue;
		}
		if (n < 0 && errno == EINTR)
			continue;
		fputs("cannot read complete module\n", stderr);
		close(fd);
		free(buf);
		return 1;
	}
	close(fd);
	eh = (Elf64_Ehdr *)buf;
	if (memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_ident[EI_CLASS] != ELFCLASS64 ||
	    eh->e_ident[EI_DATA] != ELFDATA2LSB || eh->e_machine != EM_AARCH64 ||
	    eh->e_type != ET_REL || eh->e_shentsize != sizeof(*sh) || !eh->e_shnum ||
	    (eh->e_shoff & (__alignof__(*sh) - 1)) ||
	    !in_file(eh->e_shoff, (uint64_t)eh->e_shnum * sizeof(*sh), len)) {
		fputs("not a bounded arm64 ELF64 module\n", stderr);
		free(buf);
		return 1;
	}
	sh = (Elf64_Shdr *)(buf + eh->e_shoff);
	for (int i = 0; i < eh->e_shnum; i++) {
		Elf64_Shdr *symtab = &sh[i];
		Elf64_Shdr *strtab;
		Elf64_Sym *sym;
		size_t count;

		if (symtab->sh_type != SHT_SYMTAB)
			continue;
		if (symtab->sh_link >= eh->e_shnum || symtab->sh_entsize != sizeof(*sym) ||
		    (symtab->sh_offset & (__alignof__(*sym) - 1)) ||
		    symtab->sh_size % sizeof(*sym) || !in_file(symtab->sh_offset, symtab->sh_size, len)) {
			fputs("invalid module symbol table\n", stderr);
			free(buf);
			return 1;
		}
		strtab = &sh[symtab->sh_link];
		if (strtab->sh_type != SHT_STRTAB || !in_file(strtab->sh_offset, strtab->sh_size, len)) {
			fputs("invalid module symbol names\n", stderr);
			free(buf);
			return 1;
		}
		sym = (Elf64_Sym *)(buf + symtab->sh_offset);
		count = symtab->sh_size / sizeof(*sym);
		for (size_t k = 1; k < count; k++) {
			const char *name;
			unsigned long long addr;

			if (sym[k].st_shndx != SHN_UNDEF || !sym[k].st_name)
				continue;
			if (sym[k].st_name >= strtab->sh_size) {
				fputs("module symbol name is out of bounds\n", stderr);
				free(buf);
				return 1;
			}
			name = (const char *)buf + strtab->sh_offset + sym[k].st_name;
			if (!memchr(name, 0, strtab->sh_size - sym[k].st_name)) {
				fputs("module symbol name is unterminated\n", stderr);
				free(buf);
				return 1;
			}
			addr = lookup(name);
			if (!addr) {
				fprintf(stderr, "unresolved: %s\n", name);
				missing++;
				continue;
			}
			sym[k].st_shndx = SHN_ABS;
			sym[k].st_value = addr;
		}
	}
	if (missing) {
		free(buf);
		return 1;
	}
	if (syscall(SYS_init_module, buf, len, params)) {
		fprintf(stderr, "init_module: %s\n", strerror(errno));
		free(buf);
		return 1;
	}
	printf("loaded %s (%zu kernel symbols read)\n", path, nsyms);
	free(buf);
	return 0;
}

int main(int argc, char **argv)
{
	const char *params = argc > 2 ? argv[2] : "";
	int r;

	if (argc < 2) {
		fprintf(stderr, "usage: %s MODULE [PARAMS]\n", argv[0]);
		return 2;
	}
	r = load_live_kallsyms();
	if (r || !nsyms) {
		fputs("cannot read /proc/kallsyms\n", stderr);
		return 1;
	}
	return load_module(argv[1], params);
}
