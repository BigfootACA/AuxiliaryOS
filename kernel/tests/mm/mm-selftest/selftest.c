/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "mm-selftest-private.h"
#include<kernel/core/cmdline.h>
static void mm_test_printk_latency(void){
	const unsigned records=1024U;
	uint64_t started,elapsed;
	if(cmdline_lookup("klog_printk_test")<0||!log_level_enabled(LOG_VERBOSE))return;
	log_flush_all();
	started=timer_read_milliseconds();
	for(unsigned i=0;i<records;i++)log_printf(LOG_VERBOSE,"printk latency probe %u",i);
	elapsed=timer_read_milliseconds()-started;
	log_info(
		"printk latency burst: %u records took %"FMT_64" ms",
		records,(unsigned long long)elapsed
	);
}

static int mm_self_test(void){
	char total[64],usage[64];
	passed=0,failed=0;
	if(cmdline_lookup("mm_fault_sleep_only")>=0){
		test_user_fault_sleep_context();
		log_info("memory management fault sleep self test done: %"FMT_S" passed, %"FMT_S" failed",passed,failed);
		return failed?EIO:0;
	}
	/*
	 * A kexec handover fragmented page by page (run-tests kexec-unusable):
	 * the bitmap's checks alone, since no run there holds the larger
	 * blocks the rest of the suite allocates.
	 */
	if(cmdline_lookup("mm_handover_only")>=0){
		test_phy_map();
		test_unusable();
		test_dma_apart();
		test_stack_pages();
		log_info("kexec handover self test done: %"FMT_S" passed, %"FMT_S" failed",passed,failed);
		return failed?EIO:0;
	}
	if(cmdline_lookup("mm_page_poison_only")>=0){
		test_pages();
		log_info("page poison isolation self test done: %"FMT_S" passed, %"FMT_S" failed",passed,failed);
		return failed?EIO:0;
	}
	if(cmdline_lookup("mm_filemap_only")>=0){
		test_file_reclaim();
		test_private_external_file_reclaim();
		test_sole_owner_cow_write();
		test_shared_file_mapping();
		test_shared_backend_size_sleep();
		test_user_access_unmap_race();
		test_truncate_unmap_close_race();
		test_nofault_file_map_race();
		test_file_mapping_invalidation();
		test_file_mapping_fork_invalidation();
		test_managed_file_mapping();
		test_readonly_shared_managed_file();
		test_direct_write_publication_race();
		test_tmpfs_write_from_mapping();
		test_shared_write_map_policy();
		test_private_file_fault_recovery();
		log_info("file mapping MM self test done: %"FMT_S" passed, %"FMT_S" failed",passed,failed);
		return failed?EIO:0;
	}
	log_info("=== memory management self test start ===");
	// one buffer per conversion, readable_float() returns its argument
	log_info(
		"heap %s total, %s in use",
		readable_float(total,mm_get_heap_size()),
		readable_float(usage,mm_get_heap_usage())
	);
	test_alloc();
	test_align();
	test_free_null();
	test_realloc();
	test_phy_map();
	test_phy_map_normalize();
	test_hotplug_metadata();
	test_hotplug_online_parts();
	test_unusable();
	test_hotplug_sorted_lookup();
	test_list_queue();
	test_hashmap();
	test_log_ring();
	test_log_errno_dedup();
	test_usage();
	test_pages();
	test_reclaim_watermarks();
	test_lmk_pressure();
	test_page_table_pages();
	test_oom_selection();
	test_oom_shared_mm_recovery();
	test_getdents_fd_race();
	test_exit_releases_mm();
	test_shared_mm_reclaim_pin();
	test_sibling_mm_reclaim();
	test_group_reclaim_wait();
	test_group_reclaim_removed();
	test_swap_reclaim();
	test_swap_remap_and_rollback();
	test_file_reclaim();
	test_private_external_file_reclaim();
	test_sole_owner_cow_write();
	test_shared_file_mapping();
	test_external_file_mapping();
	test_shared_backend_size_sleep();
	test_user_access_unmap_race();
	test_truncate_unmap_close_race();
	test_nofault_file_map_race();
	test_file_mapping_invalidation();
	test_file_mapping_fork_invalidation();
	test_managed_file_mapping();
	test_readonly_shared_managed_file();
	test_direct_write_publication_race();
	test_tmpfs_write_from_mapping();
	test_shared_write_map_policy();
	test_private_file_fault_recovery();
	test_memory_compaction();
	test_migration_write_fault();
	test_buddy_merge();
	test_madvise_fork_range();
	test_slab();
	test_small_slab_capacity();
	test_page_align();
	test_vmalloc();
	test_vzalloc();
	test_dma_apart();
	test_stack_pages();
	test_vmalloc_many();
	test_vmap_phys_zero();
	test_vma();
	test_mempolicy_node_mask();
	test_mm_clone();
	test_numa();
	test_numa_zones();
	test_mm_protect_remap();
	test_page_refcount();
	test_kmem_cache();
	test_large_alloc();
	test_user_fault_paths();
	test_brk_no_replace();
	test_shared_anon_fork();
	test_vma_area_lock_lifetime();
	test_user_fault_sleep_context();
	test_mlock_range_scope();
	test_memtest();
	mm_test_printk_latency();
	test_workingset();
	mm_page_dump();
	mm_slab_dump();
	vmalloc_dump();
	log_info(
		"=== memory management self test done: %"FMT_S" passed, %"FMT_S" failed ===",
		passed,failed
	);
	return failed?EIO:0;
}

REGISTER_SELFTEST(mm,"mm","mm_selftest","memory management self test",mm_self_test,SELFTEST_DEFAULT);
