/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_MM_SELFTEST_PRIVATE_H
#define KERNEL_TESTS_MM_SELFTEST_PRIVATE_H

#define TAG "mm-test"
#include <defines.h>
#include <kernel/tests/selftest.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <list.h>
#include <hashmap.h>
#include <readable.h>
#include <kernel/core/log.h>
#include <kernel/core/kernel.h>
#include <kernel/time/timer.h>
#include <kernel/mm/memory.h>
#include <kernel/mm/hotplug.h>
#include <kernel/task/context.h>
#include <kernel/task/sync.h>
#include <kernel/mm/page.h>
#include <kernel/mm/fault.h>
#include <kernel/core/spinlock.h>
#include <kernel/core/irq.h>
#include <kernel/fs/filesystem.h>
#include <kernel/mm/vma.h>
#include <kernel/mm/mempolicy.h>
#include <kernel/mm/notifier.h>
#include <kernel/task/fd.h>
#include <kernel/task/syscall.h>
#include <kernel/task/task.h>
#include <kernel/mm/oom.h>
#include <kernel/mm/swap.h>
#include <kernel/mm/memtest.h>
#include <mmu.h>

static inline void mm_test_attach(task*current,mm_struct*mm){
	uintn_t flags=irq_save();
	current->mm=mm;
	if(mm)mm_activate(mm);
	else mm_deactivate();
	irq_restore(flags);
}

extern size_t mm_passed;
extern size_t mm_failed;
extern void mm_check(bool ok,const char*what);
extern bool test_block_isolate(page*block,unsigned int order);
extern bool test_block_returned(page*block,unsigned int order);
extern bool test_block_release(page*block,unsigned int order);
#define passed mm_passed
#define failed mm_failed
#define check mm_check
extern void test_align(void);
extern void test_alloc(void);
extern void test_buddy_merge(void);
extern void test_exit_releases_mm(void);
extern void test_file_mapping_invalidation(void);
extern void test_file_mapping_fork_invalidation(void);
extern void test_managed_file_mapping(void);
extern void test_readonly_shared_managed_file(void);
extern void test_direct_write_publication_race(void);
extern void test_tmpfs_write_from_mapping(void);
extern void test_shared_write_map_policy(void);
extern void test_file_reclaim(void);
extern void test_private_external_file_reclaim(void);
extern void test_sole_owner_cow_write(void);
extern void test_private_file_fault_recovery(void);
extern void test_free_null(void);
extern void test_hashmap(void);
extern void test_hotplug_metadata(void);
extern void test_hotplug_online_parts(void);
extern void test_unusable(void);
extern void test_hotplug_sorted_lookup(void);
extern void test_kmem_cache(void);
extern void test_large_alloc(void);
extern void test_list_queue(void);
extern void test_log_errno_dedup(void);
extern void test_log_ring(void);
extern void test_memtest(void);
extern void test_memory_compaction(void);
extern void test_migration_write_fault(void);
extern void test_mm_clone(void);
extern void test_madvise_fork_range(void);
extern void test_mm_protect_remap(void);
extern void test_numa(void);
extern void test_numa_zones(void);
extern void test_oom_selection(void);
extern void test_oom_shared_mm_recovery(void);
extern void test_getdents_fd_race(void);
extern void mm_getdents_test_set_hook(void(*hook)(int fd));
extern void test_page_align(void);
extern void test_page_refcount(void);
extern void test_page_table_pages(void);
extern void test_pages(void);
extern void test_phy_map(void);
extern void test_phy_map_normalize(void);
extern void test_realloc(void);
extern void test_reclaim_watermarks(void);
extern void test_lmk_pressure(void);
extern void test_shared_file_mapping(void);
extern void test_external_file_mapping(void);
extern void test_shared_backend_size_sleep(void);
extern void test_user_access_unmap_race(void);
extern void test_truncate_unmap_close_race(void);
extern void test_nofault_file_map_race(void);
extern void test_shared_mm_reclaim_pin(void);
extern void test_sibling_mm_reclaim(void);
extern void test_group_reclaim_wait(void);
extern void test_group_reclaim_removed(void);
extern void test_dma_apart(void);
extern void test_stack_pages(void);
extern void test_slab(void);
extern void test_small_slab_capacity(void);
extern void test_swap_reclaim(void);
extern void test_swap_remap_and_rollback(void);
extern void test_usage(void);
extern void test_user_fault_paths(void);
extern void test_brk_no_replace(void);
extern void test_shared_anon_fork(void);
extern void test_vma_area_lock_lifetime(void);
extern void test_user_fault_sleep_context(void);
extern void test_mlock_range_scope(void);
extern void mm_user_fault_test_force_retries(bool enable);
extern void mm_user_fault_test_force_oom(bool enable);
#ifdef CONFIG_MM_SELFTEST
extern void mm_clone_test_set_mapping_hooks(completion*entered,completion*release);
extern void mm_user_access_test_set_hooks(completion*unlocked,completion*resume);
extern void mm_user_page_test_set_map_hooks(completion*entered,completion*resume);
extern void mm_nofault_test_set_map_hooks(completion*entered,completion*resume);
extern void mm_nofault_test_set_lock_probe(bool*held);
#endif
extern void mm_vma_test_track_area_accesses(mm_struct*mm,bool enable);
extern size_t mm_vma_test_unlocked_area_accesses(void);
extern void test_vma(void);
extern void test_mempolicy_node_mask(void);
extern void test_vmalloc(void);
extern void test_vmalloc_many(void);
extern void test_vmap_phys_zero(void);
extern void test_vzalloc(void);
extern void test_workingset(void);
#ifdef CONFIG_MM_SELFTEST
extern bool vmalloc_test_fault_alloc_can_block;
extern bool vmalloc_test_fault_alloc_fail;
#endif

#endif
