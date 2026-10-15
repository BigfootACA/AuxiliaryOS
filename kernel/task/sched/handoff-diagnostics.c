/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"handoff-private.h"

sched_handoff_failure sched_handoff_last_failure;

void sched_handoff_capture_failure_locked(sched_handoff*handoff){
	sched_handoff_failure*record=&sched_handoff_last_failure;
	uint64_t sequence=record->sequence+1;
	*record=(sched_handoff_failure){
		.sequence=sequence,
		.time_ms=timer_read_milliseconds(),
		.owner=handoff->owner->pid,
		.blocking=handoff->blocking_task,
		.reason=handoff->blocking_reason,
	};
	for(list*node=list_first(sched_tasks);node;node=list_next(node)){
		container_val(t,node,task,all);
		if(t->pid!=record->blocking)continue;
		record->state=t->state;
		record->queue=t->queue_kind;
		record->on_cpu=t->oncpu!=NULL;
		record->waitable=t->handoff_waitable;
		record->timed=t->timed_queued;
		record->wake_at=t->wake_at;
		const char*name=t->waiting?t->waiting->name:NULL;
		if(name)for(size_t index=0;index<sizeof(record->waiting)-1&&name[index];index++)record->waiting[index]=name[index];
#if defined(HAVE_cpu_context_aarch64)
		if(t->oncpu||t->ctx.arch!=ARCH_ARM64)break;
		record->frames[record->frame_count++]=t->ctx.arm64.elr;
		uintn_t low=(uintn_t)t->stack;
		if(t->stack_len<sizeof(stack_frame)||t->stack_len>UINTN_MAX-low)break;
		uintn_t high=low+t->stack_len,fp=t->ctx.arm64.fp;
		while(record->frame_count<ARRAY_SIZE(record->frames)){
			if((fp&15)||fp<low||fp>high-sizeof(stack_frame))break;
			const stack_frame*frame=(const void*)fp;
			if(frame->addr.val)record->frames[record->frame_count++]=frame->addr.val-4;
			if(frame->next.val<=fp)break;
			fp=frame->next.val;
		}
#endif
		break;
	}
}
