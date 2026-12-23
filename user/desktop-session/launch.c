/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"session.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static desktop_session_launch_context**desktop_session_launch_contexts;
static size_t desktop_session_launch_context_count;

static void desktop_session_launch_context_remove(size_t index){
	(void)ipcbus_close(desktop_session_launch_contexts[index]->method);
	free(desktop_session_launch_contexts[index]);
	memmove(&desktop_session_launch_contexts[index],
		&desktop_session_launch_contexts[index+1],
		(desktop_session_launch_context_count-index-1U)*sizeof(*desktop_session_launch_contexts));
	--desktop_session_launch_context_count;
}

void desktop_session_launch_contexts_close(void){
	while(desktop_session_launch_context_count)
		desktop_session_launch_context_remove(desktop_session_launch_context_count-1U);
	free(desktop_session_launch_contexts);
	desktop_session_launch_contexts=NULL;
}

/* Whether the method still serves the route of its display. */
static bool desktop_session_launch_context_current(
	const desktop_session_launch_context*context,
	const desktop_session_display*displays,size_t count
){
	char canonical[24];
	for(size_t index=0;index<count;index++){
		if(displays[index].id!=context->id)continue;
		snprintf(canonical,sizeof(canonical),"%u",
			desktop_session_display_transport(&displays[index]));
		return displays[index].present&&!strcmp(context->display,canonical);
	}
	return false;
}

static int desktop_session_publish_launch_method(
	int bus,const desktop_session_display*display,ipcbus_method_cb handler
){
	desktop_session_launch_context**contexts;
	desktop_session_launch_context*context;
	char path[96];
	unsigned transport_index=desktop_session_display_transport(display);
	if(!display->present)return 0;
	for(size_t index=0;index<desktop_session_launch_context_count;index++)
		if(desktop_session_launch_contexts[index]->id==display->id)return 0;
	if(desktop_session_launch_path(path,sizeof(path),transport_index)<0)return -1;
	if(!(context=calloc(1,sizeof(*context))))return -1;
	if(!(contexts=realloc(desktop_session_launch_contexts,
		(desktop_session_launch_context_count+1U)*sizeof(*contexts)))){free(context);return -1;}
	desktop_session_launch_contexts=contexts;
	context->id=display->id;
	snprintf(context->display,sizeof(context->display),"%u",transport_index);
	context->method=ipcbus_create_method(bus,path,"LaunchApp",handler,context);
	if(context->method<0){free(context);return -1;}
	if(ipcbus_chmod(context->method,0510)<0){
		int saved=errno;
		(void)ipcbus_close(context->method);
		free(context);
		errno=saved;
		return -1;
	}
	desktop_session_launch_contexts[desktop_session_launch_context_count++]=context;
	return 0;
}

/* Displays may swap routes, so every stale method closes before a new one claims its path. */
int desktop_session_publish_launch_methods(
	int bus,const desktop_session_display*displays,size_t count,ipcbus_method_cb handler
){
	int saved=0;
	for(size_t index=desktop_session_launch_context_count;index--;)
		if(!desktop_session_launch_context_current(
			desktop_session_launch_contexts[index],displays,count
		))desktop_session_launch_context_remove(index);
	for(size_t index=0;index<count;index++)
		if(desktop_session_publish_launch_method(bus,&displays[index],handler)<0&&!saved)
			saved=errno;
	if(!saved)return 0;
	errno=saved;
	return -1;
}
