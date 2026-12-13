/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The page decisions of the full-memory scan, apart from the kernel's types
 * so that tests/host-test.sh can build them too: the module fills a
 * fm_folio_state from a folio and asks whether it is quiet.
 */
#ifndef KEXEC_INTO_AUXOS_CLASSIFY_H
#define KEXEC_INTO_AUXOS_CLASSIFY_H

struct fm_folio_state {
	bool lru, swapbacked, anon, swapcache, unevictable, mlocked;
	bool has_mapping, has_private, dirty, writeback;
	long nr_pages, mapcount, refcount;
};

/*
 * A folio under writeback is still the source of an I/O the old kernel
 * started (a block device, or zram's compression), so it is never quiet.
 */
static inline bool fm_file_quiet(const struct fm_folio_state *s)
{
	if (!s->lru || s->swapbacked || s->unevictable || s->mlocked || !s->has_mapping ||
	    s->writeback)
		return false;
	return s->refcount == s->nr_pages + s->mapcount + (s->has_private ? 1 : 0);
}

/*
 * A shmem (tmpfs, memfd) folio only its cache and its mappings hold. Dirty
 * is fine: tmpfs has no backing store, so nearly every such folio is dirty,
 * and the scan runs with the other CPUs down and IRQs off, where no new
 * writeback can start. One under writeback, or in the swap cache (its swap
 * I/O may still be queued), is left out.
 */
static inline bool fm_shmem_quiet(const struct fm_folio_state *s)
{
	if (!s->lru || !s->swapbacked || s->anon || s->swapcache || s->unevictable ||
	    s->mlocked || !s->has_mapping || s->writeback)
		return false;
	return s->refcount == s->nr_pages + s->mapcount + (s->has_private ? 1 : 0);
}

/* A process's private folio only its mappings (and the swap cache) hold. */
static inline bool fm_anon_quiet(const struct fm_folio_state *s)
{
	long expected = s->mapcount + (s->swapcache ? s->nr_pages : 0);

	if (!s->lru || !s->anon || s->unevictable || s->mlocked || s->writeback)
		return false;
	return s->refcount == expected;
}

/*
 * A PageReserved page is AuxOS's only when it is provably the old kernel's
 * own: its image or the memory behind its struct page array. Either tree
 * naming it keeps it, and anything else (memblock allocations, firmware
 * memory, early tables) stays unusable: PageReserved proves neither who
 * owns a page nor that no device still reaches it.
 */
static inline bool fm_reserved_usable(bool named_by_a_tree, bool image, bool memmap)
{
	return !named_by_a_tree && (image || memmap);
}

#endif
