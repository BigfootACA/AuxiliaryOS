/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"session.h"
#include<conf.h>
#include<gui/form-factor.h>
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<ipcbus.h>
#include<sys/window.h>

#define DESKTOP_SESSION_DISPLAY_INITIAL_CAPACITY 4U
#define DESKTOP_SESSION_OUTPUT_MAX 64U

int desktop_session_output_key(
	char*key,size_t capacity,const char*connector,int64_t edid
){
	int written;
	if(!key||!capacity||!connector||!connector[0]){errno=EINVAL;return -1;}
	written=snprintf(key,capacity,"connector:%s/edid:%lld",connector,(long long)edid);
	if(written<0){errno=EIO;return -1;}
	if((size_t)written>=capacity){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static int session_store_path(char*path,size_t capacity,const char*key){
	int written;
	if(!path||!capacity||!key||!key[0]||!strncmp(key,"legacy:",7)){
		errno=EINVAL;
		return -1;
	}
	written=snprintf(path,capacity,"/desktop/shell/displays/%s/type",key);
	if(written<0||(size_t)written>=capacity){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static int session_parse_stored_mode(const char*text,shell_prefs_mode*mode){
	if(!text||!mode){errno=EINVAL;return -1;}
	if(!strcmp(text,"phone"))*mode=SHELL_PREFS_MODE_MOBILE;
	else if(shell_prefs_parse_mode(text,mode)<0)return -1;
	return 0;
}

static int session_bus_load(void*opaque,const char*key,shell_prefs_mode*mode){
	ipcbus_value*value=NULL;
	const char*text;
	char path[CONF_PATH_MAX];
	int result=0,bus;
	(void)opaque;
	if(!mode||session_store_path(path,sizeof(path),key)<0)return -1;
	*mode=SHELL_PREFS_MODE_AUTO;
	if((bus=ipcbus_create())<0)return -1;
	if(conf_get(bus,CONF_NAMESPACE_SYSTEM,path,&value)==0){
		text=ipcbus_value_as_string(value,NULL);
		if(text&&session_parse_stored_mode(text,mode)<0)result=-1;
	}else if(errno!=ENOENT)result=-1;
	if(result<0&&errno==0)errno=EINVAL;
	ipcbus_value_free(value);
	ipcbus_destroy(bus);
	return result;
}

static int session_mode_from_store(
	const desktop_session_output_ops*ops,void*opaque,const char*key,
	shell_prefs_mode*mode
){
	if(!mode){errno=EINVAL;return -1;}
	*mode=SHELL_PREFS_MODE_AUTO;
	if(!key||!key[0]||!strncmp(key,"legacy:",7))return 0;
	if(ops&&ops->load)return ops->load(opaque,key,mode);
	if(ops)return 0;
	return session_bus_load(NULL,key,mode);
}

static const char*session_store_mode_name(shell_prefs_mode mode){
	return mode==SHELL_PREFS_MODE_MOBILE?"phone":shell_prefs_mode_name(mode);
}

static int session_bus_store(void*opaque,const char*key,shell_prefs_mode mode){
	ipcbus_value*value=NULL;
	char path[CONF_PATH_MAX];
	int bus,r,saved=0;
	(void)opaque;
	if(session_store_path(path,sizeof(path),key)<0){errno=ENOTSUP;return -1;}
	if((bus=ipcbus_create())<0)return -1;
	if(mode==SHELL_PREFS_MODE_AUTO)r=conf_delete(bus,CONF_NAMESPACE_SYSTEM,path);
	else if((value=ipcbus_value_string(session_store_mode_name(mode))))
		r=conf_set(bus,CONF_NAMESPACE_SYSTEM,path,value);
	else r=-1;
	if(r<0)saved=errno;
	ipcbus_value_free(value);
	ipcbus_destroy(bus);
	if(saved)errno=saved;
	return r;
}

static void session_set_auto_mode(
	const desktop_session_options*options,desktop_session_display*display,
	const desktop_session_output*output,const desktop_session_output_ops*ops,
	void*opaque
){
	gui_display_info facts={
		.width=output->geometry.width,.height=output->geometry.height,
		.dpi=output->logical_dpi,.touch=output->touch,.keyboard=output->keyboard,
	};
	shell_prefs_mode requested=SHELL_PREFS_MODE_AUTO;
	gui_form_factor factor;
	(void)session_mode_from_store(ops,opaque,output->key,&requested);
	if(requested==SHELL_PREFS_MODE_AUTO&&display->selection)
		(void)shell_prefs_parse_mode(display->selection,&requested);
	if(requested==SHELL_PREFS_MODE_AUTO&&options&&options->mode[0])
		(void)shell_prefs_parse_mode(options->mode,&requested);
	factor=gui_form_factor_select(requested,&facts);
	if(requested==SHELL_PREFS_MODE_AUTO){
		switch(factor){
		case GUI_FORM_FACTOR_DESKTOP:requested=SHELL_PREFS_MODE_DESKTOP;break;
		case GUI_FORM_FACTOR_TABLET:requested=SHELL_PREFS_MODE_TABLET;break;
		default:requested=SHELL_PREFS_MODE_MOBILE;break;
		}
	}
	display->mode=shell_prefs_mode_name(requested);
}

/* The kernel output transport carries a stable connector key beside its
 * current index.  The index is never used as the saved display identity. */
static int session_bus_output_snapshot(
	void*opaque,desktop_session_output*outputs,size_t capacity
){
	ipcbus_result result={0};
	size_t count,found=0;
	int bus,saved=0;
	(void)opaque;
	if(!outputs&&capacity){errno=EINVAL;return -1;}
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
			ipcbus_view item=ipcbus_view_at(rows,index);
			const char*connector;
			size_t length;
			int64_t output,edid=0,generation=0,attachment=0,rotation=0,width=0,height=0;
			int64_t dpi_x=0,dpi_y=0,physical_dpi=0;
			bool stable=false,touch=false,keyboard=false;
			if(!ipcbus_view_int(ipcbus_view_get(item,"index"),&output)||
				output<0||output>WINDOW_OUTPUT_INDEX_MAX)continue;
			connector=ipcbus_view_string(ipcbus_view_get(item,"connectorKey"),&length);
			if(!connector||!length)
				connector=ipcbus_view_string(ipcbus_view_get(item,"connector"),&length);
			if(!connector||!length)
				connector=ipcbus_view_string(ipcbus_view_get(item,"path"),&length);
			(void)ipcbus_view_bool(ipcbus_view_get(item,"stable"),&stable);
			if(found<capacity){
				desktop_session_output*entry=&outputs[found];
				memset(entry,0,sizeof(*entry));
				if(stable&&connector&&length&&length<=INT_MAX){
					(void)ipcbus_view_int(ipcbus_view_get(item,"edid"),&edid);
					if(desktop_session_output_key(entry->key,sizeof(entry->key),connector,edid)<0){saved=errno;break;}
				}else if(snprintf(entry->key,sizeof(entry->key),"legacy:%lld",(long long)output)<0||
					(size_t)snprintf(entry->key,sizeof(entry->key),"legacy:%lld",(long long)output)>=sizeof(entry->key)){
					saved=EOVERFLOW;break;
				}
				entry->transport_index=(unsigned)output;
				entry->present=true;
				entry->workspace_count=DESKTOP_MULTIMON_MAX_WORKSPACES/2U;
				if((ipcbus_view_int(ipcbus_view_get(item,"outputGeneration"),&generation)||
					ipcbus_view_int(ipcbus_view_get(item,"generation"),&generation))&&generation>0)
					entry->attach_generation=(uint64_t)generation;
				if(ipcbus_view_int(ipcbus_view_get(item,"attachment"),&attachment)&&attachment>0)
					entry->attachment=(uint64_t)attachment;
				if(ipcbus_view_int(ipcbus_view_get(item,"rotation"),&rotation)&&rotation>0&&rotation<360)
					entry->rotation=(uint32_t)rotation;
				if(ipcbus_view_int(ipcbus_view_get(item,"width"),&width)&&width>0&&width<=UINT32_MAX)
					entry->geometry.width=(uint32_t)width;
				if(ipcbus_view_int(ipcbus_view_get(item,"height"),&height)&&height>0&&height<=UINT32_MAX)
					entry->geometry.height=(uint32_t)height;
				entry->workarea=entry->geometry;
				if(ipcbus_view_int(ipcbus_view_get(item,"dpi_x"),&dpi_x)&&dpi_x>0&&dpi_x<=UINT32_MAX)
					entry->logical_dpi=(uint32_t)dpi_x;
				if(ipcbus_view_int(ipcbus_view_get(item,"dpi_y"),&dpi_y)&&dpi_y>0&&dpi_y<=UINT32_MAX)
					entry->physical_dpi=(uint32_t)dpi_y;
				if(ipcbus_view_int(ipcbus_view_get(item,"physical_dpi"),&physical_dpi)&&physical_dpi>0&&physical_dpi<=UINT32_MAX)
					entry->physical_dpi=(uint32_t)physical_dpi;
				(void)ipcbus_view_bool(ipcbus_view_get(item,"touch"),&touch);
				(void)ipcbus_view_bool(ipcbus_view_get(item,"keyboard"),&keyboard);
				entry->touch=touch;
				entry->keyboard=keyboard;
			}
			found++;
		}
	}
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	if(saved){errno=saved;return -1;}
	if(found>capacity){errno=ENOSPC;return -1;}
	if(found>INT_MAX){errno=EOVERFLOW;return -1;}
	return (int)found;
}

static int session_bus_outputs(void*opaque,unsigned*outputs,size_t capacity){
	static desktop_session_output snapshots[DESKTOP_SESSION_OUTPUT_MAX];
	int count;
	if((count=session_bus_output_snapshot(opaque,snapshots,
		DESKTOP_SESSION_OUTPUT_MAX))<0)return -1;
	for(int index=0;index<count;index++)if((size_t)index<capacity)
		outputs[index]=snapshots[index].transport_index;
	return count;
}

static const desktop_session_output_ops session_bus_output_ops={
	.list=session_bus_outputs,
	.snapshot=session_bus_output_snapshot,
	.load=session_bus_load,
	.store=session_bus_store,
};

static bool session_has_display(
	const desktop_session_options*options,unsigned display
){
	for(size_t index=0;index<options->display_count;index++)
		if(options->displays[index].transport_index==display)return true;
	return false;
}

unsigned desktop_session_display_transport(const desktop_session_display*display){
	return display?display->transport_index:UINT32_MAX;
}

int desktop_session_launch_path(char*path,size_t capacity,unsigned transport_index){
	int length;
	if(!path||!capacity){errno=EINVAL;return -1;}
	length=snprintf(path,capacity,"/system/desktop-session/%u",transport_index);
	if(length<0){errno=EIO;return -1;}
	if((size_t)length>=capacity){errno=ENAMETOOLONG;return -1;}
	return 0;
}

int desktop_session_display_add(
	desktop_session_options*options,const char*text,unsigned display
){
	desktop_session_display*displays;
	size_t capacity,length;
	if(!options||!text||!text[0]||display==UINT32_MAX){errno=EINVAL;return -1;}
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
	options->displays[options->display_count].transport_index=display;
	if(snprintf(options->displays[options->display_count].key,
		sizeof(options->displays[options->display_count].key),
		"legacy:%u",display)<0){errno=EOVERFLOW;return -1;}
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
	static desktop_session_output snapshots[DESKTOP_SESSION_OUTPUT_MAX];
	int count,saved=0;
	if(!options){errno=EINVAL;return -1;}
	if(!ops)ops=&session_bus_output_ops;
	if(ops->snapshot){
		if((count=ops->snapshot(opaque,snapshots,DESKTOP_SESSION_OUTPUT_MAX))<0)return -1;
		if((size_t)count>DESKTOP_SESSION_OUTPUT_MAX){errno=E2BIG;return -1;}
		for(size_t index=0;index<options->display_count;index++)options->displays[index].present=false;
		for(int index=0;index<count&&!saved;index++){
			desktop_session_output*snapshot=&snapshots[index];
			desktop_session_display*display=NULL;
			uint32_t id=0;
			for(size_t slot=0;slot<options->display_count;slot++)
				if(!strcmp(options->displays[slot].key,snapshot->key)){
					display=&options->displays[slot];break;
				}
			if(!display){
				uint32_t hash=UINT32_C(2166136261);
				for(const unsigned char*text=(const unsigned char*)snapshot->key;*text;text++)
					hash=(hash^*text)*UINT32_C(16777619);
				id=hash?:1U;
				for(;;id++){
					bool used=false;
					for(size_t slot=0;slot<options->display_count;slot++)
						if(options->displays[slot].id==id)used=true;
					if(!used)break;
				}
				char text[DESKTOP_SESSION_DISPLAY_TEXT_MAX];
				if(options->display_count>=DESKTOP_SESSION_OUTPUT_MAX){saved=ENOSPC;break;}
				if(snprintf(text,sizeof(text),"%u",snapshot->transport_index)<0||
					(size_t)snprintf(text,sizeof(text),"%u",snapshot->transport_index)>=sizeof(text)||
					desktop_session_display_add(options,text,id)<0){saved=errno?:EOVERFLOW;break;}
				display=&options->displays[options->display_count-1U];
				strncpy(display->key,snapshot->key,sizeof(display->key)-1U);
			}
			if(display->transport_index!=snapshot->transport_index)
				display->relayout=true;
			display->present=snapshot->present;
			display->transport_index=snapshot->transport_index;
			display->attach_generation=snapshot->attach_generation;
			/* A known output attached again, turned, or with a new logical size, is laid out again. */
			if(display->attachment&&snapshot->attachment&&display->attachment!=snapshot->attachment)
				display->relayout=true;
			if(snapshot->attachment)display->attachment=snapshot->attachment;
			bool sized=snapshot->geometry.width&&snapshot->geometry.height;
			if(sized&&display->geometry.width&&display->geometry.height&&
				(display->geometry.width!=snapshot->geometry.width||
					display->geometry.height!=snapshot->geometry.height||
					display->rotation!=snapshot->rotation))
				display->relayout=true;
			/* A snapshot without a size, taken during a mode switch, keeps the last one. */
			if(sized||!display->geometry.width||!display->geometry.height){
				display->rotation=snapshot->rotation;
				display->geometry=snapshot->geometry;
				display->workarea=snapshot->workarea;
			}
			display->logical_dpi=snapshot->logical_dpi;
			display->physical_dpi=snapshot->physical_dpi;
			display->ui_scale_milli=snapshot->ui_scale_milli;
			display->font_scale_milli=snapshot->font_scale_milli;
			session_set_auto_mode(options,display,snapshot,ops,opaque);
			if(snprintf(display->text,sizeof(display->text),"%u",display->transport_index)<0)
				saved=EOVERFLOW;
		}
		if(saved){errno=saved;return -1;}
		return 0;
	}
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

int desktop_session_set_output_mode(
	desktop_session_options*options,const desktop_session_output_ops*ops,
	void*opaque,unsigned display,const char*mode
){
	shell_prefs_mode parsed;
	if(!options||!mode||shell_prefs_parse_mode(mode,&parsed)<0){errno=EINVAL;return -1;}
	for(size_t index=0;index<options->display_count;index++)
		if(options->displays[index].id==display||
			options->displays[index].transport_index==display){
			desktop_session_display*entry=&options->displays[index];
			int result=0;
			if(strncmp(entry->key,"legacy:",7)){
				if(ops&&ops->store)result=ops->store(opaque,entry->key,parsed);
				else if(ops)result=-1,errno=ENOTSUP;
				else result=session_bus_store(opaque,entry->key,parsed);
			}
			if(result<0)return -1;
			entry->selection=parsed==SHELL_PREFS_MODE_AUTO?NULL:shell_prefs_mode_name(parsed);
			entry->mode=shell_prefs_mode_name(parsed);
			return 0;
		}
	errno=ENOENT;
	return -1;
}

static int session_refresh_selected_displays(
	desktop_session_options*options,const desktop_session_output_ops*ops,
	void*opaque
){
	static desktop_session_output snapshots[DESKTOP_SESSION_OUTPUT_MAX];
	int count;
	if(!ops)ops=&session_bus_output_ops;
	if(!ops->snapshot)return 0;
	if((count=ops->snapshot(opaque,snapshots,DESKTOP_SESSION_OUTPUT_MAX))<0)return -1;
	if((size_t)count>DESKTOP_SESSION_OUTPUT_MAX){errno=E2BIG;return -1;}
	for(size_t display_index=0;display_index<options->display_count;display_index++){
		desktop_session_display*display=&options->displays[display_index];
		for(int snapshot_index=0;snapshot_index<count;snapshot_index++){
			desktop_session_output*snapshot=&snapshots[snapshot_index];
			if(strncmp(display->key,"legacy:",7)&&strcmp(display->key,snapshot->key))continue;
			if(!strncmp(display->key,"legacy:",7)&&
				display->transport_index!=snapshot->transport_index)continue;
			display->id=snapshot->transport_index;
			display->transport_index=snapshot->transport_index;
			display->attach_generation=snapshot->attach_generation;
			display->attachment=snapshot->attachment;
			display->rotation=snapshot->rotation;
			display->geometry=snapshot->geometry;
			display->workarea=snapshot->workarea;
			display->logical_dpi=snapshot->logical_dpi;
			display->physical_dpi=snapshot->physical_dpi;
			display->ui_scale_milli=snapshot->ui_scale_milli;
			display->font_scale_milli=snapshot->font_scale_milli;
			display->present=snapshot->present;
			if(strncmp(snapshot->key,"legacy:",7))
				snprintf(display->key,sizeof(display->key),"%s",snapshot->key);
			snprintf(display->text,sizeof(display->text),"%u",snapshot->transport_index);
			session_set_auto_mode(options,display,snapshot,ops,opaque);
			break;
		}
	}
	return 0;
}

int desktop_session_discover_displays(
	desktop_session_options*options,
	const desktop_session_output_ops*ops,void*opaque
){
	int saved=0;
	if(!options){errno=EINVAL;return -1;}
	if(options->display_count){
		if(session_refresh_selected_displays(options,ops,opaque)<0)return -1;
		return session_validate_input_displays(options);
	}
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
