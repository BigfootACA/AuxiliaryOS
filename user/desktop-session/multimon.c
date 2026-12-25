/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"multimon.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<string.h>
#include<signal.h>
#include<unistd.h>

#define DESKTOP_MULTIMON_LOCAL_OWNER UINT64_MAX

static desktop_multimon_display*multimon_display(
	desktop_multimon*model,uint32_t id
){
	if(!model)return NULL;
	for(size_t index=0;index<model->display_count;index++)
		if(model->displays[index].id==id)return &model->displays[index];
	return NULL;
}

static const desktop_multimon_display*multimon_display_const(
	const desktop_multimon*model,uint32_t id
){
	if(!model)return NULL;
	for(size_t index=0;index<model->display_count;index++)
		if(model->displays[index].id==id)return &model->displays[index];
	return NULL;
}

static desktop_multimon_display*multimon_display_key(
	desktop_multimon*model,const char*key
){
	if(!model||!key||!key[0])return NULL;
	for(size_t index=0;index<model->display_count;index++)
		if(!strcmp(model->displays[index].key,key))return &model->displays[index];
	return NULL;
}

static const desktop_multimon_display*multimon_display_key_const(
	const desktop_multimon*model,const char*key
){
	if(!model||!key||!key[0])return NULL;
	for(size_t index=0;index<model->display_count;index++)
		if(!strcmp(model->displays[index].key,key))return &model->displays[index];
	return NULL;
}

static desktop_multimon_window*multimon_window(
	desktop_multimon*model,uint32_t id
){
	if(!model)return NULL;
	for(size_t index=0;index<model->window_count;index++)
		if(model->windows[index].id==id)return &model->windows[index];
	return NULL;
}

static const desktop_multimon_window*multimon_window_const(
	const desktop_multimon*model,uint32_t id
){
	if(!model)return NULL;
	for(size_t index=0;index<model->window_count;index++)
		if(model->windows[index].id==id)return &model->windows[index];
	return NULL;
}

static void multimon_bump(desktop_multimon*model){
	model->revision++;
	if(!model->revision)model->revision=1;
}

static uint32_t multimon_hash_key(const char*key){
	uint32_t hash=UINT32_C(2166136261);
	for(;*key;key++)hash=(hash^(unsigned char)*key)*UINT32_C(16777619);
	return hash?:1U;
}

static uint32_t multimon_scale(const desktop_multimon_display*display){
	uint64_t scale;
	if(!display)return DESKTOP_MULTIMON_SCALE_ONE;
	scale=(uint64_t)(display->logical_dpi?:160U)*
		(display->ui_scale_milli?:DESKTOP_MULTIMON_SCALE_ONE);
	return scale>UINT32_MAX?UINT32_MAX:(uint32_t)scale;
}

static void multimon_defaults(desktop_multimon_output*output){
	if(!output->logical_dpi)output->logical_dpi=160U;
	if(!output->physical_dpi)output->physical_dpi=output->logical_dpi;
	if(!output->ui_scale_milli)output->ui_scale_milli=DESKTOP_MULTIMON_SCALE_ONE;
	if(!output->font_scale_milli)output->font_scale_milli=DESKTOP_MULTIMON_SCALE_ONE;
	if(!output->workspace_count)output->workspace_count=1U;
	if(!output->workarea.width)output->workarea=output->geometry;
}

static void multimon_cancel_for_display(desktop_multimon*model,uint32_t display){
	for(size_t index=0;index<DESKTOP_MULTIMON_MAX_WINDOWS;index++){
		desktop_multimon_move*move=&model->moves[index];
		if(move->active&&(move->source_display==display||move->target_display==display)){
			move->active=false;
			move->status=DESKTOP_MULTIMON_MIGRATION_FAILED;
			move->operation=DESKTOP_MULTIMON_OPERATION_FAILED;
			move->error=ECANCELED;
		}
	}
}

static bool multimon_move_owner_matches(
	const desktop_multimon_move*move,uint64_t owner_bus,uint64_t capability
){
	uint64_t diff;
	if(!move||!owner_bus||!capability||move->owner_bus!=owner_bus)return false;
	diff=capability^move->owner_capability;
	diff|=diff>>32;diff|=diff>>16;diff|=diff>>8;
	diff|=diff>>4;diff|=diff>>2;diff|=diff>>1;
	return !(diff&1U);
}

static bool multimon_capability_equal(uint64_t left,uint64_t right){
	uint64_t diff=left^right;
	diff|=diff>>32;diff|=diff>>16;diff|=diff>>8;
	diff|=diff>>4;diff|=diff>>2;diff|=diff>>1;
	return !(diff&1U);
}

void desktop_multimon_init(desktop_multimon*model){
	if(!model)return;
	memset(model,0,sizeof(*model));
	model->next_token=1;
	model->next_capability=1;
	model->revision=1;
}

void desktop_multimon_set_migration_ops(
	desktop_multimon*model,const desktop_multimon_migration_ops*ops,void*opaque
){
	if(!model)return;
	model->migration=ops,model->migration_opaque=opaque;
}

static int multimon_display_id_for_key(
	desktop_multimon*model,const char*key,uint32_t*result
){
	uint32_t id;
	if(!model||!key||!key[0]||!result){errno=EINVAL;return -1;}
	id=multimon_hash_key(key);
	for(;;id++){
		bool used=false;
		for(size_t index=0;index<model->display_count;index++){
			if(!strcmp(model->displays[index].key,key)){*result=model->displays[index].id;return 0;}
			if(model->displays[index].id==id)used=true;
		}
		if(!used){*result=id?:1U;return 0;}
	}
}

int desktop_multimon_display_id(
	const desktop_multimon*model,const char*key,uint32_t*id
){
	const desktop_multimon_display*display=multimon_display_key_const(model,key);
	if(!display||!id){errno=ENOENT;return -1;}
	*id=display->id;
	return 0;
}

static void multimon_restore_parked(
	desktop_multimon*model,desktop_multimon_display*display
){
	for(size_t index=0;index<model->window_count;index++){
		desktop_multimon_window*window=&model->windows[index];
		if(!window->parked||window->parked_display!=display->id)continue;
		window->display=display->id;
		window->workspace=window->parked_workspace<display->workspace_count?
			window->parked_workspace:display->workspace_count-1U;
		window->parked_display=DESKTOP_MULTIMON_DISPLAY_NONE;
		window->parked_workspace=0;
		window->parked_generation=0;
		window->parked=false;
		window->placeholder=false;
		window->migration=DESKTOP_MULTIMON_MIGRATION_STABLE;
		window->migration_error=0;
		window->generation++;
		if(!window->generation)window->generation=1;
		if(model->migration&&model->migration->show_placeholder)
			(void)model->migration->show_placeholder(
				model->migration_opaque,window,false
			);
	}
}

int desktop_multimon_add_output(
	desktop_multimon*model,const desktop_multimon_output*source
){
	desktop_multimon_output output;
	desktop_multimon_display*display;
	uint32_t id;
	if(!model||!source||!source->key[0]||
		strnlen(source->key,DESKTOP_MULTIMON_DISPLAY_KEY_MAX)>=
		DESKTOP_MULTIMON_DISPLAY_KEY_MAX){errno=EINVAL;return -1;}
	output=*source;
	multimon_defaults(&output);
	if(output.workspace_count>DESKTOP_MULTIMON_MAX_WORKSPACES){errno=EINVAL;return -1;}
	if(!(display=multimon_display_key(model,output.key))){
		if(model->display_count>=DESKTOP_MULTIMON_MAX_DISPLAYS){errno=ENOSPC;return -1;}
		if(!strncmp(output.key,"legacy:",7))id=output.transport_index;
		else if(multimon_display_id_for_key(model,output.key,&id)<0)return -1;
		display=&model->displays[model->display_count++];
		memset(display,0,sizeof(*display));
		display->id=id;
		strcpy(display->key,output.key);
		display->generation=output.generation?:1U;
		display->active_workspace=0;
	}else if(display->present){
		if(display->transport_index!=output.transport_index||
			(output.generation&&display->generation!=output.generation))
			display->generation=output.generation?:display->generation+1U;
		if(!display->generation)display->generation=1;
	}
	display->transport_index=output.transport_index;
	display->workspace_count=output.workspace_count;
	display->geometry=output.geometry;
	display->workarea=output.workarea;
	display->logical_dpi=output.logical_dpi;
	display->physical_dpi=output.physical_dpi;
	display->ui_scale_milli=output.ui_scale_milli;
	display->font_scale_milli=output.font_scale_milli;
	if(display->active_workspace>=display->workspace_count)
		display->active_workspace=display->workspace_count-1U;
	display->present=true;
	multimon_restore_parked(model,display);
	multimon_bump(model);
	return 0;
}

int desktop_multimon_add_display(
	desktop_multimon*model,uint32_t id,uint32_t workspace_count,uint32_t generation
){
	desktop_multimon_output output={0};
	if(!model||id==DESKTOP_MULTIMON_DISPLAY_NONE||!workspace_count||
		workspace_count>DESKTOP_MULTIMON_MAX_WORKSPACES){errno=EINVAL;return -1;}
	output.transport_index=id;
	output.generation=generation?:1U;
	output.workspace_count=workspace_count;
	output.geometry=(desktop_multimon_rect){.width=1,.height=1};
	output.workarea=output.geometry;
	if(snprintf(output.key,sizeof(output.key),"legacy:%u",id)<0)return -1;
	return desktop_multimon_add_output(model,&output);
}

static int multimon_scale_point(
	const desktop_multimon_display*display,int64_t x,int64_t y,
	bool to_logical,int64_t*rx,int64_t*ry
){
	uint64_t scale;
	if(!display||!rx||!ry){errno=ENODEV;return -1;}
	scale=multimon_scale(display);
	if(!scale){errno=EINVAL;return -1;}
	if(to_logical){
		__int128 lx=(__int128)x*160U*DESKTOP_MULTIMON_SCALE_ONE;
		__int128 ly=(__int128)y*160U*DESKTOP_MULTIMON_SCALE_ONE;
		lx/=(int64_t)scale,ly/=(int64_t)scale;
		if(lx<INT64_MIN||lx>INT64_MAX||ly<INT64_MIN||ly>INT64_MAX){errno=EOVERFLOW;return -1;}
		*rx=(int64_t)lx,*ry=(int64_t)ly;
	}else{
		__int128 px=(__int128)x*(int64_t)scale;
		__int128 py=(__int128)y*(int64_t)scale;
		px/=160U*DESKTOP_MULTIMON_SCALE_ONE,py/=160U*DESKTOP_MULTIMON_SCALE_ONE;
		if(px<INT64_MIN||px>INT64_MAX||py<INT64_MIN||py>INT64_MAX){errno=EOVERFLOW;return -1;}
		*rx=(int64_t)px,*ry=(int64_t)py;
	}
	return 0;
}

int desktop_multimon_pixels_to_logical(
	const desktop_multimon*model,uint32_t display,int64_t x,int64_t y,
	int64_t*logical_x,int64_t*logical_y
){
	return multimon_scale_point(multimon_display_const(model,display),x,y,true,logical_x,logical_y);
}

int desktop_multimon_logical_to_pixels(
	const desktop_multimon*model,uint32_t display,int64_t x,int64_t y,
	int64_t*pixel_x,int64_t*pixel_y
){
	return multimon_scale_point(multimon_display_const(model,display),x,y,false,pixel_x,pixel_y);
}

int desktop_multimon_display_rect(
	const desktop_multimon*model,uint32_t display,desktop_multimon_rect*rect
){
	const desktop_multimon_display*found=multimon_display_const(model,display);
	if(!found||!rect||!found->present){errno=ENODEV;return -1;}
	*rect=found->workarea.width?found->workarea:found->geometry;
	return 0;
}

int desktop_multimon_transform_rect(
	const desktop_multimon*model,uint32_t source,uint32_t target,
	const desktop_multimon_rect*rect,desktop_multimon_rect*result
){
	const desktop_multimon_display*from=multimon_display_const(model,source);
	const desktop_multimon_display*to=multimon_display_const(model,target);
	int64_t left,top,right,bottom;
	if(!from||!to||!to->present||!rect||!result){errno=ENODEV;return -1;}
	if(desktop_multimon_logical_to_pixels(model,source,rect->x,rect->y,&left,&top)<0||
		desktop_multimon_logical_to_pixels(model,source,rect->x+(int64_t)rect->width,
			rect->y+(int64_t)rect->height,&right,&bottom)<0)return -1;
	left+=from->geometry.x-from->workarea.x;
	top+=from->geometry.y-from->workarea.y;
	right+=from->geometry.x-from->workarea.x;
	bottom+=from->geometry.y-from->workarea.y;
	left-=to->geometry.x-to->workarea.x;
	top-=to->geometry.y-to->workarea.y;
	right-=to->geometry.x-to->workarea.x;
	if(desktop_multimon_pixels_to_logical(model,target,left,top,&result->x,&result->y)<0||
		desktop_multimon_pixels_to_logical(model,target,right,bottom,&left,&top)<0)return -1;
	result->width=(uint32_t)(left-result->x>0?left-result->x:1);
	result->height=(uint32_t)(top-result->y>0?top-result->y:1);
	{
		desktop_multimon_rect area=to->workarea.width?to->workarea:to->geometry;
		int64_t max_x=area.x+(int64_t)area.width-(int64_t)result->width;
		int64_t max_y=area.y+(int64_t)area.height-(int64_t)result->height;
		if(result->x<area.x)result->x=area.x;
		if(result->y<area.y)result->y=area.y;
		if(max_x>=area.x&&result->x>max_x)result->x=max_x;
		if(max_y>=area.y&&result->y>max_y)result->y=max_y;
	}
	return 0;
}

static void multimon_park_window(
	desktop_multimon*model,desktop_multimon_window*window,
	desktop_multimon_display*source
){
	window->parked_display=source->id;
	window->parked_workspace=window->workspace;
	window->parked_generation=source->generation;
	window->display=DESKTOP_MULTIMON_DISPLAY_NONE;
	window->workspace=0;
	window->parked=true;
	window->placeholder=true;
	window->migration=DESKTOP_MULTIMON_MIGRATION_PARKED;
	window->migration_error=0;
	window->generation++;
	if(!window->generation)window->generation=1;
	if(model->migration&&model->migration->show_placeholder)
		(void)model->migration->show_placeholder(
			model->migration_opaque,window,true
		);
}

static void multimon_focus_and_route(
	desktop_multimon*model,desktop_multimon_window*window
){
	if(!model->migration)return;
	for(uint32_t seat=0;seat<DESKTOP_MULTIMON_SEAT_MAX;seat++){
		if((window->focused_seats&UINT32_C(1)<<seat)&&model->migration->restore_focus)
			(void)model->migration->restore_focus(model->migration_opaque,seat,window->id);
	}
	if(window->input_seats&&model->migration->route_input){
		uint32_t seat=0;
		while(seat<DESKTOP_MULTIMON_SEAT_MAX&&
			!(window->input_seats&(UINT32_C(1)<<seat)))seat++;
		if(seat<DESKTOP_MULTIMON_SEAT_MAX)
			(void)model->migration->route_input(
				model->migration_opaque,seat,window->id,window->generation
			);
	}
}

static int multimon_migrate_window(
	desktop_multimon*model,desktop_multimon_window*window,
	desktop_multimon_display*source,desktop_multimon_display*fallback
){
	desktop_multimon_window snapshot=*window;
	desktop_multimon_rect target_rect;
	int result=0;
	window->migration=DESKTOP_MULTIMON_MIGRATION_FROZEN;
	if(model->migration&&model->migration->freeze_input&&
		model->migration->freeze_input(model->migration_opaque,&snapshot)<0)result=errno;
	window->input_frozen=!result;
	if(!result&&model->migration&&model->migration->cancel_input&&
		model->migration->cancel_input(model->migration_opaque,&snapshot)<0)result=errno;
	if(result)window->input_frozen=false;
	if(!fallback){
		multimon_park_window(model,window,source);
		window->migration_error=result;
		return 0;
	}
	if(!snapshot.logical_rect.width||!snapshot.logical_rect.height){
		snapshot.logical_rect=(desktop_multimon_rect){
			.x=0,.y=0,.width=snapshot.pixel_rect.width?:1U,
			.height=snapshot.pixel_rect.height?:1U,
		};
	}
	if(!result&&desktop_multimon_transform_rect(
		model,source->id,fallback->id,&snapshot.logical_rect,&target_rect
	)<0)result=errno;
	window->migration=DESKTOP_MULTIMON_MIGRATION_MOVING;
	if(!result&&model->migration&&model->migration->move_window&&
		model->migration->move_window(model->migration_opaque,&snapshot,
			fallback->id,fallback->active_workspace,&target_rect)<0){
		result=errno;
		if((result==ENOTSUP||result==ENOENT)&&model->migration->create_destination){
			uint32_t replacement=0;
			result=model->migration->create_destination(
				model->migration_opaque,&snapshot,fallback->id,
				fallback->active_workspace,&target_rect,&replacement
			);
			if(!result&&replacement)window->handle=replacement;
		}
	}
	if(result){
		multimon_park_window(model,window,source);
		window->migration=DESKTOP_MULTIMON_MIGRATION_FAILED;
		window->migration_error=result;
		return 0;
	}
	if(model->migration&&model->migration->retire_window&&window->id!=snapshot.id)
		(void)model->migration->retire_window(model->migration_opaque,&snapshot);
	window->display=fallback->id;
	window->workspace=fallback->active_workspace;
	window->parked_display=DESKTOP_MULTIMON_DISPLAY_NONE;
	window->parked_workspace=0;
	window->parked_generation=0;
	window->parked=false;
	window->placeholder=false;
	window->logical_rect=snapshot.logical_rect;
	{
		int64_t right,bottom;
		if(desktop_multimon_logical_to_pixels(
			model,fallback->id,target_rect.x,target_rect.y,
			&window->pixel_rect.x,&window->pixel_rect.y
		)<0||desktop_multimon_logical_to_pixels(
			model,fallback->id,target_rect.x+(int64_t)target_rect.width,
			target_rect.y+(int64_t)target_rect.height,&right,&bottom
		)<0){
			multimon_park_window(model,window,source);
			window->migration=DESKTOP_MULTIMON_MIGRATION_FAILED;
			window->migration_error=errno;
			return 0;
		}
		window->pixel_rect.width=(uint32_t)(right-window->pixel_rect.x>0?
			right-window->pixel_rect.x:1);
		window->pixel_rect.height=(uint32_t)(bottom-window->pixel_rect.y>0?
			bottom-window->pixel_rect.y:1);
	}
	window->input_frozen=false;
	window->migration=DESKTOP_MULTIMON_MIGRATION_STABLE;
	window->migration_error=0;
	window->generation++;
	if(!window->generation)window->generation=1;
	multimon_focus_and_route(model,window);
	if(model->migration&&model->migration->show_placeholder)
		(void)model->migration->show_placeholder(
			model->migration_opaque,window,false
		);
	return 0;
}

int desktop_multimon_remove_display(
	desktop_multimon*model,uint32_t id,uint32_t fallback_display
){
	desktop_multimon_display*display;
	desktop_multimon_display*fallback=NULL;
	if(!model){errno=EINVAL;return -1;}
	display=multimon_display(model,id);
	if(!display||!display->present){errno=ENODEV;return -1;}
	if(fallback_display!=DESKTOP_MULTIMON_DISPLAY_NONE&&fallback_display!=id){
		fallback=multimon_display(model,fallback_display);
		if(fallback&&!fallback->present)fallback=NULL;
	}
	multimon_cancel_for_display(model,id);
	display->generation++;
	if(!display->generation)display->generation=1;
	for(size_t index=0;index<model->window_count;index++){
		desktop_multimon_window*window=&model->windows[index];
		if(window->display==id)multimon_migrate_window(model,window,display,fallback);
	}
	/* Keep the source live until every manager operation has completed. */
	display->present=false;
	multimon_bump(model);
	return 0;
}

int desktop_multimon_remove_output(
	desktop_multimon*model,const char*key,const char*fallback_key
){
	desktop_multimon_display*display=multimon_display_key(model,key);
	desktop_multimon_display*fallback=multimon_display_key(model,fallback_key);
	if(!display){errno=ENODEV;return -1;}
	return desktop_multimon_remove_display(
		model,display->id,fallback&&fallback->present?fallback->id:DESKTOP_MULTIMON_DISPLAY_NONE
	);
}

int desktop_multimon_sync_outputs(
	desktop_multimon*model,const desktop_multimon_output*outputs,size_t count
){
	if(!model||(!outputs&&count)||count>DESKTOP_MULTIMON_MAX_DISPLAYS){errno=EINVAL;return -1;}
	for(size_t index=0;index<count;index++){
		if(!outputs[index].present||!outputs[index].key[0])continue;
		for(size_t previous=0;previous<index;previous++)
			if(outputs[previous].present&&!strcmp(outputs[previous].key,outputs[index].key)){
				errno=EEXIST;return -1;
			}
	}
	for(size_t index=0;index<count;index++)
		if(outputs[index].present&&desktop_multimon_add_output(model,&outputs[index])<0)return -1;
	for(size_t index=0;index<model->display_count;index++){
		desktop_multimon_display*display=&model->displays[index];
		bool listed=false;
		for(size_t current=0;current<count;current++)
			if(outputs[current].present&&!strcmp(display->key,outputs[current].key)){
				listed=true;break;
			}
		if(display->present&&!listed){
				const char*fallback=NULL;
				for(size_t current=0;current<count;current++)
					if(outputs[current].present){fallback=outputs[current].key;break;}
				if(desktop_multimon_remove_output(model,display->key,fallback)<0)return -1;
			}
	}
	return 0;
}

int desktop_multimon_sync(
	desktop_multimon*model,const uint32_t*ids,const bool*present,
	size_t count,uint32_t workspace_count
){
	static desktop_multimon_output outputs[DESKTOP_MULTIMON_MAX_DISPLAYS];
	if(!model||(!ids&&count)||(!present&&count)||count>DESKTOP_MULTIMON_MAX_DISPLAYS||
		!workspace_count||workspace_count>DESKTOP_MULTIMON_MAX_WORKSPACES){errno=EINVAL;return -1;}
	memset(outputs,0,sizeof(outputs));
	for(size_t index=0;index<count;index++){
		if(ids[index]==DESKTOP_MULTIMON_DISPLAY_NONE){errno=EINVAL;return -1;}
		for(size_t previous=0;previous<index;previous++)if(ids[previous]==ids[index]){errno=EEXIST;return -1;}
		outputs[index].transport_index=ids[index];
		outputs[index].workspace_count=workspace_count;
		outputs[index].present=present[index];
		outputs[index].generation=1;
		outputs[index].geometry=(desktop_multimon_rect){.width=1,.height=1};
		outputs[index].workarea=outputs[index].geometry;
		if(snprintf(outputs[index].key,sizeof(outputs[index].key),"legacy:%u",ids[index])<0)return -1;
	}
	return desktop_multimon_sync_outputs(model,outputs,count);
}

int desktop_multimon_set_workspace(
	desktop_multimon*model,uint32_t display_id,uint32_t workspace,
	uint64_t expected_revision,uint64_t*revision
){
	desktop_multimon_display*display;
	if(!model){errno=EINVAL;return -1;}
	if(expected_revision&&expected_revision!=model->revision){errno=ESTALE;return -1;}
	display=multimon_display(model,display_id);
	if(!display||!display->present){errno=ENODEV;return -1;}
	if(workspace>=display->workspace_count){errno=EINVAL;return -1;}
	if(display->active_workspace!=workspace){display->active_workspace=workspace;multimon_bump(model);}
	if(revision)*revision=model->revision;
	return 0;
}

uint32_t desktop_multimon_display_workspace(
	const desktop_multimon*model,uint32_t display_id
){
	const desktop_multimon_display*display=multimon_display_const(model,display_id);
	return display&&display->present?display->active_workspace:DESKTOP_MULTIMON_DISPLAY_NONE;
}

int desktop_multimon_register_window_connection_rect(
	desktop_multimon*model,uint32_t id,uint32_t handle,uint32_t display_id,
	uint32_t workspace,pid_t owner_tgid,uint64_t owner_bus,uint64_t capability,
	const desktop_multimon_rect*pixel_rect,const desktop_multimon_rect*logical_rect
){
	const desktop_multimon_display*display;
	desktop_multimon_rect pixels={.width=1,.height=1};
	desktop_multimon_rect logical={.width=1,.height=1};
	if(!model||!id||!handle||!owner_bus){errno=EINVAL;return -1;}
	if(pixel_rect){
		if(!pixel_rect->width||!pixel_rect->height){errno=EINVAL;return -1;}
		pixels=*pixel_rect;
	}
	if(logical_rect){
		if(!logical_rect->width||!logical_rect->height){errno=EINVAL;return -1;}
		logical=*logical_rect;
	}
	if(!capability){
		capability=model->next_capability++;
		if(!capability)capability=model->next_capability++;
	}
	for(size_t index=0;index<model->window_count;index++)
		if(model->windows[index].id==id||model->windows[index].handle==handle){
			errno=EEXIST;
			return -1;
		}
	display=multimon_display_const(model,display_id);
	if(!display||!display->present){errno=ENODEV;return -1;}
	if(workspace>=display->workspace_count){errno=EINVAL;return -1;}
	if(model->window_count>=DESKTOP_MULTIMON_MAX_WINDOWS){errno=ENOSPC;return -1;}
	model->windows[model->window_count++]=(desktop_multimon_window){
		.id=id,.handle=handle,.display=display_id,.workspace=workspace,
		.parked_display=DESKTOP_MULTIMON_DISPLAY_NONE,.generation=1,
		.owner_tgid=owner_tgid,.owner_bus=owner_bus,.capability=capability,
		.logical_rect=logical,.pixel_rect=pixels,
		.focused_seats=1U,.input_seats=1U,
		.migration=DESKTOP_MULTIMON_MIGRATION_STABLE,
	};
	multimon_bump(model);
	return 0;
}

int desktop_multimon_register_window_connection(
	desktop_multimon*model,uint32_t id,uint32_t handle,uint32_t display,
	uint32_t workspace,pid_t owner_tgid,uint64_t owner_bus,uint64_t capability
){
	return desktop_multimon_register_window_connection_rect(
		model,id,handle,display,workspace,owner_tgid,owner_bus,capability,NULL,NULL
	);
}

int desktop_multimon_set_window_rect(
	desktop_multimon*model,uint32_t id,const desktop_multimon_rect*pixel_rect
){
	desktop_multimon_window*window;
	desktop_multimon_rect logical;
	int64_t right,bottom;
	if(!model||!pixel_rect||!pixel_rect->width||!pixel_rect->height){errno=EINVAL;return -1;}
	window=multimon_window(model,id);
	if(!window){errno=ENOENT;return -1;}
	if(desktop_multimon_pixels_to_logical(
		model,window->display,pixel_rect->x,pixel_rect->y,&logical.x,&logical.y
	)<0||desktop_multimon_pixels_to_logical(
		model,window->display,pixel_rect->x+(int64_t)pixel_rect->width,
		pixel_rect->y+(int64_t)pixel_rect->height,&right,&bottom
	)<0)return -1;
	logical.width=(uint32_t)(right-logical.x>0?right-logical.x:1);
	logical.height=(uint32_t)(bottom-logical.y>0?bottom-logical.y:1);
	window->pixel_rect=*pixel_rect;
	window->logical_rect=logical;
	multimon_bump(model);
	return 0;
}

int desktop_multimon_register_window_owned(
	desktop_multimon*model,uint32_t id,uint32_t display_id,uint32_t workspace,
	pid_t owner_tgid
){
	return desktop_multimon_register_window_connection(
		model,id,id,display_id,workspace,owner_tgid,
		DESKTOP_MULTIMON_LOCAL_OWNER,UINT64_C(1)
	);
}

int desktop_multimon_register_window(
	desktop_multimon*model,uint32_t id,uint32_t display_id,uint32_t workspace
){
	return desktop_multimon_register_window_owned(model,id,display_id,workspace,-1);
}

int desktop_multimon_window_capability(
	const desktop_multimon*model,uint32_t id,uint64_t owner_bus,uint64_t*capability
){
	const desktop_multimon_window*window=multimon_window_const(model,id);
	if(!window||!capability||!owner_bus||window->owner_bus!=owner_bus){errno=EPERM;return -1;}
	*capability=window->capability;
	return 0;
}

int desktop_multimon_unregister_window_owned(
	desktop_multimon*model,uint32_t id,pid_t owner_tgid
){
	desktop_multimon_window*window;
	if(!model){errno=EINVAL;return -1;}
	window=multimon_window(model,id);
	if(!window){errno=ENOENT;return -1;}
	if(window->owner_tgid>0&&
		(owner_tgid<=0||window->owner_tgid!=owner_tgid)){errno=EPERM;return -1;}
	for(size_t index=0;index<DESKTOP_MULTIMON_MAX_WINDOWS;index++)
		if(model->moves[index].active&&model->moves[index].window_id==id){
			model->moves[index].active=false;
			model->moves[index].operation=DESKTOP_MULTIMON_OPERATION_ABORTED;
			model->moves[index].error=ECANCELED;
		}
	*window=model->windows[--model->window_count];
	memset(&model->windows[model->window_count],0,sizeof(*window));
	multimon_bump(model);
	return 0;
}

int desktop_multimon_unregister_window(desktop_multimon*model,uint32_t id){
	return desktop_multimon_unregister_window_owned(model,id,-1);
}

int desktop_multimon_unregister_window_connection(
	desktop_multimon*model,uint32_t id,uint64_t owner_bus,uint64_t capability
){
	desktop_multimon_window*window;
	if(!model||!owner_bus||!capability){errno=EINVAL;return -1;}
	window=multimon_window(model,id);
	if(!window){errno=ENOENT;return -1;}
	if(window->owner_bus!=owner_bus||!multimon_capability_equal(window->capability,capability)){errno=EPERM;return -1;}
	for(size_t index=0;index<DESKTOP_MULTIMON_MAX_WINDOWS;index++)
		if(model->moves[index].active&&model->moves[index].window_id==id){
			model->moves[index].active=false;
			model->moves[index].operation=DESKTOP_MULTIMON_OPERATION_ABORTED;
			model->moves[index].error=ECANCELED;
		}
	*window=model->windows[--model->window_count];
	memset(&model->windows[model->window_count],0,sizeof(*window));
	multimon_bump(model);
	return 0;
}

int desktop_multimon_get_window(
	const desktop_multimon*model,uint32_t id,desktop_multimon_window*window
){
	const desktop_multimon_window*found;
	if(!model||!window){errno=EINVAL;return -1;}
	found=multimon_window_const(model,id);
	if(!found){errno=ENOENT;return -1;}
	*window=*found;
	return 0;
}

static desktop_multimon_move*multimon_move_find(
	desktop_multimon*model,uint64_t token
){
	if(!model||!token)return NULL;
	for(size_t index=0;index<DESKTOP_MULTIMON_MAX_WINDOWS;index++)
		if(model->moves[index].token==token)return &model->moves[index];
	return NULL;
}

static int desktop_multimon_prepare_move_internal(
	desktop_multimon*model,uint32_t id,uint32_t target_display,
	uint32_t target_workspace,const desktop_multimon_rect*target_rect,
	uint64_t expected_revision,pid_t owner_tgid,uint64_t owner_bus,
	uint64_t capability,uint64_t now_ms,desktop_multimon_move*move
){
	desktop_multimon_window*window;
	const desktop_multimon_display*display;
	if(!model||!move||!owner_bus||!capability){errno=EINVAL;return -1;}
	if(expected_revision!=model->revision){errno=ESTALE;return -1;}
	window=multimon_window(model,id);
	if(!window){errno=ENOENT;return -1;}
	if(window->owner_bus!=DESKTOP_MULTIMON_LOCAL_OWNER&&
		(window->owner_bus!=owner_bus||!multimon_capability_equal(window->capability,capability))){errno=EPERM;return -1;}
	if(window->owner_bus==DESKTOP_MULTIMON_LOCAL_OWNER&&owner_bus!=DESKTOP_MULTIMON_LOCAL_OWNER){errno=EPERM;return -1;}
	if(window->owner_bus==DESKTOP_MULTIMON_LOCAL_OWNER&&window->owner_tgid>0&&
		(owner_tgid<=0||window->owner_tgid!=owner_tgid)){errno=EPERM;return -1;}
	display=multimon_display_const(model,target_display);
	if(!display||!display->present){errno=ENODEV;return -1;}
	if(target_workspace>=display->workspace_count){errno=EINVAL;return -1;}
	for(size_t index=0;index<DESKTOP_MULTIMON_MAX_WINDOWS;index++)
		if(model->moves[index].active&&model->moves[index].window_id==id){errno=EBUSY;return -1;}
	{
		desktop_multimon_rect source_rect=target_rect&&target_rect->width&&target_rect->height?
			*target_rect:window->logical_rect;
		if(!source_rect.width||!source_rect.height){errno=EINVAL;return -1;}
		for(size_t index=0;index<DESKTOP_MULTIMON_MAX_WINDOWS;index++)
			if(!model->moves[index].active){
				*move=(desktop_multimon_move){
					.token=model->next_token++,.revision=model->revision,
					.owner_bus=owner_bus,.owner_capability=capability,
					.expires_at=now_ms+DESKTOP_MULTIMON_MOVE_TTL_MS,
					.window_id=id,.source_display=window->display,
					.source_workspace=window->workspace,.target_display=target_display,
					.target_workspace=target_workspace,.owner_tgid=owner_tgid,
					.source_rect=source_rect,
					.status=DESKTOP_MULTIMON_MIGRATION_MOVING,
					.operation=DESKTOP_MULTIMON_OPERATION_PENDING,.active=true,
				};
				if(desktop_multimon_transform_rect(
					model,window->display,target_display,&source_rect,
					&move->target_rect
				)<0)return -1;
				if(!move->token)move->token=model->next_token++;
				model->moves[index]=*move;
				return 0;
			}
	}
	errno=EBUSY;
	return -1;
}

int desktop_multimon_prepare_move_connection(
	desktop_multimon*model,uint32_t id,uint32_t target_display,
	uint32_t target_workspace,const desktop_multimon_rect*target_rect,
	uint64_t expected_revision,pid_t owner_tgid,uint64_t owner_bus,
	uint64_t capability,uint64_t now_ms,desktop_multimon_move*move
){
	return desktop_multimon_prepare_move_internal(model,id,target_display,target_workspace,
		target_rect,expected_revision,owner_tgid,owner_bus,capability,now_ms,move);
}

int desktop_multimon_prepare_move_owned(
	desktop_multimon*model,uint32_t id,uint32_t target_display,
	uint32_t target_workspace,uint64_t expected_revision,pid_t owner_tgid,
	desktop_multimon_move*move
){
	const desktop_multimon_window*window=multimon_window_const(model,id);
	uint64_t capability=window?window->capability:0;
	return desktop_multimon_prepare_move_internal(model,id,target_display,target_workspace,
		NULL,expected_revision,owner_tgid,DESKTOP_MULTIMON_LOCAL_OWNER,
		capability?:1U,0,move);
}

int desktop_multimon_prepare_move(
	desktop_multimon*model,uint32_t id,uint32_t target_display,
	uint32_t target_workspace,uint64_t expected_revision,desktop_multimon_move*move
){
	return desktop_multimon_prepare_move_owned(
		model,id,target_display,target_workspace,expected_revision,-1,move
	);
}

static int desktop_multimon_commit_move_internal(
	desktop_multimon*model,desktop_multimon_move*move,
	uint64_t owner_bus,uint64_t capability
){
	desktop_multimon_move*stored;
	desktop_multimon_window*window;
	const desktop_multimon_display*display;
	int result=0;
	if(!model||!move||!move->active){errno=EINVAL;return -1;}
	stored=multimon_move_find(model,move->token);
	if(!stored){errno=ECANCELED;return -1;}
	if((stored->owner_bus==DESKTOP_MULTIMON_LOCAL_OWNER&&
		owner_bus!=DESKTOP_MULTIMON_LOCAL_OWNER)||
		(stored->owner_bus!=DESKTOP_MULTIMON_LOCAL_OWNER&&
		!multimon_move_owner_matches(stored,owner_bus,capability))){errno=EPERM;return -1;}
	if(!stored->active){errno=ECANCELED;return -1;}
	if(stored->revision!=model->revision){stored->active=false;stored->operation=DESKTOP_MULTIMON_OPERATION_FAILED;stored->error=ESTALE;errno=ESTALE;return -1;}
	window=multimon_window(model,stored->window_id);
	display=multimon_display_const(model,stored->target_display);
	if(!window||!display||!display->present){
		stored->active=false;
		stored->operation=DESKTOP_MULTIMON_OPERATION_FAILED;
		stored->error=ECANCELED;
		errno=ECANCELED;
		return -1;
	}
	if(window->display!=stored->source_display||
		window->workspace!=stored->source_workspace){
		stored->active=false;
		stored->operation=DESKTOP_MULTIMON_OPERATION_FAILED;
		stored->error=ESTALE;
		errno=ESTALE;
		return -1;
	}
	if(model->migration&&model->migration->move_window){
		result=model->migration->move_window(model->migration_opaque,window,
			stored->target_display,stored->target_workspace,&stored->target_rect);
		if(result){stored->active=false;stored->operation=DESKTOP_MULTIMON_OPERATION_FAILED;stored->error=result;errno=result;return -1;}
	}
	window->display=stored->target_display;
	window->workspace=stored->target_workspace;
	window->logical_rect=stored->target_rect;
	{
		int64_t right,bottom;
		if(desktop_multimon_logical_to_pixels(
			model,stored->target_display,stored->target_rect.x,
			stored->target_rect.y,&window->pixel_rect.x,&window->pixel_rect.y
		)<0||desktop_multimon_logical_to_pixels(
			model,stored->target_display,
			stored->target_rect.x+(int64_t)stored->target_rect.width,
			stored->target_rect.y+(int64_t)stored->target_rect.height,
			&right,&bottom
		)<0)return -1;
		window->pixel_rect.width=(uint32_t)(right-window->pixel_rect.x>0?
			right-window->pixel_rect.x:1);
		window->pixel_rect.height=(uint32_t)(bottom-window->pixel_rect.y>0?
			bottom-window->pixel_rect.y:1);
	}
	window->generation++;
	if(!window->generation)window->generation=1;
	window->migration=DESKTOP_MULTIMON_MIGRATION_STABLE;
	window->input_frozen=false;
	stored->active=false;
	stored->status=DESKTOP_MULTIMON_MIGRATION_STABLE;
	stored->operation=DESKTOP_MULTIMON_OPERATION_COMMITTED;
	stored->error=0;
	*move=*stored;
	move->active=false;
	multimon_focus_and_route(model,window);
	multimon_bump(model);
	return 0;
}

int desktop_multimon_commit_move_connection(
	desktop_multimon*model,desktop_multimon_move*move,uint64_t owner_bus,
	uint64_t capability
){
	return desktop_multimon_commit_move_internal(model,move,owner_bus,capability);
}

int desktop_multimon_commit_move_owned(
	desktop_multimon*model,desktop_multimon_move*move,pid_t owner_tgid
){
	const desktop_multimon_move*stored=move?multimon_move_find(model,move->token):NULL;
	if(!stored||stored->owner_tgid!=owner_tgid){errno=EPERM;return -1;}
	return desktop_multimon_commit_move_internal(model,move,DESKTOP_MULTIMON_LOCAL_OWNER,1);
}

int desktop_multimon_commit_move(desktop_multimon*model,desktop_multimon_move*move){
	return desktop_multimon_commit_move_owned(model,move,-1);
}

static int desktop_multimon_abort_move_internal(
	desktop_multimon*model,desktop_multimon_move*move,
	uint64_t owner_bus,uint64_t capability
){
	desktop_multimon_move*stored;
	if(!model||!move||!move->active){errno=EINVAL;return -1;}
	stored=multimon_move_find(model,move->token);
	if(!stored){errno=ECANCELED;return -1;}
	if((stored->owner_bus==DESKTOP_MULTIMON_LOCAL_OWNER&&
		owner_bus!=DESKTOP_MULTIMON_LOCAL_OWNER)||
		(stored->owner_bus!=DESKTOP_MULTIMON_LOCAL_OWNER&&
		!multimon_move_owner_matches(stored,owner_bus,capability))){errno=EPERM;return -1;}
	if(!stored->active){errno=ECANCELED;return -1;}
	stored->active=false;
	stored->status=DESKTOP_MULTIMON_MIGRATION_STABLE;
	stored->operation=DESKTOP_MULTIMON_OPERATION_ABORTED;
	stored->error=ECANCELED;
	*move=*stored;
	move->active=false;
	multimon_bump(model);
	return 0;
}

int desktop_multimon_abort_move_connection(
	desktop_multimon*model,desktop_multimon_move*move,uint64_t owner_bus,
	uint64_t capability
){
	return desktop_multimon_abort_move_internal(model,move,owner_bus,capability);
}

int desktop_multimon_get_move_connection(
	const desktop_multimon*model,uint64_t token,uint64_t owner_bus,
	uint64_t capability,desktop_multimon_move*move
){
	const desktop_multimon_move*found;
	if(!model||!move||!owner_bus||!capability){errno=EINVAL;return -1;}
	found=multimon_move_find((desktop_multimon*)model,token);
	if(!found){errno=ENOENT;return -1;}
	if(!multimon_move_owner_matches(found,owner_bus,capability)){errno=EPERM;return -1;}
	*move=*found;
	return 0;
}

int desktop_multimon_abort_move_owned(
	desktop_multimon*model,desktop_multimon_move*move,pid_t owner_tgid
){
	desktop_multimon_move*stored=move?multimon_move_find(model,move->token):NULL;
	if(!stored||stored->owner_tgid!=owner_tgid){errno=EPERM;return -1;}
	return desktop_multimon_abort_move_internal(model,move,DESKTOP_MULTIMON_LOCAL_OWNER,1);
}

int desktop_multimon_abort_move(desktop_multimon*model,desktop_multimon_move*move){
	return desktop_multimon_abort_move_owned(model,move,-1);
}

size_t desktop_multimon_release_owner(desktop_multimon*model,uint64_t owner_bus){
	size_t released=0;
	if(!model||!owner_bus||owner_bus==DESKTOP_MULTIMON_LOCAL_OWNER)return 0;
	for(size_t index=model->window_count;index;index--){
		desktop_multimon_window*window=&model->windows[index-1U];
		if(window->owner_bus!=owner_bus)continue;
		for(size_t move=0;move<DESKTOP_MULTIMON_MAX_WINDOWS;move++)
			if(model->moves[move].active&&model->moves[move].window_id==window->id){
				model->moves[move].active=false;
				model->moves[move].operation=DESKTOP_MULTIMON_OPERATION_ABORTED;
				model->moves[move].error=ECANCELED;
			}
		model->windows[index-1U]=model->windows[--model->window_count];
		memset(&model->windows[model->window_count],0,sizeof(*window));
		released++;
	}
	if(released)multimon_bump(model);
	return released;
}

size_t desktop_multimon_release_dead_owners(desktop_multimon*model){
	uint64_t buses[DESKTOP_MULTIMON_MAX_WINDOWS];
	size_t count=0,released=0;
	if(!model)return 0;
	for(size_t index=0;index<model->window_count;index++){
		desktop_multimon_window*window=&model->windows[index];
		bool seen=false;
		if(window->owner_bus==DESKTOP_MULTIMON_LOCAL_OWNER||window->owner_tgid<=0)continue;
		if(kill(window->owner_tgid,0)==0||errno!=ESRCH)continue;
		for(size_t bus=0;bus<count;bus++)if(buses[bus]==window->owner_bus)seen=true;
		if(!seen&&count<DESKTOP_MULTIMON_MAX_WINDOWS)buses[count++]=window->owner_bus;
	}
	for(size_t index=0;index<count;index++)released+=desktop_multimon_release_owner(model,buses[index]);
	return released;
}

size_t desktop_multimon_expire_moves(desktop_multimon*model,uint64_t now_ms){
	size_t expired=0;
	if(!model)return 0;
	for(size_t index=0;index<DESKTOP_MULTIMON_MAX_WINDOWS;index++){
		desktop_multimon_move*move=&model->moves[index];
		if(move->active&&move->expires_at&&now_ms>=move->expires_at){
			move->active=false;
			move->operation=DESKTOP_MULTIMON_OPERATION_EXPIRED;
			move->status=DESKTOP_MULTIMON_MIGRATION_FAILED;
			move->error=ETIMEDOUT;
			expired++;
		}
	}
	if(expired)multimon_bump(model);
	return expired;
}
