/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/wallpaper-client.h>
#include<errno.h>
#include<limits.h>
#include<string.h>

static bool wallpaper_id_valid(const char*id,size_t length){
	if(!id||length!=GUI_WALLPAPER_ID_LENGTH)return false;
	for(size_t index=0;index<length;index++)
		if(!((id[index]>='0'&&id[index]<='9')||
			(id[index]>='a'&&id[index]<='f')))return false;
	return true;
}

static bool wallpaper_map_keys(ipcbus_view value,const char*const*keys,size_t count){
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP||ipcbus_view_count(value)!=count)return false;
	for(size_t index=0;index<count;index++)
		if(!ipcbus_view_get(value,keys[index]).at)return false;
	for(size_t index=0;index<ipcbus_view_count(value);index++){
		const char*key=ipcbus_view_key_at(value,index,NULL);
		bool found=false;
		for(size_t key_index=0;key_index<count;key_index++)
			if(!strcmp(key,keys[key_index])){found=true;break;}
		if(!found)return false;
	}
	return true;
}

static int wallpaper_parse_state(ipcbus_view value,gui_wallpaper_state*state){
	static const char*const preset_keys[]={"id","kind","preset"};
	static const char*const image_keys[]={"id","kind","width","height"};
	const char*id,*kind,*preset;
	size_t id_length,preset_length;
	int64_t width,height;
	if(!state){errno=EINVAL;return -1;}
	memset(state,0,sizeof(*state));
	id=ipcbus_view_string(ipcbus_view_get(value,"id"),&id_length);
	kind=ipcbus_view_string(ipcbus_view_get(value,"kind"),NULL);
	if(!id||!kind||!wallpaper_id_valid(id,id_length)||id_length>=sizeof(state->id)){
		errno=EPROTO;return -1;
	}
	memcpy(state->id,id,id_length);state->id[id_length]=0;
	if(!strcmp(kind,"preset")){
		if(!wallpaper_map_keys(value,preset_keys,sizeof(preset_keys)/sizeof(*preset_keys))||
			!(preset=ipcbus_view_string(ipcbus_view_get(value,"preset"),&preset_length))||
			preset_length>=32U||shell_prefs_parse_wallpaper(preset,&state->preset)<0){
			errno=EPROTO;return -1;
		}
		state->image=false;
		return 0;
	}
	if(strcmp(kind,"image")||!wallpaper_map_keys(value,image_keys,sizeof(image_keys)/sizeof(*image_keys))||
		!ipcbus_view_int(ipcbus_view_get(value,"width"),&width)||
		!ipcbus_view_int(ipcbus_view_get(value,"height"),&height)||
		width<1||height<1||width>4096||height>4096){
		errno=EPROTO;return -1;
	}
	state->image=true;
	return 0;
}

int gui_wallpaper_read(int bus,gui_wallpaper_state*state){
	ipcbus_result result={.timeout_ms=3000};
	int saved;
	if(bus<0||!state){errno=EINVAL;return -1;}
	if(ipcbus_read_property(bus,GUI_WALLPAPER_BUS_PATH,GUI_WALLPAPER_STATE_NAME,&result)<0)return -1;
	if(result.status<0){saved=-result.status;ipcbus_result_release(bus,&result);errno=saved;return -1;}
	if(wallpaper_parse_state(result.value,state)<0){saved=errno;ipcbus_result_release(bus,&result);errno=saved;return -1;}
	ipcbus_result_release(bus,&result);
	return 0;
}

int gui_wallpaper_set_preset(
	int bus,const char*expected_id,shell_prefs_wallpaper preset,
	gui_wallpaper_state*state,bool*changed
){
	ipcbus_value*args=NULL;
	ipcbus_result result={.timeout_ms=5000};
	ipcbus_view value;
	const char*id;
	size_t length;
	bool did_change;
	int saved;
	if(bus<0||!expected_id||!wallpaper_id_valid(expected_id,strlen(expected_id))||
		preset<SHELL_PREFS_WALLPAPER_AUTO||preset>SHELL_PREFS_WALLPAPER_SOLID){errno=EINVAL;return -1;}
	if(!(args=ipcbus_value_map())||
		ipcbus_value_set(args,"expected_id",ipcbus_value_string(expected_id))<0||
		ipcbus_value_set(args,"preset",ipcbus_value_string(shell_prefs_wallpaper_name(preset)))<0){
		ipcbus_value_free(args);errno=ENOMEM;return -1;
	}
	if(ipcbus_call_method(bus,GUI_WALLPAPER_BUS_PATH,GUI_WALLPAPER_SET_PRESET,args,&result)<0){
		saved=errno;ipcbus_value_free(args);errno=saved;return -1;
	}
	ipcbus_value_free(args);
	if(result.status<0){saved=-result.status;ipcbus_result_release(bus,&result);errno=saved;return -1;}
	value=result.value;
	if(!wallpaper_map_keys(value,(const char*const[]){"id","changed"},2)||
		!(id=ipcbus_view_string(ipcbus_view_get(value,"id"),&length))||
		!wallpaper_id_valid(id,length)||length>=GUI_WALLPAPER_ID_LENGTH+1U||
		!ipcbus_view_bool(ipcbus_view_get(value,"changed"),&did_change)){
		saved=EPROTO;ipcbus_result_release(bus,&result);errno=saved;return -1;
	}
	if(state){
		memset(state,0,sizeof(*state));memcpy(state->id,id,length);state->id[length]=0;
		state->preset=preset;state->image=false;
	}
	if(changed)*changed=did_change;
	ipcbus_result_release(bus,&result);
	return 0;
}

int gui_wallpaper_watch_state(int bus,ipcbus_event_cb callback,void*userdata){
	if(bus<0||!callback){errno=EINVAL;return -1;}
	return ipcbus_watch_property(bus,GUI_WALLPAPER_BUS_PATH,GUI_WALLPAPER_STATE_NAME,callback,userdata);
}

int gui_wallpaper_watch_events(int bus,ipcbus_event_cb callback,void*userdata){
	if(bus<0||!callback){errno=EINVAL;return -1;}
	return ipcbus_subscribe(bus,GUI_WALLPAPER_BUS_PATH,GUI_WALLPAPER_EVENTS_NAME,callback,userdata);
}
