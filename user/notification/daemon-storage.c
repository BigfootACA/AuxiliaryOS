/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

notification_waiter*notification_waiter_add_app(
	notification_daemon*daemon,const char*app
){
	notification_waiter*waiters,*waiter;
	size_t app_count=0;
	size_t capacity;
	if(!daemon||(app&&strlen(app)>NOTIFICATION_APP_MAX)){
		errno=EINVAL;
		return NULL;
	}
	if(daemon->waiter_count>=NOTIFICATION_WAITER_MAX){
		errno=ENOSPC;
		return NULL;
	}
	if(app){
		for(size_t index=0;index<daemon->waiter_count;index++)
			if(!strcmp(daemon->waiters[index].app,app))app_count++;
		if(app_count>=NOTIFICATION_WAITER_APP_MAX){
			errno=ENOSPC;
			return NULL;
		}
	}
	capacity=daemon->waiter_capacity?:NOTIFICATION_WAITER_INITIAL_CAPACITY;
	if(daemon->waiter_count==daemon->waiter_capacity){
		if(daemon->waiter_capacity){
			if(capacity>SIZE_MAX/2U){errno=EOVERFLOW;return NULL;}
			capacity*=2U;
		}
		if(capacity>SIZE_MAX/sizeof(*waiters)){errno=EOVERFLOW;return NULL;}
		waiters=realloc(daemon->waiters,capacity*sizeof(*waiters));
		if(!waiters)return NULL;
		daemon->waiters=waiters,daemon->waiter_capacity=capacity;
	}
	waiter=&daemon->waiters[daemon->waiter_count++];
	memset(waiter,0,sizeof(*waiter));
	if(app)strlcpy(waiter->app,app,sizeof(waiter->app));
	waiter->close_reason=NOTIFICATION_CLOSE_CLOSED;
	waiter->action_index=NOTIFICATION_ACTION_NONE;
	return waiter;
}

notification_waiter*notification_waiter_add(notification_daemon*daemon){
	return notification_waiter_add_app(daemon,NULL);
}

notification_waiter*notification_waiter_find(
	notification_daemon*daemon,uint32_t id,uint64_t bus,const char*app
){
	if(!daemon||!id||!bus)return NULL;
	for(size_t index=0;index<daemon->waiter_count;index++){
		notification_waiter*waiter=&daemon->waiters[index];
		if(waiter->id!=id||waiter->bus!=bus)continue;
		if(app&&strcmp(waiter->app,app))continue;
		return waiter;
	}
	return NULL;
}

void notification_waiter_remove(notification_daemon*daemon,size_t index){
	if(index>=daemon->waiter_count)return;
	if(index+1U<daemon->waiter_count)memmove(
		&daemon->waiters[index],&daemon->waiters[index+1U],
		(daemon->waiter_count-index-1U)*sizeof(daemon->waiters[0])
	);
	daemon->waiter_count--;
	memset(&daemon->waiters[daemon->waiter_count],0,sizeof(daemon->waiters[0]));
}

static int notification_poll_reserve(notification_daemon*daemon,size_t required){
	struct pollfd*fds;
	notification_poll_map*map;
	size_t capacity=daemon->poll_capacity?:NOTIFICATION_POLL_INITIAL_CAPACITY;
	if(required<=daemon->poll_capacity)return 0;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){errno=EOVERFLOW;return -1;}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*fds)||capacity>SIZE_MAX/sizeof(*map)){
		errno=EOVERFLOW;
		return -1;
	}
	if(!(fds=malloc(capacity*sizeof(*fds))))return -1;
	if(!(map=malloc(capacity*sizeof(*map)))){
		int saved=errno;
		free(fds);
		errno=saved;
		return -1;
	}
	free(daemon->poll_fds),free(daemon->poll_map);
	daemon->poll_fds=fds,daemon->poll_map=map,daemon->poll_capacity=capacity;
	return 0;
}

int notification_poll_build(notification_daemon*daemon,size_t*result){
	size_t required=1,count=0;
	struct pollfd*fds;
	notification_poll_map*map;
	for(size_t index=0;index<daemon->output_count;index++)
		if(daemon->outputs[index]->active){
			if(required==SIZE_MAX){errno=EOVERFLOW;return -1;}
			required++;
		}
	if(notification_poll_reserve(daemon,required)<0)return -1;
	fds=daemon->poll_fds,map=daemon->poll_map;
	fds[count]=(struct pollfd){.fd=daemon->bus,.events=POLLIN};
	map[count++]=(notification_poll_map){.kind=NOTIFICATION_POLL_BUS};
	for(size_t index=0;index<daemon->output_count;index++){
		notification_output*output=daemon->outputs[index];
		if(!output->active)continue;
		fds[count]=(struct pollfd){.fd=gui_window_client_poll_fd(aux_lv_window_client(output->window)),.events=POLLIN};
		map[count++]=(notification_poll_map){.kind=NOTIFICATION_POLL_OUTPUT,.index=index};
	}
	*result=count;
	return 0;
}
