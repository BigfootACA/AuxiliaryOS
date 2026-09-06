/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"system-monitor-private.h"
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>

typedef struct system_monitor_cached_row system_monitor_cached_row;
typedef struct system_monitor_cached_details system_monitor_cached_details;

struct system_monitor_cached_row{
	pid_t pid;
	uint64_t start_ticks;
	uint32_t cpu_basis_points;
	uint32_t memory_basis_points;
	char name[SYSTEM_MONITOR_NAME_MAX];
	char command[SYSTEM_MONITOR_COMMAND_MAX];
	char state;
	bool selected;
	bool present;
};

struct system_monitor_cached_details{
	pid_t pid;
	pid_t ppid;
	uint64_t start_ticks;
	uint64_t rss_kib;
	uint32_t memory_basis_points;
	char name[SYSTEM_MONITOR_NAME_MAX];
	char command[SYSTEM_MONITOR_COMMAND_MAX];
	char state;
	bool present;
};

struct system_monitor_render_cache{
	system_monitor_cached_row*rows;
	char*filter;
	size_t row_capacity;
	size_t row_count;
	size_t filter_capacity;
	size_t filter_length;
	size_t view_count;
	uint64_t memory_total_kib;
	uint64_t memory_available_kib;
	uint64_t focused_id;
	uint32_t cpu_basis_points;
	uint32_t load_milli[3];
	uint32_t runnable;
	uint32_t width;
	uint32_t height;
	char error[SYSTEM_MONITOR_ERROR_MAX];
	system_monitor_cached_details details;
	system_monitor_sort sort;
	system_monitor_confirmation confirmation;
	uint32_t pressed_hit;
	bool ascending;
	bool paused;
	bool filter_editing;
	bool selected_present;
	bool valid;
};

static const system_monitor_process*system_monitor_render_process(
	const system_monitor_app*app,size_t row,size_t*view_index
){
	size_t index;
	if(!app||row>=app->model.visible_rows||
		app->model.first_visible>SIZE_MAX-row)return NULL;
	index=app->model.first_visible+row;
	if(index>=app->model.view_count||app->model.view[index]>=
		app->model.snapshot.process_count)return NULL;
	if(view_index)*view_index=index;
	return &app->model.snapshot.processes[app->model.view[index]];
}

static bool system_monitor_cached_row_matches(
	const system_monitor_cached_row*cached,const system_monitor_process*process,
	bool selected
){
	if(!process)return !cached->present;
	return cached->present&&cached->pid==process->identity.pid&&
		cached->start_ticks==process->identity.start_ticks&&
		cached->cpu_basis_points==process->cpu_basis_points&&
		cached->memory_basis_points==process->memory_basis_points&&
		cached->state==process->state&&cached->selected==selected&&
		!strcmp(cached->name,process->identity.name);
}

static bool system_monitor_cached_row_semantics_match(
	const system_monitor_cached_row*cached,const system_monitor_process*process,
	bool selected
){
	if(!process)return !cached->present;
	return cached->present&&cached->pid==process->identity.pid&&
		cached->start_ticks==process->identity.start_ticks&&
		cached->selected==selected&&
		!strcmp(cached->name,process->identity.name)&&
		!strcmp(cached->command,process->command);
}

static bool system_monitor_cached_details_match(
	const system_monitor_cached_details*cached,
	const system_monitor_process*process
){
	if(!process)return !cached->present;
	return cached->present&&cached->pid==process->identity.pid&&
		cached->ppid==process->ppid&&
		cached->start_ticks==process->identity.start_ticks&&
		cached->rss_kib==process->rss_kib&&
		cached->memory_basis_points==process->memory_basis_points&&
		cached->state==process->state&&
		!strcmp(cached->name,process->identity.name)&&
		!strcmp(cached->command,process->command);
}

static bool system_monitor_memory_display_matches(uint64_t cached,uint64_t current){
	const uint64_t gib=1024U*1024U;
	if(cached>=gib||current>=gib)return cached>=gib&&current>=gib&&
		cached/gib==current/gib&&(cached%gib)*10U/gib==(current%gib)*10U/gib;
	if(cached>=1024U||current>=1024U)return cached>=1024U&&current>=1024U&&
		cached/1024U==current/1024U&&(cached%1024U)*10U/1024U==
		(current%1024U)*10U/1024U;
	return cached==current;
}

static bool system_monitor_summary_changed(
	const system_monitor_render_cache*cache,const system_monitor_app*app
){
	return cache->cpu_basis_points!=app->model.cpu_basis_points||
		!system_monitor_memory_display_matches(
			cache->memory_total_kib,app->model.snapshot.memory_total_kib
		)||!system_monitor_memory_display_matches(
			cache->memory_available_kib,app->model.snapshot.memory_available_kib
		)||
		cache->view_count!=app->model.view_count||
		cache->load_milli[0]/10U!=app->model.load_milli[0]/10U||
		cache->load_milli[1]/10U!=app->model.load_milli[1]/10U||
		cache->load_milli[2]/10U!=app->model.load_milli[2]/10U;
}

static bool system_monitor_filter_changed(
	const system_monitor_render_cache*cache,const system_monitor_app*app
){
	return cache->filter_length!=app->model.filter_length||
		(cache->filter_length&&memcmp(
			cache->filter,system_monitor_model_filter_text(&app->model),
			cache->filter_length
		));
}

static bool system_monitor_toolbar_changed(
	const system_monitor_render_cache*cache,const system_monitor_app*app,
	bool selected_present
){
	return cache->paused!=app->model.paused||
		cache->filter_editing!=app->filter_editing||
		cache->pressed_hit!=app->pressed_hit||
		cache->selected_present!=selected_present||
		system_monitor_filter_changed(cache,app);
}

static int system_monitor_render_cache_reserve(
	system_monitor_render_cache*cache,size_t rows,size_t filter_length
){
	system_monitor_cached_row*entries;
	char*filter;
	size_t capacity;
	if(rows>cache->row_capacity){
		capacity=cache->row_capacity?:16U;
		while(capacity<rows){
			if(capacity>SIZE_MAX/2U){capacity=rows;break;}
			capacity*=2U;
		}
		if(capacity>SIZE_MAX/sizeof(*entries)){errno=EOVERFLOW;return -1;}
		if(!(entries=realloc(cache->rows,capacity*sizeof(*entries))))return -1;
		memset(entries+cache->row_capacity,0,
			(capacity-cache->row_capacity)*sizeof(*entries));
		cache->rows=entries,cache->row_capacity=capacity;
	}
	if(filter_length==SIZE_MAX){errno=EOVERFLOW;return -1;}
	filter_length++;
	if(filter_length<=cache->filter_capacity)return 0;
	capacity=cache->filter_capacity?:64U;
	while(capacity<filter_length){
		if(capacity>SIZE_MAX/2U){capacity=filter_length;break;}
		capacity*=2U;
	}
	if(!(filter=realloc(cache->filter,capacity)))return -1;
	cache->filter=filter,cache->filter_capacity=capacity;
	return 0;
}

static bool system_monitor_rows_semantics_changed(
	const system_monitor_render_cache*cache,const system_monitor_app*app
){
	for(size_t row=0;row<app->model.visible_rows;row++){
		size_t index=0;
		const system_monitor_process*process=system_monitor_render_process(app,row,&index);
		bool selected=process&&index==app->model.selected_view;
		if(row>=cache->row_count||!system_monitor_cached_row_semantics_match(
			&cache->rows[row],process,selected
		))return true;
	}
	return cache->row_count!=app->model.visible_rows;
}

int system_monitor_render_cache_prepare(
	system_monitor_app*app,system_monitor_render_plan*plan
){
	system_monitor_render_cache*cache;
	const system_monitor_process*selected;
	bool selected_present;
	if(!app||!plan){errno=EINVAL;return -1;}
	if(!(cache=app->render_cache)){
		if(!(cache=calloc(1,sizeof(*cache))))return -1;
		app->render_cache=cache;
	}
	if(system_monitor_render_cache_reserve(
		cache,app->model.visible_rows,app->model.filter_length
	)<0)return -1;
	selected=system_monitor_model_selected(&app->model);
	selected_present=selected!=NULL;
	*plan=(system_monitor_render_plan){0};
	plan->full=!cache->valid||cache->width!=app->canvas.width||
		cache->height!=app->canvas.height||cache->confirmation!=app->model.confirmation||
		strcmp(cache->error,app->model.error);
	plan->summary=plan->full||system_monitor_summary_changed(cache,app);
	plan->toolbar=plan->full||system_monitor_toolbar_changed(cache,app,selected_present);
	plan->table_header=plan->full||cache->sort!=app->model.sort||
		cache->ascending!=app->model.ascending;
	plan->details=plan->full||!system_monitor_cached_details_match(
		&cache->details,selected
	);
	plan->accessibility=plan->full||plan->toolbar||plan->details||
		cache->cpu_basis_points!=app->model.cpu_basis_points||
		cache->view_count!=app->model.view_count||
		cache->runnable!=app->model.snapshot.runnable||
		cache->focused_id!=app->accessibility.focused_id||
		system_monitor_rows_semantics_changed(cache,app);
	return 0;
}

bool system_monitor_render_cache_row_changed(
	const system_monitor_app*app,size_t row
){
	const system_monitor_render_cache*cache;
	const system_monitor_process*process;
	size_t index=0;
	bool selected;
	if(!app||!(cache=app->render_cache)||!cache->valid||row>=cache->row_count)return true;
	process=system_monitor_render_process(app,row,&index);
	selected=process&&index==app->model.selected_view;
	return !system_monitor_cached_row_matches(&cache->rows[row],process,selected);
}

static void system_monitor_cached_row_capture(
	system_monitor_cached_row*cached,const system_monitor_process*process,
	bool selected
){
	memset(cached,0,sizeof(*cached));
	if(!process)return;
	cached->pid=process->identity.pid;
	cached->start_ticks=process->identity.start_ticks;
	cached->cpu_basis_points=process->cpu_basis_points;
	cached->memory_basis_points=process->memory_basis_points;
	cached->state=process->state;
	cached->selected=selected,cached->present=true;
	strlcpy(cached->name,process->identity.name,sizeof(cached->name));
	strlcpy(cached->command,process->command,sizeof(cached->command));
}

static void system_monitor_cached_details_capture(
	system_monitor_cached_details*cached,const system_monitor_process*process
){
	memset(cached,0,sizeof(*cached));
	if(!process)return;
	cached->pid=process->identity.pid,cached->ppid=process->ppid;
	cached->start_ticks=process->identity.start_ticks;
	cached->rss_kib=process->rss_kib;
	cached->memory_basis_points=process->memory_basis_points;
	cached->state=process->state,cached->present=true;
	strlcpy(cached->name,process->identity.name,sizeof(cached->name));
	strlcpy(cached->command,process->command,sizeof(cached->command));
}

int system_monitor_render_cache_capture(system_monitor_app*app){
	system_monitor_render_cache*cache;
	const system_monitor_process*selected;
	if(!app||!(cache=app->render_cache)){errno=EINVAL;return -1;}
	if(system_monitor_render_cache_reserve(
		cache,app->model.visible_rows,app->model.filter_length
	)<0)return -1;
	for(size_t row=0;row<app->model.visible_rows;row++){
		size_t index=0;
		const system_monitor_process*process=system_monitor_render_process(app,row,&index);
		system_monitor_cached_row_capture(
			&cache->rows[row],process,process&&index==app->model.selected_view
		);
	}
	for(size_t row=app->model.visible_rows;row<cache->row_count;row++)
		memset(&cache->rows[row],0,sizeof(cache->rows[row]));
	cache->row_count=app->model.visible_rows;
	cache->filter_length=app->model.filter_length;
	memcpy(cache->filter,system_monitor_model_filter_text(&app->model),cache->filter_length+1U);
	cache->view_count=app->model.view_count;
	cache->memory_total_kib=app->model.snapshot.memory_total_kib;
	cache->memory_available_kib=app->model.snapshot.memory_available_kib;
	cache->focused_id=app->accessibility.focused_id;
	cache->cpu_basis_points=app->model.cpu_basis_points;
	memcpy(cache->load_milli,app->model.load_milli,sizeof(cache->load_milli));
	cache->runnable=app->model.snapshot.runnable;
	cache->width=app->canvas.width,cache->height=app->canvas.height;
	selected=system_monitor_model_selected(&app->model);
	system_monitor_cached_details_capture(&cache->details,selected);
	cache->sort=app->model.sort,cache->confirmation=app->model.confirmation;
	cache->pressed_hit=app->pressed_hit;
	cache->ascending=app->model.ascending,cache->paused=app->model.paused;
	cache->filter_editing=app->filter_editing;
	cache->selected_present=selected!=NULL;
	strlcpy(cache->error,app->model.error,sizeof(cache->error));
	cache->valid=true;
	return 0;
}

void system_monitor_render_cache_reset(system_monitor_app*app){
	if(app&&app->render_cache)app->render_cache->valid=false;
}

void system_monitor_render_cache_destroy(system_monitor_app*app){
	if(!app||!app->render_cache)return;
	free(app->render_cache->rows);
	free(app->render_cache->filter);
	free(app->render_cache);
	app->render_cache=NULL;
}
