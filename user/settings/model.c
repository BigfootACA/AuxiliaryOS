/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"settings-private.h"
#include<errno.h>
#include<limits.h>
#include<string.h>

static void settings_apply_appearance(settings_model*model){
	gui_theme_default(&model->theme);
	switch(model->theme_mode){
	case SETTINGS_THEME_DARK:break;
	case SETTINGS_THEME_LIGHT:
		model->theme.background=GUI_COLOR(244,246,249,255);
		model->theme.surface=GUI_COLOR(255,255,255,255);
		model->theme.surface_alt=GUI_COLOR(226,231,238,255);
		model->theme.foreground=GUI_COLOR(26,31,38,255);
		model->theme.muted=GUI_COLOR(91,101,115,255);
		model->theme.accent=GUI_COLOR(0,105,181,255);
		model->theme.accent_text=GUI_COLOR_WHITE;
		model->theme.border=GUI_COLOR(167,177,190,255);
		model->theme.focus=GUI_COLOR(180,90,0,255);
		break;
	case SETTINGS_THEME_HIGH_CONTRAST:
		gui_theme_high_contrast(&model->theme,true);
		break;
	}
	(void)gui_theme_set_density(&model->theme,model->density);
}

int settings_model_init(
	settings_model*model,const settings_backend_ops*backend,void*opaque,
	settings_theme_mode theme,gui_theme_density density
){
	if(!model||!backend||!backend->network||!backend->system||
		theme>=SETTINGS_THEME_COUNT||density>=SETTINGS_DENSITY_COUNT){
		errno=EINVAL;
		return -1;
	}
	memset(model,0,sizeof(*model));
	model->backend=backend,model->backend_opaque=opaque;
	model->theme_mode=theme,model->density=density;
	model->focused=true,model->dirty=true;
	settings_apply_appearance(model);
	return 0;
}

int settings_model_set_page(settings_model*model,settings_page page){
	if(!model||page>=SETTINGS_PAGE_COUNT){errno=EINVAL;return -1;}
	if(model->page==page)return 0;
	model->page=page,model->dirty=true;
	return 1;
}

int settings_model_set_theme(settings_model*model,settings_theme_mode theme){
	if(!model||theme>=SETTINGS_THEME_COUNT){errno=EINVAL;return -1;}
	if(model->theme_mode==theme)return 0;
	model->theme_mode=theme;
	settings_apply_appearance(model);
	model->dirty=true;
	return 1;
}

int settings_model_set_density(settings_model*model,gui_theme_density density){
	if(!model||density>=SETTINGS_DENSITY_COUNT){errno=EINVAL;return -1;}
	if(model->density==density)return 0;
	model->density=density;
	settings_apply_appearance(model);
	model->dirty=true;
	return 1;
}

int settings_model_refresh(settings_model*model,settings_page page){
	int result=0,saved=0;
	if(!model||page>=SETTINGS_PAGE_COUNT){errno=EINVAL;return -1;}
	if(page==SETTINGS_PAGE_NETWORK){
		settings_network_info info={0};
		if(model->backend->network(model->backend_opaque,&info)<0)
			result=-1,saved=errno,model->network_valid=false;
		else model->network=info,model->network_valid=true;
	}else if(page==SETTINGS_PAGE_SYSTEM){
		settings_system_info info={0};
		if(model->backend->system(model->backend_opaque,&info)<0)
			result=-1,saved=errno,model->system_valid=false;
		else model->system=info,model->system_valid=true;
	}
	if(model->refresh_generation<UINT64_MAX)model->refresh_generation++;
	model->dirty=true;
	if(result<0)errno=saved;
	return result;
}

int settings_model_set_display(
	settings_model*model,const struct window_ioctl_caps*caps,
	const struct window_ioctl_info*info
){
	if(!model||!caps||!info||caps->version!=WINDOW_ABI_VERSION||
		info->version!=WINDOW_ABI_VERSION){errno=EINVAL;return -1;}
	model->display_caps=*caps,model->window_info=*info;
	model->display_valid=true,model->dirty=true;
	return 0;
}

static bool settings_input_source_equal(
	const settings_input_source*source,const struct window_event_input*input
){
	return source->kind==input->source_kind&&source->bustype==input->source_bustype&&
		source->vendor==input->source_vendor&&source->product==input->source_product&&
		source->version==input->source_version;
}

int settings_model_observe_input(
	settings_model*model,const struct window_event*event
){
	settings_input_source*source=NULL;
	if(!model||!event||event->version!=WINDOW_ABI_VERSION){errno=EINVAL;return -1;}
	if(!(event->flags&WINDOW_EVENT_HAS_SOURCE)&&
		!event->input.source_kind)return 0;
	for(size_t index=0;index<model->input_source_count;index++)
		if(settings_input_source_equal(&model->input_sources[index],&event->input)){
			source=&model->input_sources[index];
			break;
		}
	if(!source){
		if(model->input_source_count<SETTINGS_MAX_INPUT_SOURCES)
			source=&model->input_sources[model->input_source_count++];
		else{
			source=&model->input_sources[0];
			for(size_t index=1;index<model->input_source_count;index++)
				if(model->input_sources[index].timestamp_ms<source->timestamp_ms)
					source=&model->input_sources[index];
		}
		*source=(settings_input_source){
			.kind=event->input.source_kind,
			.bustype=event->input.source_bustype,
			.vendor=event->input.source_vendor,
			.product=event->input.source_product,
			.version=event->input.source_version,
		};
	}
	source->timestamp_ms=event->input.timestamp_ms;
	source->sequence=event->input.sequence;
	if(source->events<UINT64_MAX)source->events++;
	if(model->page==SETTINGS_PAGE_INPUT)model->dirty=true;
	return 1;
}

const char*settings_input_kind_name(uint32_t kind){
	switch(kind){
	case WINDOW_INPUT_SOURCE_KEYBOARD:return "Keyboard";
	case WINDOW_INPUT_SOURCE_MOUSE:return "Mouse";
	case WINDOW_INPUT_SOURCE_TOUCHPAD:return "Touchpad";
	case WINDOW_INPUT_SOURCE_TOUCHSCREEN:return "Touchscreen";
	case WINDOW_INPUT_SOURCE_TABLET:return "Tablet";
	case WINDOW_INPUT_SOURCE_BUTTONS:return "Buttons";
	case WINDOW_INPUT_SOURCE_REMOTE_CONTROL:return "Remote control";
	default:return "Input device";
	}
}
