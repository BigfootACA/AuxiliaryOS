/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"mm-selftest-private.h"
#include<kernel/mm/lmk.h>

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
	check(!status.low&&status.episode==1&&status.sequence==2,
		"high watermark ends the low episode once");
	mm_lmk_test_post_reclaim(0,normal_flags,true,7,8,10,400);
	mm_lmk_test_run(8,8,10,500);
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
	mm_lmk_test_post_reclaim(0,normal_flags,true,7,8,10,0);
	mm_lmk_test_run(7,8,10,100);
	mm_lmk_test_interleave(7,8,10,3,10,8,10,4);
	mm_lmk_status_get(&status);
	check(!status.low&&status.sequence==2,
		"an older worker sample cannot overwrite a newer recovery sample");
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
}
