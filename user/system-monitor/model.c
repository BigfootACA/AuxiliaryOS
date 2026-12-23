/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"system-monitor-private.h"
#include<ctype.h>
#include<errno.h>
#include<limits.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define SYSTEM_MONITOR_FILTER_INITIAL_CAPACITY 64U

static uint64_t system_monitor_saturating_add(uint64_t first,uint64_t second){
	return UINT64_MAX-first<second?UINT64_MAX:first+second;
}

static uint64_t system_monitor_saturating_sub(uint64_t first,uint64_t second){
	return first<second?0:first-second;
}

static void system_monitor_schedule_refresh(
	system_monitor_model*model,uint64_t fallback
){
	uint64_t now;
	if(model->backend->now_ms(model->backend_opaque,&now)<0)now=fallback;
	model->next_refresh_ms=system_monitor_saturating_add(now,model->interval_ms);
}

static uint32_t system_monitor_ratio_basis_points(
	uint64_t numerator,uint64_t denominator
){
	uint64_t result;
	if(!denominator)return 0;
	if(numerator>UINT64_MAX/10000U)numerator=UINT64_MAX/10000U;
	result=numerator*10000U/denominator;
	return result>UINT32_MAX?UINT32_MAX:(uint32_t)result;
}

static bool system_monitor_text_contains(const char*text,const char*needle){
	if(!needle||!needle[0])return true;
	if(!text)return false;
	for(const char*start=text;*start;start++){
		const char*left=start,*right=needle;
		while(*left&&*right&&tolower((unsigned char)*left)==
			tolower((unsigned char)*right))left++,right++;
		if(!*right)return true;
	}
	return false;
}

static const system_monitor_process*system_monitor_process_at(
	const system_monitor_model*model,size_t view_index
){
	if(!model||view_index>=model->view_count||model->view[view_index]>=
		model->snapshot.process_count)return NULL;
	return &model->snapshot.processes[model->view[view_index]];
}

static const char*system_monitor_process_command(
	system_monitor_model*model,system_monitor_process*process
){
	if(process&&!process->command[0]&&model&&model->backend->command)
		model->backend->command(model->backend_opaque,process);
	return process?process->command:"";
}

static bool system_monitor_process_matches(
	system_monitor_model*model,system_monitor_process*process
){
	char pid[32];
	if(!model||!process)return false;
	if(!model->filter_length)return true;
	snprintf(pid,sizeof(pid),"%d",(int)process->identity.pid);
	return system_monitor_text_contains(process->identity.name,model->filter)||
		system_monitor_text_contains(system_monitor_process_command(model,process),model->filter)||
		system_monitor_text_contains(pid,model->filter);
}

static int system_monitor_model_reserve(
	system_monitor_model*model,size_t required
){
	system_monitor_history*history;
	size_t*view;
	size_t capacity;
	if(required>model->history_capacity){
		capacity=model->history_capacity?:SYSTEM_MONITOR_STORAGE_INITIAL_CAPACITY;
		while(capacity<required){
			if(capacity>SIZE_MAX/2U){capacity=required;break;}
			capacity*=2U;
		}
		if(capacity>SIZE_MAX/sizeof(*history)){errno=EOVERFLOW;return -1;}
		if(!(history=realloc(model->history,capacity*sizeof(*history))))return -1;
		model->history=history,model->history_capacity=capacity;
	}
	if(required<=model->view_capacity)return 0;
	capacity=model->view_capacity?:SYSTEM_MONITOR_STORAGE_INITIAL_CAPACITY;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){capacity=required;break;}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*view)){errno=EOVERFLOW;return -1;}
	if(!(view=realloc(model->view,capacity*sizeof(*view))))return -1;
	model->view=view,model->view_capacity=capacity;
	return 0;
}

static int system_monitor_compare(
	const system_monitor_model*model,size_t left_index,size_t right_index
){
	const system_monitor_process*left,*right;
	int result=0;
	left=&model->snapshot.processes[left_index];
	right=&model->snapshot.processes[right_index];
	switch(model->sort){
	case SYSTEM_MONITOR_SORT_CPU:
		if(left->cpu_basis_points<right->cpu_basis_points)result=-1;
		else if(left->cpu_basis_points>right->cpu_basis_points)result=1;
		break;
	case SYSTEM_MONITOR_SORT_MEMORY:
		if(left->memory_basis_points<right->memory_basis_points)result=-1;
		else if(left->memory_basis_points>right->memory_basis_points)result=1;
		break;
	case SYSTEM_MONITOR_SORT_PID:
		if(left->identity.pid>right->identity.pid)result=1;
		else if(left->identity.pid<right->identity.pid)result=-1;
		break;
	case SYSTEM_MONITOR_SORT_NAME:
		result=strcmp(left->identity.name,right->identity.name);
		break;
	}
	if(!result){
		if(left->identity.pid>right->identity.pid)result=1;
		else if(left->identity.pid<right->identity.pid)result=-1;
	}
	return model->ascending?result:-result;
}

static void system_monitor_view_sift(
	const system_monitor_model*model,size_t root,size_t count
){
	for(;;){
		size_t child,selected=root,value;
		if(root>=count/2U)return;
		child=root*2U+1U;
		if(system_monitor_compare(model,model->view[child],model->view[selected])>0)
			selected=child;
		if(child+1U<count&&system_monitor_compare(
			model,model->view[child+1U],model->view[selected]
		)>0)selected=child+1U;
		if(selected==root)return;
		value=model->view[root];
		model->view[root]=model->view[selected];
		model->view[selected]=value;
		root=selected;
	}
}

static void system_monitor_sort_view(system_monitor_model*model){
	for(size_t root=model->view_count/2U;root;root--)
		system_monitor_view_sift(model,root-1U,model->view_count);
	for(size_t count=model->view_count;count>1U;count--){
		size_t value=model->view[0];
		model->view[0]=model->view[count-1U];
		model->view[count-1U]=value;
		system_monitor_view_sift(model,0,count-1U);
	}
}

static size_t system_monitor_process_index(
	const system_monitor_snapshot*snapshot,pid_t pid,uint64_t start_ticks
){
	if(!snapshot)return SIZE_MAX;
	for(size_t index=0;index<snapshot->process_count;index++)
		if(snapshot->processes[index].identity.pid==pid&&
			snapshot->processes[index].identity.start_ticks==start_ticks)
			return index;
	return SIZE_MAX;
}

static void system_monitor_rebuild_view(
	system_monitor_model*model,pid_t selected_pid,uint64_t selected_start,
	size_t old_selected,bool resort
){
	size_t old_count=model->view_count,count=0;
	if(!resort&&old_count&&model->snapshot.process_count){
		for(size_t index=0;index<old_count;index++){
			size_t old_index=model->view[index],new_index;
			system_monitor_process*old_process,*process;
			if(old_index>=model->snapshot.process_count)continue;
			old_process=&model->snapshot.processes[old_index];
			new_index=system_monitor_process_index(
				&model->snapshot,old_process->identity.pid,
				old_process->identity.start_ticks
			);
			if(new_index==SIZE_MAX)continue;
			process=&model->snapshot.processes[new_index];
			if(!system_monitor_process_matches(model,process))continue;
			model->view[count++]=new_index;
		}
		for(size_t index=0;index<model->snapshot.process_count;index++){
			system_monitor_process*process=&model->snapshot.processes[index];
			bool present=false;
			if(!system_monitor_process_matches(model,process))continue;
			for(size_t view=0;view<count;view++)
				if(model->view[view]==index){present=true;break;}
			if(!present)model->view[count++]=index;
		}
	}else{
		for(size_t index=0;index<model->snapshot.process_count;index++){
			system_monitor_process*process=&model->snapshot.processes[index];
			if(system_monitor_process_matches(model,process))model->view[count++]=index;
		}
	}
	model->view_count=count;
	if(resort)system_monitor_sort_view(model);
	model->selected_view=SYSTEM_MONITOR_NO_INDEX;
	for(size_t index=0;index<model->view_count;index++){
		const system_monitor_process*process=system_monitor_process_at(model,index);
		if(process&&process->identity.pid==selected_pid&&
			process->identity.start_ticks==selected_start){
			model->selected_view=index;
			break;
		}
	}
	if(model->selected_view==SYSTEM_MONITOR_NO_INDEX&&model->view_count){
		model->selected_view=old_selected<model->view_count?old_selected:0;
	}
	if(model->selected_view!=SYSTEM_MONITOR_NO_INDEX&&model->visible_rows){
		if(model->selected_view<model->first_visible)
			model->first_visible=model->selected_view;
		else if(model->selected_view>=model->first_visible+model->visible_rows)
			model->first_visible=model->selected_view+1-model->visible_rows;
	}
	if(model->view_count<=model->visible_rows)model->first_visible=0;
	else if(model->first_visible>model->view_count-model->visible_rows)
		model->first_visible=model->view_count-model->visible_rows;
}

const char*system_monitor_model_selected_command(system_monitor_model*model){
	const system_monitor_process*selected=system_monitor_model_selected(model);
	return selected?system_monitor_process_command(model,(system_monitor_process*)selected):"";
}

static system_monitor_history*system_monitor_history_find(
	system_monitor_model*model,pid_t pid,uint64_t start_ticks
){
	for(size_t index=0;index<model->history_count;index++)
		if(model->history[index].pid==pid&&
			model->history[index].start_ticks==start_ticks)
			return &model->history[index];
	return NULL;
}

static void system_monitor_apply_metrics(system_monitor_model*model){
	uint64_t elapsed_total=system_monitor_saturating_sub(
		model->pending.cpu_total_ticks,model->previous_cpu_total
	);
	uint64_t elapsed_busy=system_monitor_saturating_sub(
		model->pending.cpu_busy_ticks,model->previous_cpu_busy
	);
	uint64_t total_memory=model->pending.memory_total_kib;
	uint64_t elapsed_ms=system_monitor_saturating_sub(
		model->pending.captured_ms,model->previous_captured_ms
	);
	uint64_t process_cpu_total=0;
	for(size_t index=0;index<model->pending.process_count;index++){
		system_monitor_process*process=&model->pending.processes[index];
		system_monitor_history*history=system_monitor_history_find(
			model,process->identity.pid,process->identity.start_ticks
		);
		uint64_t delta=0;
		if(history){
			delta=system_monitor_saturating_sub(
				process->identity.runtime_ticks,history->runtime_ticks
			);
			history->runtime_ticks=process->identity.runtime_ticks;
		}
		if(elapsed_total&&model->pending.cpu_ticks_valid){
			uint64_t scaled=delta;
			if(model->pending.cpu_count>1)
				scaled=delta>UINT64_MAX/model->pending.cpu_count?
					UINT64_MAX:delta*model->pending.cpu_count;
			process->cpu_basis_points=system_monitor_ratio_basis_points(
				scaled,elapsed_total
			);
		}else if(elapsed_ms){
			uint64_t runtime_ms=delta>UINT64_MAX/10U?UINT64_MAX:delta*10U;
			process->cpu_basis_points=system_monitor_ratio_basis_points(
				runtime_ms,elapsed_ms
			);
		}
		process_cpu_total=system_monitor_saturating_add(
			process_cpu_total,process->cpu_basis_points
		);
		process->memory_basis_points=system_monitor_ratio_basis_points(
				process->rss_kib,total_memory
			);
	}
	if(model->pending.cpu_ticks_valid){
		model->cpu_basis_points=system_monitor_ratio_basis_points(
			elapsed_busy,elapsed_total
		);
		model->previous_cpu_total=model->pending.cpu_total_ticks;
		model->previous_cpu_busy=model->pending.cpu_busy_ticks;
	}else model->cpu_basis_points=(uint32_t)(process_cpu_total/
		(model->pending.cpu_count?:1));
	model->history_count=model->pending.process_count;
	for(size_t index=0;index<model->history_count;index++)
		model->history[index]=(system_monitor_history){
			.pid=model->pending.processes[index].identity.pid,
			.start_ticks=model->pending.processes[index].identity.start_ticks,
			.runtime_ticks=model->pending.processes[index].identity.runtime_ticks,
		};
}

static void system_monitor_apply_load(system_monitor_model*model){
	static const uint64_t horizons[3]={60000U,300000U,900000U};
	uint64_t elapsed=system_monitor_saturating_sub(
		model->pending.captured_ms,model->previous_captured_ms
	);
	if(model->pending.load_valid){
		memcpy(model->load_milli,model->pending.load_milli,sizeof(model->load_milli));
		return;
	}
	if(!model->previous_captured_ms){
		for(unsigned index=0;index<3;index++)
			model->load_milli[index]=model->pending.runnable*1000U;
		return;
	}
	if(elapsed>60000)elapsed=60000;
	for(unsigned index=0;index<3;index++){
		uint64_t target=(uint64_t)model->pending.runnable*1000U;
		uint64_t denominator=horizons[index]+elapsed;
		uint64_t old=(uint64_t)model->load_milli[index]*horizons[index];
		uint64_t fresh=target*elapsed;
		model->load_milli[index]=(uint32_t)((old+fresh)/denominator);
	}
}

static bool system_monitor_confirmation_present(const system_monitor_model*model){
	if(model->confirmation==SYSTEM_MONITOR_CONFIRM_NONE)return true;
	for(size_t index=0;index<model->pending.process_count;index++){
		const system_monitor_identity*identity=
			&model->pending.processes[index].identity;
		if(identity->pid!=model->confirmation_identity.pid)continue;
		return identity->start_ticks==model->confirmation_identity.start_ticks&&
			identity->runtime_ticks>=model->confirmation_identity.runtime_ticks&&
			!strcmp(identity->name,model->confirmation_identity.name);
	}
	return false;
}

int system_monitor_model_init(
	system_monitor_model*model,const system_monitor_backend_ops*backend,
	void*opaque,uint32_t interval_ms
){
	if(!model||!backend||!backend->snapshot||!backend->identity||
		!backend->send_signal||!backend->now_ms){errno=EINVAL;return -1;}
	if(!interval_ms)interval_ms=SYSTEM_MONITOR_DEFAULT_INTERVAL_MS;
	if(interval_ms<SYSTEM_MONITOR_MIN_INTERVAL_MS||
		interval_ms>SYSTEM_MONITOR_MAX_INTERVAL_MS){errno=EINVAL;return -1;}
	memset(model,0,sizeof(*model));
	model->backend=backend,model->backend_opaque=opaque;
	model->interval_ms=interval_ms,model->sort=SYSTEM_MONITOR_SORT_CPU;
	model->ascending=false,model->selected_view=SYSTEM_MONITOR_NO_INDEX;
	model->focused=true,model->dirty=true;
	return 0;
}

void system_monitor_model_destroy(system_monitor_model*model){
	if(!model)return;
	system_monitor_snapshot_destroy(&model->snapshot);
	system_monitor_snapshot_destroy(&model->pending);
	free(model->history);
	free(model->view);
	free(model->filter);
	*model=(system_monitor_model){0};
}

int system_monitor_model_refresh(system_monitor_model*model,bool explicit_refresh){
	system_monitor_snapshot completed;
	pid_t selected_pid=-1;
	uint64_t selected_start=0;
	size_t old_selected;
	const system_monitor_process*selected;
	bool resort;
	if(!model||!model->backend){errno=EINVAL;return -1;}
	if(model->paused&&!explicit_refresh)return 0;
	/* Automatic samples change the CPU and memory ranking too. */
	resort=true;
	selected=system_monitor_model_selected(model);
	if(selected){
		selected_pid=selected->identity.pid;
		selected_start=selected->identity.start_ticks;
	}
	old_selected=model->selected_view;
	if(model->backend->snapshot(model->backend_opaque,&model->pending)<0||
		system_monitor_model_reserve(model,model->pending.process_count)<0){
		int saved=errno?:EIO;
		snprintf(model->error,sizeof(model->error),"snapshot failed: %s",strerror(saved));
		system_monitor_schedule_refresh(model,model->next_refresh_ms);
		model->dirty=true;
		errno=saved;
		return -1;
	}
	system_monitor_apply_metrics(model);
	system_monitor_apply_load(model);
	if(!system_monitor_confirmation_present(model))
		model->confirmation=SYSTEM_MONITOR_CONFIRM_NONE;
	completed=model->snapshot;
	model->snapshot=model->pending;
	model->pending=completed;
	model->previous_captured_ms=model->snapshot.captured_ms;
	model->valid=true,model->refresh_generation++;
	system_monitor_schedule_refresh(model,model->snapshot.captured_ms);
	model->error[0]='\0';
	system_monitor_rebuild_view(model,selected_pid,selected_start,old_selected,resort);
	model->dirty=true;
	return 1;
}

int system_monitor_model_set_sort(system_monitor_model*model,system_monitor_sort sort){
	const system_monitor_process*selected;
	pid_t pid=-1;
	uint64_t start=0;
	size_t old;
	if(!model||sort> SYSTEM_MONITOR_SORT_NAME){errno=EINVAL;return -1;}
	selected=system_monitor_model_selected(model),old=model->selected_view;
	if(selected)pid=selected->identity.pid,start=selected->identity.start_ticks;
	if(model->sort==sort){model->ascending=!model->ascending;}
	else{
		model->sort=sort;
		model->ascending=sort==SYSTEM_MONITOR_SORT_PID||sort==SYSTEM_MONITOR_SORT_NAME;
	}
	system_monitor_rebuild_view(model,pid,start,old,true),model->dirty=true;
	return 1;
}

static int system_monitor_model_reserve_filter(system_monitor_model*model,size_t required){
	char*filter;
	size_t capacity;
	if(required<=model->filter_capacity)return 0;
	capacity=model->filter_capacity?:SYSTEM_MONITOR_FILTER_INITIAL_CAPACITY;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){capacity=required;break;}
		capacity*=2U;
	}
	if(!(filter=realloc(model->filter,capacity))){errno=ENOMEM;return -1;}
	model->filter=filter,model->filter_capacity=capacity;
	return 0;
}

static int system_monitor_model_filter_changed(system_monitor_model*model){
	const system_monitor_process*selected=system_monitor_model_selected(model);
	pid_t pid=-1;
	uint64_t start=0;
	size_t old=model->selected_view;
	if(selected)pid=selected->identity.pid,start=selected->identity.start_ticks;
	model->filter_active=model->filter_length!=0;
	system_monitor_rebuild_view(model,pid,start,old,false),model->dirty=true;
	return 1;
}

int system_monitor_model_set_filter(system_monitor_model*model,const char*filter){
	size_t length;
	if(!model||!filter){errno=EINVAL;return -1;}
	length=strlen(filter);
	if(length==SIZE_MAX){errno=EOVERFLOW;return -1;}
	if(system_monitor_model_reserve_filter(model,length+1U)<0)return -1;
	memmove(model->filter,filter,length+1U);
	model->filter_length=length;
	return system_monitor_model_filter_changed(model);
}

int system_monitor_model_append_filter(system_monitor_model*model,char value){
	unsigned char character=(unsigned char)value;
	if(!model){errno=EINVAL;return -1;}
	if(character<0x20||character>0x7e){errno=EILSEQ;return -1;}
	if(model->filter_length>SIZE_MAX-2U){errno=EOVERFLOW;return -1;}
	if(system_monitor_model_reserve_filter(model,model->filter_length+2U)<0)return -1;
	model->filter[model->filter_length++]=value;
	model->filter[model->filter_length]=0;
	return system_monitor_model_filter_changed(model);
}

int system_monitor_model_backspace_filter(system_monitor_model*model){
	if(!model){errno=EINVAL;return -1;}
	if(!model->filter_length)return 0;
	model->filter[--model->filter_length]=0;
	return system_monitor_model_filter_changed(model);
}

const char*system_monitor_model_filter_text(const system_monitor_model*model){
	return model&&model->filter?model->filter:"";
}

int system_monitor_model_set_visible_rows(system_monitor_model*model,size_t rows){
	if(!model||!rows){errno=EINVAL;return -1;}
	model->visible_rows=rows;
	if(model->view_count<=rows)model->first_visible=0;
	else if(model->first_visible>model->view_count-rows)
		model->first_visible=model->view_count-rows;
	model->dirty=true;
	return 1;
}

int system_monitor_model_select(system_monitor_model*model,size_t view_index){
	if(!model||view_index>=model->view_count){errno=EINVAL;return -1;}
	if(model->selected_view==view_index)return 0;
	model->selected_view=view_index;
	if(model->visible_rows){
		if(view_index<model->first_visible)model->first_visible=view_index;
		else if(view_index>=model->first_visible+model->visible_rows)
			model->first_visible=view_index+1-model->visible_rows;
	}
	model->dirty=true;
	return 1;
}

int system_monitor_model_move_selection(system_monitor_model*model,int64_t rows){
	int64_t target;
	if(!model||!model->view_count){errno=ENOENT;return -1;}
	if(model->selected_view==SYSTEM_MONITOR_NO_INDEX)target=rows<0?
		(int64_t)model->view_count-1:0;
	else{
		if(rows<0&&model->selected_view<(size_t)(-rows))target=0;
		else if(rows>0&&model->selected_view>SIZE_MAX-(size_t)rows)
			target=(int64_t)model->view_count-1;
		else target=(int64_t)model->selected_view+rows;
		if(target<0)target=0;
		if((uint64_t)target>=model->view_count)target=(int64_t)model->view_count-1;
	}
	return system_monitor_model_select(model,(size_t)target);
}

int system_monitor_model_scroll(system_monitor_model*model,int64_t rows){
	int64_t target;
	if(!model||!model->visible_rows){errno=EINVAL;return -1;}
	target=(int64_t)model->first_visible+rows;
	if(target<0)target=0;
	if(model->view_count>model->visible_rows&&
		(uint64_t)target>model->view_count-model->visible_rows)
		target=(int64_t)(model->view_count-model->visible_rows);
	if(model->view_count<=model->visible_rows)target=0;
	if((size_t)target==model->first_visible)return 0;
	model->first_visible=(size_t)target,model->dirty=true;
	return 1;
}

const system_monitor_process*system_monitor_model_selected(
	const system_monitor_model*model
){
	if(!model||model->selected_view==SYSTEM_MONITOR_NO_INDEX)return NULL;
	return system_monitor_process_at(model,model->selected_view);
}

int system_monitor_model_toggle_pause(system_monitor_model*model){
	if(!model){errno=EINVAL;return -1;}
	model->paused=!model->paused,model->dirty=true;
	return 1;
}

int system_monitor_model_request_signal(
	system_monitor_model*model,system_monitor_confirmation confirmation
){
	const system_monitor_process*process;
	if(!model||confirmation< SYSTEM_MONITOR_CONFIRM_TERM||
		confirmation> SYSTEM_MONITOR_CONFIRM_KILL){errno=EINVAL;return -1;}
	process=system_monitor_model_selected(model);
	if(!process){errno=ENOENT;return -1;}
	if(process->identity.pid<=1||
		process->identity.pid==(model->snapshot.self_pid?:getpid())){
		snprintf(model->error,sizeof(model->error),"PID 1 and this monitor are protected");
		model->dirty=true;
		errno=EPERM;
		return -1;
	}
	model->confirmation_identity=process->identity;
	model->confirmation=confirmation,model->dirty=true;
	return 1;
}

int system_monitor_model_confirm_signal(system_monitor_model*model){
	system_monitor_identity current;
	int signal_number,saved;
	if(!model||model->confirmation==SYSTEM_MONITOR_CONFIRM_NONE){errno=EINVAL;return -1;}
	signal_number=model->confirmation==SYSTEM_MONITOR_CONFIRM_KILL?SIGKILL:SIGTERM;
	if(model->confirmation_identity.pid<=1||
		model->confirmation_identity.pid==(model->snapshot.self_pid?:getpid())){
		model->confirmation=SYSTEM_MONITOR_CONFIRM_NONE;
		errno=EPERM;
		return -1;
	}
	if(model->backend->identity(
		model->backend_opaque,model->confirmation_identity.pid,&current
	)<0){
		saved=errno,model->confirmation=SYSTEM_MONITOR_CONFIRM_NONE;
		if(saved==ENOENT||saved==ESRCH){model->dirty=true;return 0;}
		errno=saved;
		return -1;
	}
	if(current.start_ticks!=model->confirmation_identity.start_ticks||
		current.runtime_ticks<model->confirmation_identity.runtime_ticks||
		strcmp(current.name,model->confirmation_identity.name)){
		model->confirmation=SYSTEM_MONITOR_CONFIRM_NONE;
		snprintf(model->error,sizeof(model->error),"Process changed; signal cancelled");
		model->dirty=true;
		errno=EAGAIN;
		return -1;
	}
	if(model->backend->send_signal(
		model->backend_opaque,&current,signal_number
	)<0){
		saved=errno,model->confirmation=SYSTEM_MONITOR_CONFIRM_NONE;
		if(saved==ENOENT||saved==ESRCH){model->dirty=true;return 0;}
		if(saved==EAGAIN){
			snprintf(model->error,sizeof(model->error),"Process changed; signal cancelled");
			model->dirty=true;
		}
		errno=saved;
		return -1;
	}
	model->confirmation=SYSTEM_MONITOR_CONFIRM_NONE,model->dirty=true;
	return 1;
}

int system_monitor_model_cancel_signal(system_monitor_model*model){
	if(!model){errno=EINVAL;return -1;}
	if(model->confirmation==SYSTEM_MONITOR_CONFIRM_NONE)return 0;
	model->confirmation=SYSTEM_MONITOR_CONFIRM_NONE,model->dirty=true;
	return 1;
}

int system_monitor_model_now(
	const system_monitor_model*model,uint64_t*milliseconds
){
	if(!model||!model->backend||!milliseconds){errno=EINVAL;return -1;}
	return model->backend->now_ms(model->backend_opaque,milliseconds);
}
