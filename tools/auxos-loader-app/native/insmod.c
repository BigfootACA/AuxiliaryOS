// SPDX-License-Identifier: GPL-2.0
/*
 * akl_insmod: load a module whose undefined symbols are bound to their
 * /proc/kallsyms addresses, as KernelSU's ksud insmod does. Each SHN_UNDEF
 * symbol becomes SHN_ABS with the kernel's address, so the kernel neither
 * resolves it nor checks its CRC, and non-exported functions can be called.
 * One build of the module then loads on every kernel of its GKI generation.
 *
 * From utils/android-kexec/ksym-insmod.c, with the symbol table sorted and
 * searched instead of scanned. Reads /proc/kallsyms with the caller's existing
 * CAP_SYSLOG. A kptr_restrict of 2 hides the addresses from everybody: it is
 * 1 while kallsyms is read, and 2 again before anything else happens.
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
#include <sys/types.h>
#include <unistd.h>
#include "akl-internal.h"
#include "kexec-into-auxos-policy.h"

static const char *live_kallsyms_path(void)
{
#ifdef AKL_HOST_TEST
	const char *fixture = getenv("AKL_TEST_LIVE_KALLSYMS");

	if (fixture && *fixture)
		return fixture;
#endif
	return "/proc/kallsyms";
}

static const char *kptr_restrict_path(void)
{
#ifdef AKL_HOST_TEST
	const char *fixture = getenv("AKL_TEST_KPTR_RESTRICT");

	if (fixture && *fixture)
		return fixture;
#endif
	return "/proc/sys/kernel/kptr_restrict";
}

static int write_kptr_restrict(int fd, char value)
{
	ssize_t n;

#ifdef AKL_HOST_TEST
	const char *refused = getenv("AKL_TEST_KPTR_REFUSE");

	if (refused && *refused == value)
		return -EIO;
#endif
	do n = pwrite(fd, &value, 1, 0);
	while (n < 0 && errno == EINTR);
	if (n < 0)
		return -errno;
	return n == 1 ? 0 : -EIO;
}

/*
 * Wait for any other loader, ksym-insmod too, to finish with kptr_restrict:
 * its restore would hide the addresses from us halfway. Closing the
 * descriptor lets the next one in. Without a lock the load goes on as is.
 */
static int lock_kptr_restrict(void)
{
	int fd = akl_open_system_regular(kptr_restrict_path(), O_RDONLY);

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
	fd = akl_open_system_regular(kptr_restrict_path(), O_WRONLY);
	if (fd < 0)
		return -1;
	if (write_kptr_restrict(fd, '1')) {
		close(fd);
		return -1;
	}
	return fd;
}

#ifdef AKL_HOST_TEST
/* what a test wants to see or to happen while kallsyms is being read */
static void test_during_read(void)
{
	const char *seen = getenv("AKL_TEST_KPTR_SEEN");
	char value = 0;
	int fd;

	if (seen && *seen) {
		fd = open(kptr_restrict_path(), O_RDONLY | O_CLOEXEC);
		if (fd >= 0) {
			(void)!read(fd, &value, 1);
			close(fd);
		}
		fd = open(seen, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
		if (fd >= 0) {
			(void)!write(fd, &value, 1);
			close(fd);
		}
	}
	if (getenv("AKL_TEST_KPTR_SIGNAL"))
		raise(SIGTERM);
}
#endif

struct ksym {
	char *name;
	unsigned long long addr;
	size_t order;	/* its line in kallsyms: the first of equal names wins */
};

struct ksyms {
	struct ksym *v;
	size_t n, cap;
};

static int cmp_name(const void *a, const void *b)
{
	return strcmp(((const struct ksym *)a)->name, ((const struct ksym *)b)->name);
}

static int cmp_ksym(const void *a, const void *b)
{
	const struct ksym *x = a, *y = b;
	int r = strcmp(x->name, y->name);

	if (r)
		return r;
	return x->order < y->order ? -1 : x->order > y->order;
}

static void free_ksyms(struct ksyms *s)
{
	for (size_t i = 0; i < s->n; i++)
		free(s->v[i].name);
	free(s->v);
}

static int load_kallsyms(const char *path, struct ksyms *s, uid_t owner)
{
	int fd = akl_open_regular(path, O_RDONLY, owner);
	FILE *f;
	char line[512];

	if (fd < 0)
		return -1;
	f = fdopen(fd, "r");
	if (!f) {
		close(fd);
		return -1;
	}
	while (fgets(line, sizeof(line), f)) {
		unsigned long long a;
		char type, name[256];

		/* module symbols carry a [module] suffix: only the kernel's are wanted */
		if (strchr(line, '['))
			continue;
		if (sscanf(line, "%llx %c %255s", &a, &type, name) != 3 || !a)
			continue;
		if (s->n == s->cap) {
			size_t cap = s->cap ? s->cap * 2 : 65536;
			struct ksym *v = realloc(s->v, cap * sizeof(*v));

			if (!v) {
				fclose(f);
				return -1;
			}
			s->v = v;
			s->cap = cap;
		}
		s->v[s->n].name = strdup(name);
		if (!s->v[s->n].name) {
			fclose(f);
			return -1;
		}
		s->v[s->n].addr = a;
		s->v[s->n].order = s->n;
		s->n++;
	}
	fclose(f);
	qsort(s->v, s->n, sizeof(*s->v), cmp_ksym);
	return 0;
}

/*
 * Read the running kernel's own kallsyms. This thread takes no signal until
 * kptr_restrict is back. SIGKILL, or a signal that another thread takes, can
 * still end the process with the value lowered.
 */
static int load_live_kallsyms(struct ksyms *s, akl_log_fn log, void *ctx)
{
	sigset_t all, before;
	int lock, fd, r, restore = 0;

	lock = lock_kptr_restrict();
	sigfillset(&all);
	r = pthread_sigmask(SIG_SETMASK, &all, &before);
	if (r) {
		akl_logf(log, ctx, AKL_ERROR, "cannot hold back signals: %s", strerror(r));
		if (lock >= 0)
			close(lock);
		return -1;
	}
	fd = lower_kptr_restrict(lock);
#ifdef AKL_HOST_TEST
	test_during_read();
#endif
	r = load_kallsyms(live_kallsyms_path(), s, akl_system_owner());
	if (fd >= 0) {
		restore = write_kptr_restrict(fd, '2');
		close(fd);
	}
	if (lock >= 0)
		close(lock);
	pthread_sigmask(SIG_SETMASK, &before, NULL);
	if (restore) {
		akl_logf(log, ctx, AKL_ERROR, "cannot set kptr_restrict back to 2: %s",
			 strerror(-restore));
		return -1;
	}
	return r;
}

static unsigned long long lookup(const struct ksyms *s, const char *name)
{
	struct ksym key = { (char *)name, 0, 0 };
	struct ksym *hit = bsearch(&key, s->v, s->n, sizeof(*s->v), cmp_name);

	if (!hit)
		return 0;
	/* the first in kallsyms order, as the linear scan found */
	while (hit > s->v && !strcmp(hit[-1].name, name))
		hit--;
	return hit->addr;
}

/* [offset, offset + size) lies inside a file of len bytes, without overflow */
static bool in_file(uint64_t offset, uint64_t size, size_t len)
{
	return offset <= len && size <= len - offset;
}

int akl_insmod(const char *module, const char *params, const char *kallsyms,
	       uid_t owner, const char *expected_sha256, akl_log_fn log, void *ctx)
{
	struct ksyms syms = { 0 };
	unsigned char *buf = NULL;
	uint8_t digest[32];
	size_t len = 0;
	int missing = 0, r, ret = AKL_FAIL;
	Elf64_Ehdr *eh;
	Elf64_Shdr *sh;

	if (!module) {
		akl_logf(log, ctx, AKL_ERROR, "no module given");
		return AKL_USAGE;
	}
	if (!expected_sha256 || !akl_hex_is_sha256(expected_sha256)) {
		akl_logf(log, ctx, AKL_ERROR, "missing or invalid module digest metadata");
		return AKL_USAGE;
	}
#ifdef AKL_HOST_TEST
	/* host tests only: a fixture stands in for /proc/kallsyms */
	if (!kallsyms)
		kallsyms = getenv("AKL_TEST_KALLSYMS");
#endif
	if (kallsyms)
		r = load_kallsyms(kallsyms, &syms, akl_system_owner());
	else
		r = load_live_kallsyms(&syms, log, ctx);
	if (r || !syms.n) {
		akl_logf(log, ctx, AKL_ERROR, "cannot read /proc/kallsyms");
		goto out;
	}
	if (!expected_sha256 || !akl_hex_is_sha256(expected_sha256)) {
		akl_logf(log, ctx, AKL_ERROR, "module digest metadata is missing or invalid");
		ret = AKL_USAGE;
		goto out;
	}
	r = akl_read_file(module, (void **)&buf, &len, owner ? owner : geteuid());
	if (r) {
		akl_logf(log, ctx, AKL_ERROR, "%s: unreadable owned file: %s", module,
			 strerror(-r));
		goto out;
	}
	if (akl_verify_sha256(buf, len, expected_sha256)) {
		akl_logf(log, ctx, AKL_ERROR, "%s: sha256 mismatch", module);
		goto out;
	}
	if (akl_sha256(buf, len, digest)) {
		akl_logf(log, ctx, AKL_ERROR, "%s: cannot calculate sha256", module);
		goto out;
	}
	if (kexec_auxos_bad_cmdline(params ? params : "")) {
		akl_logf(log, ctx, AKL_ERROR,
			 "module parameters contain debug/verbose or invalid loglevel");
		ret = AKL_USAGE;
		goto out;
	}
	eh = (Elf64_Ehdr *)buf;
	if (len < sizeof(*eh) || memcmp(eh->e_ident, ELFMAG, SELFMAG) ||
	    eh->e_ident[EI_CLASS] != ELFCLASS64 ||
	    !in_file(eh->e_shoff, (uint64_t)eh->e_shnum * sizeof(Elf64_Shdr), len) ||
	    eh->e_shoff % _Alignof(Elf64_Shdr)) {
		akl_logf(log, ctx, AKL_ERROR, "not an ELF64 module");
		goto out;
	}
	sh = (Elf64_Shdr *)(buf + eh->e_shoff);
	for (int i = 0; i < eh->e_shnum; i++) {
		Elf64_Sym *sym;
		const char *str;
		size_t n, str_size;

		if (sh[i].sh_type != SHT_SYMTAB)
			continue;
		if (sh[i].sh_link >= eh->e_shnum ||
		    !in_file(sh[i].sh_offset, sh[i].sh_size, len) ||
		    sh[i].sh_offset % _Alignof(Elf64_Sym) ||
		    !in_file(sh[sh[i].sh_link].sh_offset, sh[sh[i].sh_link].sh_size, len)) {
			akl_logf(log, ctx, AKL_ERROR, "a symbol table runs past the file");
			goto out;
		}
		sym = (Elf64_Sym *)(buf + sh[i].sh_offset);
		str = (const char *)(buf + sh[sh[i].sh_link].sh_offset);
		str_size = sh[sh[i].sh_link].sh_size;
		n = sh[i].sh_size / sizeof(*sym);
		for (size_t k = 1; k < n; k++) {
			unsigned long long a;

			if (sym[k].st_shndx != SHN_UNDEF || !sym[k].st_name)
				continue;
			/* the name starts and ends inside the string table */
			if (sym[k].st_name >= str_size ||
			    !memchr(str + sym[k].st_name, 0, str_size - sym[k].st_name)) {
				akl_logf(log, ctx, AKL_ERROR, "a symbol name runs past its string table");
				goto out;
			}
			a = lookup(&syms, str + sym[k].st_name);
			if (!a) {
				akl_logf(log, ctx, AKL_ERROR, "unresolved: %s", str + sym[k].st_name);
				missing++;
				continue;
			}
			sym[k].st_shndx = SHN_ABS;
			sym[k].st_value = a;
		}
	}
	if (missing)
		goto out;
	if (syscall(SYS_init_module, buf, len, params ? params : "")) {
		akl_logf(log, ctx, AKL_ERROR, "init_module: %s", strerror(errno));
		goto out;
	}
	akl_logf(log, ctx, AKL_INFO, "loaded %s (%zu kernel symbols read)", module, syms.n);
	ret = AKL_OK;
out:
	free(buf);
	free_ksyms(&syms);
	return ret;
}
