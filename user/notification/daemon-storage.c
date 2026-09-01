/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

static int notification_client_reserve(notification_daemon*daemon,size_t required){
	notification_connection*clients;
	size_t capacity=daemon->client_capacity?:NOTIFICATION_CLIENT_INITIAL_CAPACITY;
	if(required<=daemon->client_capacity)return 0;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){errno=EOVERFLOW;return -1;}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*clients)){errno=EOVERFLOW;return -1;}
	clients=realloc(daemon->clients,capacity*sizeof(*clients));
	if(!clients)return -1;
	for(size_t index=daemon->client_capacity;index<capacity;index++){
		memset(&clients[index],0,sizeof(clients[index]));
		clients[index].fd=-1;
	}
	daemon->clients=clients,daemon->client_capacity=capacity;
	return 0;
}

notification_connection*notification_connection_acquire(notification_daemon*daemon){
	size_t index;
	for(index=0;index<daemon->client_capacity;index++)
		if(daemon->clients[index].fd<0)return &daemon->clients[index];
	if(index==SIZE_MAX){errno=EOVERFLOW;return NULL;}
	if(notification_client_reserve(daemon,index+1U)<0)return NULL;
	return &daemon->clients[index];
}

static int notification_poll_reserve(notification_daemon*daemon,size_t required){
	struct pollfd*fds;
	notification_poll_map*map;
	size_t capacity=daemon->poll_capacity?:NOTIFICATION_CLIENT_INITIAL_CAPACITY;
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
	for(size_t index=0;index<daemon->client_capacity;index++)
		if(daemon->clients[index].fd>=0){
			if(required==SIZE_MAX){errno=EOVERFLOW;return -1;}
			required++;
		}
	for(size_t index=0;index<daemon->output_count;index++)
		if(daemon->outputs[index]->active){
			if(required==SIZE_MAX){errno=EOVERFLOW;return -1;}
			required++;
		}
	if(notification_poll_reserve(daemon,required)<0)return -1;
	fds=daemon->poll_fds,map=daemon->poll_map;
	fds[count]=(struct pollfd){.fd=daemon->listen_fd,.events=POLLIN};
	map[count++]=(notification_poll_map){.kind=NOTIFICATION_POLL_LISTENER};
	for(size_t index=0;index<daemon->client_capacity;index++){
		notification_connection*connection=&daemon->clients[index];
		if(connection->fd<0)continue;
		fds[count]=(struct pollfd){
			.fd=connection->fd,
			.events=(short)(connection->replying?POLLOUT:POLLIN),
		};
		map[count++]=(notification_poll_map){.kind=NOTIFICATION_POLL_CLIENT,.index=index};
	}
	for(size_t index=0;index<daemon->output_count;index++){
		notification_output*output=daemon->outputs[index];
		if(!output->active)continue;
		fds[count]=(struct pollfd){.fd=output->window.fd,.events=POLLIN};
		map[count++]=(notification_poll_map){.kind=NOTIFICATION_POLL_OUTPUT,.index=index};
	}
	*result=count;
	return 0;
}
