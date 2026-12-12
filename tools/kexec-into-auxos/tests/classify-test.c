// SPDX-License-Identifier: GPL-2.0
/* Host checks for the full-memory scan's decisions (kexec-into-auxos-classify.h). */
#include <stdbool.h>
#include <stdio.h>
#include "kexec-into-auxos-classify.h"

static int failed;

static void check(bool ok, const char *name)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
	failed |= !ok;
}

int main(void)
{
	/* a page-cache folio held by its cache and one mapping */
	struct fm_folio_state file = { .lru = true, .has_mapping = true, .nr_pages = 1,
				       .mapcount = 1, .refcount = 2 };
	/* a tmpfs folio held by its cache and one mapping */
	struct fm_folio_state shmem = { .lru = true, .swapbacked = true, .has_mapping = true,
					.nr_pages = 1, .mapcount = 1, .refcount = 2 };
	/* a process's private folio, mapped once */
	struct fm_folio_state anon = { .lru = true, .swapbacked = true, .anon = true,
				       .nr_pages = 1, .mapcount = 1, .refcount = 1 };
	struct fm_folio_state s;

	check(fm_file_quiet(&file), "a file folio only its cache and mapping hold is quiet");
	s = file, s.refcount++;
	check(!fm_file_quiet(&s), "a pinned file folio is not quiet");
	s = file, s.writeback = true;
	check(!fm_file_quiet(&s), "a file folio under writeback is not quiet");
	check(fm_anon_quiet(&anon), "an anonymous folio only its mapping holds is quiet");
	s = anon, s.writeback = true;
	check(!fm_anon_quiet(&s), "an anonymous folio under writeback (swap-out) is not quiet");
	check(fm_shmem_quiet(&shmem), "a clean shmem folio only its cache and mapping hold is quiet");
	s = shmem, s.dirty = true;
	check(fm_shmem_quiet(&s), "a dirty shmem folio only its cache and mapping hold is quiet");
	s = shmem, s.dirty = true, s.writeback = true;
	check(!fm_shmem_quiet(&s), "a shmem folio under writeback is not quiet");
	s = shmem, s.dirty = true, s.swapcache = true;
	check(!fm_shmem_quiet(&s), "a shmem folio in the swap cache is not quiet");
	s = shmem, s.refcount++;
	check(!fm_shmem_quiet(&s), "a pinned shmem folio is not quiet");

	check(!fm_reserved_usable(false, false, false),
	      "a reserved page no tree names and the kernel does not own stays unusable");
	check(fm_reserved_usable(false, true, false), "a reserved page of the kernel image is usable");
	check(fm_reserved_usable(false, false, true), "a reserved page behind struct pages is usable");
	check(!fm_reserved_usable(true, true, true), "a reserved page a tree names stays unusable");
	return failed;
}
