/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"session.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<ipcbus.h>
#include<sys/window.h>

#define DESKTOP_SESSION_DISPLAY_INITIAL_CAPACITY 4U
#define DESKTOP_SESSION_OUTPUT_MAX 64U

/* The outputs the kernel lists at /kernel/window, as {index, path} each. */
static int session_bus_output_list(void*opaque,unsigned*outputs,uint64_t*generations,size_t capacity){
	ipcbus_result result={0};
	size_t count,found=0;
	int bus,saved=0;
	(void)opaque;
	if((bus=ipcbus_create())<0)return -1;
	if(ipcbus_call_method(bus,"/kernel/window","Outputs",NULL,&result)<0){
		saved=errno;
		ipcbus_destroy(bus);
		errno=saved;
		return -1;
	}
	if(result.status<0)saved=-result.status;
	else if(ipcbus_view_type(result.value)!=IPCBUS_TYPE_ARRAY&&
		(ipcbus_view_type(result.value)!=IPCBUS_TYPE_MAP||
		 ipcbus_view_type(ipcbus_view_get(result.value,"outputs"))!=IPCBUS_TYPE_ARRAY))saved=EPROTO;
	else{
		ipcbus_view rows=ipcbus_view_type(result.value)==IPCBUS_TYPE_MAP?
			ipcbus_view_get(result.value,"outputs"):result.value;
		count=ipcbus_view_count(rows);
		for(size_t index=0;index<count;index++){
			int64_t output,generation;
				ipcbus_view entry=ipcbus_view_at(rows,index);
			if(!ipcbus_view_int(ipcbus_view_get(entry,"index"),&output)||
				output<0||output>WINDOW_OUTPUT_INDEX_MAX)continue;
			if(found<capacity){
				outputs[found]=(unsigned)output;
				if(generations)generations[found]=ipcbus_view_int(ipcbus_view_get(entry,"generation"),
					&generation)&&generation>=0?(uint64_t)generation:UINT64_MAX;
			}
			found++;
		}
	}
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	if(saved){errno=saved;return -1;}
	if(found>INT_MAX){errno=EOVERFLOW;return -1;}
	return (int)found;
}

static int session_bus_outputs(void*opaque,unsigned*outputs,size_t capacity){
	return session_bus_output_list(opaque,outputs,NULL,capacity);
}
static const desktop_session_output_ops session_bus_output_ops={
	.list=session_bus_outputs,
	.list_generations=session_bus_output_list,
};

static bool session_has_display(
	const desktop_session_options*options,unsigned display
){
	for(size_t index=0;index<options->display_count;index++)
		if(options->displays[index].id==display)return true;
	return false;
}

int desktop_session_display_add(
	desktop_session_options*options,const char*text,unsigned display
){
	desktop_session_display*displays;
	size_t capacity,length;
	if(!options||!text||!text[0]||display>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	length=strlen(text);
	if(length>=sizeof(options->displays[0].text)){errno=ENAMETOOLONG;return -1;}
	if(session_has_display(options,display)){errno=EEXIST;return -1;}
	if(options->display_count==SIZE_MAX){errno=EOVERFLOW;return -1;}
	if(options->display_count==options->display_capacity){
		capacity=options->display_capacity?:DESKTOP_SESSION_DISPLAY_INITIAL_CAPACITY;
		while(capacity<=options->display_count){
			if(capacity>SIZE_MAX/2U){capacity=options->display_count+1U;break;}
			capacity*=2U;
		}
		if(capacity>SIZE_MAX/sizeof(*displays)){errno=EOVERFLOW;return -1;}
		if(!(displays=realloc(options->displays,capacity*sizeof(*displays))))return -1;
		options->displays=displays,options->display_capacity=capacity;
	}
	options->displays[options->display_count]=(desktop_session_display){.id=display,.present=true};
	memcpy(options->displays[options->display_count].text,text,length+1U);
	options->display_count++;
	return 0;
}

static void session_sort_displays(desktop_session_options*options){
	for(size_t index=1;index<options->display_count;index++){
		desktop_session_display display=options->displays[index];
		size_t position=index;
		while(position&&display.id<options->displays[position-1U].id){
			options->displays[position]=options->displays[position-1U];
			position--;
		}
		options->displays[position]=display;
	}
}

static int session_validate_input_displays(const desktop_session_options*options){
	for(size_t index=0;index<options->input_count;index++)
		if(options->inputs[index].display_bound&&
			!session_has_display(options,options->inputs[index].display_id)){
			errno=EINVAL;
			return -1;
		}
	return 0;
}

static void session_clear_displays(desktop_session_options*options){
	free(options->displays);
	options->displays=NULL;
	options->display_count=0;
	options->display_capacity=0;
}

int desktop_session_refresh_displays(
	desktop_session_options*options,
	const desktop_session_output_ops*ops,void*opaque
){
	unsigned outputs[DESKTOP_SESSION_OUTPUT_MAX];
	uint64_t generations[DESKTOP_SESSION_OUTPUT_MAX];
	int count,saved=0;
	if(!options){errno=EINVAL;return -1;}
	if(!ops)ops=&session_bus_output_ops;
	if(!ops->list&&!ops->list_generations){errno=EINVAL;return -1;}
	for(size_t index=0;index<DESKTOP_SESSION_OUTPUT_MAX;index++)generations[index]=UINT64_MAX;
	count=ops->list_generations?ops->list_generations(opaque,outputs,generations,DESKTOP_SESSION_OUTPUT_MAX):
		ops->list(opaque,outputs,DESKTOP_SESSION_OUTPUT_MAX);
	if(count<0)return -1;
	if((size_t)count>DESKTOP_SESSION_OUTPUT_MAX)count=DESKTOP_SESSION_OUTPUT_MAX;
	for(size_t index=0;index<options->display_count;index++)options->displays[index].present=false;
	for(int index=0;index<count&&!saved;index++){
		char text[DESKTOP_SESSION_DISPLAY_TEXT_MAX];
		int written;
		if(outputs[index]>WINDOW_OUTPUT_INDEX_MAX)continue;
		written=snprintf(text,sizeof(text),"%u",outputs[index]);
		if(written<0||(size_t)written>=sizeof(text))saved=EOVERFLOW;
		else if(desktop_session_display_add(options,text,outputs[index])<0&&errno!=EEXIST)saved=errno;
		for(size_t slot=0;slot<options->display_count;slot++){
			desktop_session_display*display=&options->displays[slot];
			if(display->id!=outputs[index])continue;
			display->present=true;
			if(generations[index]==UINT64_MAX)continue;
			/* A known output with a new mode or rotation needs its services laid out again. */
			if(display->generation_known&&display->generation!=generations[index])
				display->relayout=true;
			display->generation=generations[index],display->generation_known=true;
		}
	}
	if(saved){errno=saved;return -1;}
	return 0;
}

int desktop_session_discover_displays(
	desktop_session_options*options,
	const desktop_session_output_ops*ops,void*opaque
){
	int saved=0;
	if(!options){errno=EINVAL;return -1;}
	if(options->display_count)return session_validate_input_displays(options);
	if(desktop_session_refresh_displays(options,ops,opaque)<0)saved=errno;
	if(!saved&&!options->display_count)saved=ENODEV;
	if(!saved){
		session_sort_displays(options);
		if(session_validate_input_displays(options)<0)saved=errno;
	}
	if(saved){
		session_clear_displays(options);
		errno=saved;
		return -1;
	}
	return 0;
}
