/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/task-stack.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

typedef struct desktop_task_activity_record desktop_task_activity_record;

struct desktop_task_activity_record{
	desktop_activity_id id;
	enum desktop_task_activity_state state;
	desktop_return_token return_token;
	bool modal;
	bool ime;
	bool view_handler;
	char component[DESKTOP_TASK_COMPONENT_MAX];
};

struct desktop_task{
	desktop_task_id id;
	desktop_task_activity_record*activities;
	size_t count;
	size_t capacity;
	bool focused;
	bool background;
};

static desktop_task*task_find(
	desktop_task_manager*manager,desktop_task_id id
){
	if(!manager||!id)return NULL;
	for(size_t index=0;index<manager->task_count;index++)
		if(manager->tasks[index].id==id)return &manager->tasks[index];
	return NULL;
}

static const desktop_task*task_find_const(
	const desktop_task_manager*manager,desktop_task_id id
){
	if(!manager||!id)return NULL;
	for(size_t index=0;index<manager->task_count;index++)
		if(manager->tasks[index].id==id)return &manager->tasks[index];
	return NULL;
}

static desktop_task*task_find_component(
	desktop_task_manager*manager,const char*component
){
	if(!manager||!component)return NULL;
	for(size_t index=0;index<manager->task_count;index++){
		desktop_task*task=&manager->tasks[index];
		if(task->count&&!strcmp(task->activities[0].component,component))
			return task;
	}
	return NULL;
}

static size_t activity_find(
	const desktop_task*task,desktop_activity_id id
){
	if(!task||!id)return SIZE_MAX;
	for(size_t index=0;index<task->count;index++)
		if(task->activities[index].id==id)return index;
	return SIZE_MAX;
}

static int task_reserve(desktop_task*task,size_t required,size_t maximum){
	desktop_task_activity_record*activities;
	size_t capacity;
	if(required>maximum){errno=ENOSPC;return -1;}
	if(required<=task->capacity)return 0;
	capacity=task->capacity?:4U;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){capacity=required;break;}
		capacity*=2U;
	}
	if(capacity>maximum)capacity=maximum;
	if(capacity>SIZE_MAX/sizeof(*activities)){errno=EOVERFLOW;return -1;}
	if(!(activities=realloc(task->activities,capacity*sizeof(*activities))))
		return -1;
	task->activities=activities,task->capacity=capacity;
	return 0;
}

static int manager_reserve(desktop_task_manager*manager,size_t required){
	desktop_task*tasks;
	size_t capacity;
	if(required>manager->max_tasks){errno=ENOSPC;return -1;}
	if(required<=manager->task_capacity)return 0;
	capacity=manager->task_capacity?:4U;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){capacity=required;break;}
		capacity*=2U;
	}
	if(capacity>manager->max_tasks)capacity=manager->max_tasks;
	if(capacity>SIZE_MAX/sizeof(*tasks)){errno=EOVERFLOW;return -1;}
	if(!(tasks=realloc(manager->tasks,capacity*sizeof(*tasks))))return -1;
	manager->tasks=tasks,manager->task_capacity=capacity;
	return 0;
}

static int manager_new_task(
	desktop_task_manager*manager,desktop_task_id requested,	desktop_task**result
){
	desktop_task_id id;
	if(!manager||!result){errno=EINVAL;return -1;}
	if(manager->task_count>=manager->max_tasks){errno=ENOSPC;return -1;}
	if(requested){
		if(task_find(manager,requested)){errno=EEXIST;return -1;}
		id=requested;
		if(id>=manager->next_task){
			if(id==UINT64_MAX){errno=EOVERFLOW;return -1;}
			manager->next_task=id+1U;
		}
	}else{
		if(!manager->next_task||manager->next_task==UINT64_MAX){
			errno=EOVERFLOW;
			return -1;
		}
		id=manager->next_task++;
	}
	if(manager_reserve(manager,manager->task_count+1U)<0)return -1;
	*result=&manager->tasks[manager->task_count++];
	**result=(desktop_task){.id=id};
	return 0;
}

static int manager_next_activity(
	desktop_task_manager*manager,desktop_activity_id*id
){
	if(!manager||!id){errno=EINVAL;return -1;}
	if(!manager->next_activity||manager->next_activity==UINT64_MAX){
		errno=EOVERFLOW;
		return -1;
	}
	*id=manager->next_activity++;
	return 0;
}

static int manager_next_return(
	desktop_task_manager*manager,desktop_return_token*token
){
	if(!manager||!token){errno=EINVAL;return -1;}
	if(!manager->next_return||manager->next_return==UINT64_MAX){
		errno=EOVERFLOW;
		return -1;
	}
	*token=manager->next_return++;
	return 0;
}

static void manager_focus(desktop_task_manager*manager,desktop_task*selected){
	for(size_t index=0;index<manager->task_count;index++){
		desktop_task*task=&manager->tasks[index];
		if(task->focused&&task->count)
			task->activities[task->count-1U].state=DESKTOP_TASK_ACTIVITY_PAUSED;
		task->focused=false;
	}
	selected->focused=true;
	selected->background=false;
}

static void manager_drop_task(
	desktop_task_manager*manager,desktop_task*task
){
	size_t index;
	if(!manager||!task||!manager->task_count)return;
	index=(size_t)(task-manager->tasks);
	if(index>=manager->task_count)return;
	free(task->activities);
	memmove(task,task+1,(manager->task_count-index-1U)*sizeof(*task));
	manager->task_count--;
}

static int validate_component(const char*component){
	if(!component||!component[0]){errno=EINVAL;return -1;}
	if(strnlen(component,DESKTOP_TASK_COMPONENT_MAX)>=
		DESKTOP_TASK_COMPONENT_MAX){
		errno=ENAMETOOLONG;
		return -1;
	}
	return 0;
}

int desktop_task_manager_init(
	desktop_task_manager*manager,size_t max_tasks,size_t max_activities
){
	if(!manager){errno=EINVAL;return -1;}
	if(!max_tasks)max_tasks=DESKTOP_TASK_DEFAULT_MAX_TASKS;
	if(!max_activities)max_activities=DESKTOP_TASK_DEFAULT_MAX_ACTIVITIES;
	if(!max_tasks||!max_activities){errno=EINVAL;return -1;}
	*manager=(desktop_task_manager){
		.max_tasks=max_tasks,
		.max_activities=max_activities,
		.next_task=1,
		.next_activity=1,
		.next_return=1,
	};
	return 0;
}

void desktop_task_manager_destroy(desktop_task_manager*manager){
	if(!manager)return;
	for(size_t index=0;index<manager->task_count;index++)
		free(manager->tasks[index].activities);
	free(manager->tasks);
	*manager=(desktop_task_manager){0};
}

int desktop_task_start(
	desktop_task_manager*manager,
	const struct desktop_task_start_request*request,
	struct desktop_task_start_result*result
){
	desktop_task*task=NULL;
	desktop_task*source;
	desktop_task_activity_record*top;
	desktop_task_activity_record*activity;
	size_t target=SIZE_MAX;
	desktop_return_token return_token=0;
	desktop_activity_id activity_id;
	bool created=false;
	bool new_task=false;
	if(!manager||!request||!result){errno=EINVAL;return -1;}
	*result=(struct desktop_task_start_result){0};
	if(request->mode>DESKTOP_TASK_LAUNCH_SINGLE_TASK){errno=EINVAL;return -1;}
	if(validate_component(request->component)<0)return -1;
	if(request->new_instance&&!request->supports_multiple){errno=EPERM;return -1;}
	if(request->source_task){
		source=task_find(manager,request->source_task);
		if(!source||!request->source_activity||
			activity_find(source,request->source_activity)==SIZE_MAX){
			errno=EPERM;
			return -1;
		}
	}
	if(request->new_instance){
		if(request->task&&task_find(manager,request->task)){
			errno=EEXIST;
			return -1;
		}
		if(manager_new_task(manager,request->task,&task)<0)return -1;
		created=true,new_task=true;
	}else if(request->task){
		task=task_find(manager,request->task);
		if(!task){
			if(manager_new_task(manager,request->task,&task)<0)return -1;
			created=true,new_task=true;
		}
	}else if(request->mode==DESKTOP_TASK_LAUNCH_SINGLE_TASK){
		task=task_find_component(manager,request->component);
		if(!task){
			if(manager_new_task(manager,0,&task)<0)return -1;
			created=true,new_task=true;
		}
	}else{
		task=task_find_component(manager,request->component);
		if(!task){
			if(manager_new_task(manager,0,&task)<0)return -1;
			created=true,new_task=true;
		}
	}
	if(request->mode==DESKTOP_TASK_LAUNCH_SINGLE_TASK&&!created){
		for(size_t index=0;index<task->count;index++)
			if(!strcmp(task->activities[index].component,request->component)){
				target=index;
				break;
			}
		if(target!=SIZE_MAX){
			result->popped=task->count-target-1U;
			task->count=target+1U;
			task->activities[target].state=DESKTOP_TASK_ACTIVITY_RESUMED;
			for(size_t index=0;index<target;index++)
				task->activities[index].state=DESKTOP_TASK_ACTIVITY_STOPPED;
			manager_focus(manager,task);
			result->task=task->id;
			result->activity=task->activities[target].id;
			result->action=DESKTOP_TASK_START_REUSED_SINGLE_TASK;
			return 0;
		}
	}
	if(!created&&request->mode==DESKTOP_TASK_LAUNCH_SINGLE_TOP&&task->count&&
		!strcmp(task->activities[task->count-1U].component,request->component)){
		top=&task->activities[task->count-1U];
		top->state=DESKTOP_TASK_ACTIVITY_RESUMED;
		manager_focus(manager,task);
		result->task=task->id;
		result->activity=top->id;
		result->action=DESKTOP_TASK_START_DELIVERED_TOP;
		return 0;
	}
	if(task_reserve(task,task->count+1U,manager->max_activities)<0){
		if(new_task)manager_drop_task(manager,task);
		return -1;
	}
	if(manager_next_activity(manager,&activity_id)<0){
		if(new_task)manager_drop_task(manager,task);
		return -1;
	}
	if(request->source_task&&manager_next_return(manager,&return_token)<0){
		if(new_task)manager_drop_task(manager,task);
		return -1;
	}
	if(task->count)
		task->activities[task->count-1U].state=DESKTOP_TASK_ACTIVITY_STOPPED;
	activity=&task->activities[task->count++];
	*activity=(desktop_task_activity_record){
		.id=activity_id,
		.state=DESKTOP_TASK_ACTIVITY_RESUMED,
		.return_token=return_token,
	};
	memcpy(activity->component,request->component,strlen(request->component)+1U);
	manager_focus(manager,task);
	result->task=task->id;
	result->activity=activity->id;
	result->return_token=return_token;
	result->action=DESKTOP_TASK_START_PUSHED;
	result->task_created=created;
	return 0;
}

int desktop_task_activate(desktop_task_manager*manager,desktop_task_id id){
	desktop_task*task=task_find(manager,id);
	if(!task){errno=ENOENT;return -1;}
	if(!task->count){errno=ENOENT;return -1;}
	manager_focus(manager,task);
	task->activities[task->count-1U].state=DESKTOP_TASK_ACTIVITY_RESUMED;
	return 0;
}

int desktop_task_set_focused(
	desktop_task_manager*manager,desktop_task_id id,bool focused
){
	desktop_task*task=task_find(manager,id);
	if(!task){errno=ENOENT;return -1;}
	if(focused){
		if(!task->count){errno=ENOENT;return -1;}
		manager_focus(manager,task);
		task->activities[task->count-1U].state=DESKTOP_TASK_ACTIVITY_RESUMED;
	}else task->focused=false;
	return 0;
}

int desktop_task_set_back_state(
	desktop_task_manager*manager,desktop_task_id id,
	desktop_activity_id activity,bool modal,bool ime,bool view_handler
){
	desktop_task*task=task_find(manager,id);
	if(!task){errno=ENOENT;return -1;}
	if(!task->count||task->activities[task->count-1U].id!=activity){
		errno=EPERM;
		return -1;
	}
	task->activities[task->count-1U].modal=modal;
	task->activities[task->count-1U].ime=ime;
	task->activities[task->count-1U].view_handler=view_handler;
	return 0;
}

int desktop_task_back(
	desktop_task_manager*manager,desktop_task_id id,
	struct desktop_task_back_result*result
){
	desktop_task*task=task_find(manager,id);
	desktop_task_activity_record*top;
	if(!manager||!result){errno=EINVAL;return -1;}
	*result=(struct desktop_task_back_result){.task=id};
	if(!task){errno=ENOENT;return -1;}
	if(!task->focused){errno=EPERM;return -1;}
	if(!task->count){errno=ENOENT;return -1;}
	top=&task->activities[task->count-1U];
	result->activity=top->id;
	if(top->modal){
		top->modal=false;
		result->action=DESKTOP_TASK_BACK_MODAL;
		return 0;
	}
	if(top->ime){
		top->ime=false;
		result->action=DESKTOP_TASK_BACK_IME;
		return 0;
	}
	if(top->view_handler){
		top->view_handler=false;
		result->action=DESKTOP_TASK_BACK_VIEW;
		return 0;
	}
	if(task->count>1U){
		task->count--;
		task->activities[task->count-1U].state=DESKTOP_TASK_ACTIVITY_RESUMED;
		result->revealed=task->activities[task->count-1U].id;
		result->action=DESKTOP_TASK_BACK_ACTIVITY;
		return 0;
	}
	top->state=DESKTOP_TASK_ACTIVITY_STOPPED;
	task->focused=false;
	task->background=true;
	result->action=DESKTOP_TASK_BACK_TASK;
	return 0;
}

static int return_token_check(
	desktop_task_manager*manager,desktop_task_id task_id,
	desktop_activity_id activity_id,desktop_return_token token,
	desktop_task_activity_record**activity
){
	desktop_task*task;
	if(!manager||!activity||!token){errno=EINVAL;return -1;}
	task=task_find(manager,task_id);
	if(!task){errno=ENOENT;return -1;}
	for(size_t index=0;index<task->count;index++)
		if(task->activities[index].id==activity_id){
			*activity=&task->activities[index];
			if((*activity)->return_token!=token){errno=EPERM;return -1;}
			return 0;
		}
	errno=ENOENT;
	return -1;
}

int desktop_task_consume_return(
	desktop_task_manager*manager,desktop_task_id task,
	desktop_activity_id activity,desktop_return_token token
){
	desktop_task_activity_record*target;
	if(return_token_check(manager,task,activity,token,&target)<0)return -1;
	target->return_token=0;
	return 0;
}

int desktop_task_cancel_return(
	desktop_task_manager*manager,desktop_task_id task,
	desktop_activity_id activity,desktop_return_token token
){
	return desktop_task_consume_return(manager,task,activity,token);
}

int desktop_task_summary(
	const desktop_task_manager*manager,desktop_task_id id,
	struct desktop_task_summary*summary
){
	const desktop_task*task;
	if(!manager||!summary){errno=EINVAL;return -1;}
	task=task_find_const(manager,id);
	if(!task){errno=ENOENT;return -1;}
	*summary=(struct desktop_task_summary){
		.id=task->id,
		.activity_count=task->count,
		.top=task->count?task->activities[task->count-1U].id:0,
		.focused=task->focused,
		.background=task->background,
	};
	return 0;
}

int desktop_task_activity(
	const desktop_task_manager*manager,desktop_task_id id,size_t index,
	struct desktop_task_activity_info*info
){
	const desktop_task*task;
	const desktop_task_activity_record*activity;
	if(!manager||!info){errno=EINVAL;return -1;}
	task=task_find_const(manager,id);
	if(!task){errno=ENOENT;return -1;}
	if(index>=task->count){errno=ERANGE;return -1;}
	activity=&task->activities[index];
	*info=(struct desktop_task_activity_info){
		.id=activity->id,
		.state=activity->state,
		.return_token=activity->return_token,
		.modal=activity->modal,
		.ime=activity->ime,
		.view_handler=activity->view_handler,
	};
	memcpy(info->component,activity->component,sizeof(info->component));
	return 0;
}
