/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"mm-selftest-private.h"
#include<kernel/mm/lmk.h>
#include<kernel/mm/page.h>
#include<kernel/mm/page-range.h>

static unsigned lmk_publishes;

static void lmk_publish_hook(const mm_lmk_status*status,const char*kind){
	(void)status;
	(void)kind;
	lmk_publishes++;
}

void test_lmk_pressure(void){
	mm_lmk_status status;
	const uint32_t normal_flags=MM_ALLOC_RECLAIM|MM_ALLOC_OOM;
	mm_lmk_test_begin();
	mm_lmk_test_post_reclaim(
		0,normal_flags,true,7,8,10,0
	);
	mm_lmk_test_run(7,8,10,99);
	mm_lmk_status_get(&status);
	check(!status.low&&status.episode==0&&status.sequence==0,
		"low pressure needs two samples 100 ms apart");
	mm_lmk_test_run(7,8,10,100);
	mm_lmk_status_get(&status);
	check(status.low&&status.episode==1&&status.sequence==1,
		"sustained low pressure publishes one low episode");
	mm_lmk_test_run(7,8,10,200);
	mm_lmk_status_get(&status);
	check(status.low&&status.sequence==1,
		"a continuing low episode is not republished");
	mm_lmk_test_run(10,8,10,350);
	mm_lmk_status_get(&status);
	check(status.low&&status.episode==1&&status.sequence==1,
		"low pressure does not poll while the watermark is in the hysteresis band");
	mm_lmk_test_post_reclaim(0,normal_flags,true,10,8,10,400);
	mm_lmk_status_get(&status);
	check(!status.low&&status.episode==1&&status.sequence==2,
		"a high watermark event ends the low episode once");
	mm_lmk_test_post_reclaim(0,normal_flags,true,7,8,10,500);
	mm_lmk_test_run(8,8,10,600);
	mm_lmk_status_get(&status);
	check(!status.low&&status.episode==1&&status.sequence==2,
		"returning to low before confirmation cancels the pending work");
	mm_lmk_test_post_reclaim(0,normal_flags,true,7,8,10,600);
	mm_lmk_test_run(7,8,10,700);
	mm_lmk_status_get(&status);
	check(status.low&&status.episode==2&&status.sequence==3,
		"a new low sample starts a new episode after recovery");
	mm_lmk_test_finish();
	mm_lmk_test_begin();
	mm_lmk_test_post_reclaim(0,normal_flags|MM_ALLOC_MOVABLE,true,7,8,10,100);
	mm_lmk_test_run(7,8,10,200);
	mm_lmk_status_get(&status);
	check(!status.low&&!status.episode&&!status.sequence,
		"movable allocations do not trigger ordinary pressure");
	mm_lmk_test_finish();
	mm_lmk_test_begin();
	mm_lmk_test_post_reclaim(0,normal_flags,true,7,8,10,200);
	mm_lmk_test_run(10,8,10,299);
	mm_lmk_status_get(&status);
	check(!status.low&&!status.episode&&!status.sequence,
		"returning to high before confirmation cancels low pressure");
	mm_lmk_test_finish();
	mm_lmk_test_begin();
	mm_lmk_test_post_reclaim(0,normal_flags,true,7,8,5,300);
	mm_lmk_test_run(7,8,5,400);
	mm_lmk_status_get(&status);
	check(!status.low&&!status.episode&&!status.sequence,
		"invalid watermark samples are ignored");
	mm_lmk_test_finish();

	lmk_publishes=0;
	mm_lmk_test_begin();
	mm_lmk_test_set_publish_hook(lmk_publish_hook);
	mm_lmk_test_post_reclaim(0,normal_flags,true,7,8,10,0);
	mm_lmk_test_run(7,8,10,100);
	mm_lmk_test_drain_publish();
	mm_lmk_test_post_reclaim(0,normal_flags,true,10,8,10,200);
	check(lmk_publishes==1&&!mm_lmk_test_publish_during_reclaim(),
		"reclaim recovery queues publication outside the reclaim path");
	mm_lmk_test_drain_publish();
	check(lmk_publishes==2,"deferred recovery publication runs in worker context");
	mm_lmk_test_finish();

	mm_lmk_test_begin();
	mm_lmk_test_interleave(10,8,10,7,8,10);
	mm_lmk_status_get(&status);
	check(status.low&&status.episode==1&&status.sequence==1,
		"a newer low snapshot cannot be overwritten by an older high snapshot");
	mm_lmk_test_finish();

	mm_lmk_test_begin();
	mm_lmk_test_post_reclaim(1,normal_flags,true,7,8,10,0);
	mm_lmk_test_post_reclaim(0,MM_ALLOC_RECLAIM,true,7,8,10,0);
	mm_lmk_test_post_reclaim(0,normal_flags,false,7,8,10,0);
	mm_lmk_test_post_reclaim(0,normal_flags|MM_ALLOC_RESERVE,true,7,8,10,0);
	mm_lmk_test_run(7,8,10,100);
	mm_lmk_status_get(&status);
	check(!status.low&&!status.episode&&!status.sequence,
		"high order, atomic, constrained, and reserve allocations do not trigger");
	mm_lmk_test_finish();

	mm_lmk_test_begin();
	mm_lmk_test_post_reclaim(0,normal_flags,true,7,8,10,0);
	mm_lmk_test_run(7,8,10,100);
	mm_page_pressure_snapshot snapshot;
	mm_page_pressure_snapshot_get(&snapshot);
	check(snapshot.watermarks.high>0,"read a high watermark for the free-page hook");
	if(snapshot.watermarks.high){
		mm_lmk_post_free(snapshot.watermarks.high-1,snapshot.watermarks.high);
		mm_lmk_status_get(&status);
		check(!status.low,"a free-page high-watermark crossing ends the low episode");
	}
	mm_lmk_test_finish();

	/* Credentials are freed under sched_lock, which queuing the event takes. */
	mm_lmk_test_begin();
	mm_lmk_test_post_reclaim(0,normal_flags,true,7,8,10,0);
	mm_lmk_test_run(7,8,10,100);
	mm_page_pressure_snapshot_get(&snapshot);
	check(snapshot.free_pages>snapshot.watermarks.high,"the test machine has pages free above high");
	if(snapshot.free_pages>snapshot.watermarks.high){
		mm_lmk_status locked;
		sched_lock_acquire();
		mm_lmk_post_free(snapshot.watermarks.high-1,snapshot.watermarks.high);
		mm_lmk_status_get(&locked);
		sched_lock_release();
		mm_lmk_status_get(&status);
		check(locked.low&&!status.low,"a crossing under sched_lock ends the episode once the lock is let go");
	}
	mm_lmk_test_finish();

	mm_lmk_test_begin();
	mm_page_range_request request={
		.pages=1,.minimum=0,.maximum=UINTN_MAX,.alignment_pages=1,
		.policy=MM_PAGE_RANGE_FIRST,
	};
	mm_page_range*range=mm_page_range_alloc(&request);
	check(range!=NULL,"allocate a physical range for the LMK free hook");
	if(range){
		unsigned before=mm_lmk_test_post_free_count();
		mm_page_range_unref(range);
		check(mm_lmk_test_post_free_count()>before,
			"physical range release reports newly free pages to LMK");
	}
	mm_lmk_test_finish();
}
