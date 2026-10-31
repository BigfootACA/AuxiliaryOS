/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/app-launcher.h>
#include<gui/app-registry.h>
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-dialog.h>
#include<gui/lvgl-material.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<libintl.h>
#include<lvgl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>

typedef struct open_state open_state;

struct open_state{
	gui_app_registry registry;
	gui_app_launcher_file_info info;
	const char*path;
	const char*media_type;
	aux_lv_dialog*dialog;
	aux_lv_window*parent;
	lv_obj_t*indicators[GUI_APP_REGISTRY_LIMIT];
	size_t capable[GUI_APP_REGISTRY_LIMIT];
	size_t capable_count;
	size_t selected;
	unsigned output;
	char selected_id[GUI_APP_REGISTRY_ID_MAX];
	int error;
	bool always_use;
	bool accepted;
};

static void open_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... FILE\n"
		"Open FILE with its per-user MIME default or choose an application.\n\n"
		"  -d, --display=INDEX  pass output INDEX to graphical handlers\n"
		"  -c, --choose         choose an app even when a default exists\n"
		"  -h, --help           display this help and exit\n\n"
		"Options may appear before or after FILE. Use -- before a FILE beginning with -.\n",
		name
	);
}

static int open_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;return 0;
}

static int open_capable_apps(open_state*state){
	for(size_t index=0;index<state->registry.count;index++)
		if(gui_app_registry_handles(&state->registry.items[index],state->media_type)){
			if(state->capable_count==GUI_APP_REGISTRY_LIMIT){errno=E2BIG;return -1;}
			state->capable[state->capable_count++]=index;
		}
	if(!state->capable_count){errno=EOPNOTSUPP;return -1;}
	return 0;
}

static void open_update_rows(open_state*state){
	for(size_t index=0;index<state->capable_count;index++)
		lv_label_set_text(state->indicators[index],index==state->selected?LV_SYMBOL_OK:"");
}

static void open_row_clicked(lv_event_t*event){
	size_t index=(size_t)(uintptr_t)lv_event_get_user_data(event);
	open_state*state=lv_obj_get_user_data(lv_event_get_target(event));
	if(!state||index>=state->capable_count)return;
	state->selected=index;open_update_rows(state);
}

static void open_always_changed(lv_event_t*event){
	open_state*state=lv_event_get_user_data(event);
	state->always_use=lv_obj_has_state(lv_event_get_target(event),LV_STATE_CHECKED);
}

static void open_dialog_build(lv_obj_t*content,void*opaque){
	open_state*state=opaque;
	lv_obj_t*list;
	size_t visible_rows=state->capable_count<4U?state->capable_count:4U;
	lv_obj_set_height(content,LV_SIZE_CONTENT);
	if(!(list=lv_obj_create(content)))return;
	lv_obj_set_size(list,LV_PCT(100),aux_m3_dp((int32_t)(visible_rows*48U+4U)));
	lv_obj_set_flex_flow(list,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_all(list,0,0);
	lv_obj_set_style_pad_row(list,aux_m3_dp(4),0);
	lv_obj_set_style_border_width(list,0,0);
	lv_obj_set_scrollbar_mode(list,LV_SCROLLBAR_MODE_AUTO);
	for(size_t index=0;index<state->capable_count;index++){
		const gui_app_registry_entry*app=
			&state->registry.items[state->capable[index]];
		lv_obj_t*row=lv_button_create(list);
		lv_obj_t*label,*indicator;
		if(!row)continue;
		lv_obj_set_size(row,LV_PCT(100),aux_m3_dp(48));
		lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(row,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
		label=lv_label_create(row);
		lv_label_set_text(label,gui_app_registry_entry_title(app,gui_i18n_get_locale()));
		lv_label_set_long_mode(label,LV_LABEL_LONG_DOT);
		lv_obj_set_flex_grow(label,1);
		indicator=lv_label_create(row);
		lv_label_set_text(indicator,"");
		state->indicators[index]=indicator;
		lv_obj_add_event_cb(row,open_row_clicked,LV_EVENT_CLICKED,(void*)(uintptr_t)index);
		lv_obj_set_user_data(row,state);
	}
	lv_obj_t*checkbox=lv_checkbox_create(content);
	lv_checkbox_set_text(checkbox,dgettext("app-launcher","Always use this app"));
	lv_obj_set_height(checkbox,aux_m3_dp(48));
	lv_obj_add_event_cb(checkbox,open_always_changed,LV_EVENT_VALUE_CHANGED,state);
	open_update_rows(state);
}

static void open_dialog_done(
	void*opaque,aux_lv_dialog_response response,const char*text
){
	open_state*state=opaque;
	(void)text;
	if(response==AUX_LV_DIALOG_ACCEPT&&state->selected<state->capable_count){
		const gui_app_registry_entry*app=
			&state->registry.items[state->capable[state->selected]];
		strlcpy(state->selected_id,app->id,sizeof(state->selected_id));
		state->accepted=true;
	}
	state->dialog=NULL;
	aux_lv_app_request_quit();
}

static void open_build(lv_obj_t*screen,void*opaque){
	open_state*state=opaque;
	state->parent=aux_lv_window_for_display(lv_obj_get_display(screen));
	lv_obj_set_style_bg_opa(screen,LV_OPA_TRANSP,0);
}

static int open_tick(void*opaque){
	open_state*state=opaque;
	if(state->dialog)return 0;
	if(!state->parent||!aux_lv_window_alive(state->parent)){
		state->error=EIO;errno=state->error;return -1;
	}
	state->dialog=aux_lv_dialog_show(state->parent,&(struct aux_lv_dialog_options){
		.kind=AUX_LV_DIALOG_CUSTOM,
		.title=dgettext("app-launcher","Open with"),
		.message=state->path,
		.accept_label=dgettext("app-launcher","Open"),
		.cancel_label=dgettext("app-launcher","Cancel"),
		.build=open_dialog_build,.build_opaque=state,
	},open_dialog_done,state);
	if(!state->dialog){state->error=errno?:EIO;errno=state->error;return -1;}
	return 0;
}

static int open_choose(open_state*state){
	struct aux_lv_app_host host={
		.width=560,.height=320,.domain="app-launcher",
		.title=N_("Open with"),.build=open_build,.opaque=state,.tick=open_tick,
	};
	shell_prefs prefs;
	size_t visible_rows=state->capable_count<4U?state->capable_count:4U;
	int result;
	shell_prefs_init(&prefs);(void)shell_prefs_load(&prefs,NULL);
	host.output=state->output,host.dpi=prefs.dpi;
	host.height=(uint32_t)(320U+visible_rows*48U);
	{
		gui_window_caps caps;
		uint32_t dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
		host.width=shell_prefs_scale(host.width,dpi);
		host.height=shell_prefs_scale(host.height,dpi);
		if(caps.width&&host.width>caps.width)host.width=caps.width;
		if(caps.height&&host.height>caps.height)host.height=caps.height;
		host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
		host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	}
	result=aux_lv_app_run(&host);
	if(!result&&state->error){errno=state->error;return -1;}
	return result;
}

int open_main(int argc,char**argv){
	static const struct option long_options[]={
		{"display",required_argument,NULL,'d'},
		{"choose",no_argument,NULL,'c'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	open_state*state=calloc(1,sizeof(*state));
	const gui_app_launcher_backend*backend=gui_app_launcher_posix_backend();
	gui_app_launcher_options options={0};
	gui_app_launcher_request request;
	const char*path=NULL;
	unsigned display=0;
	bool choose=false;
	int option,result=1;
	if(!state){perror("open");return 1;}
	while((option=getopt_long(argc,argv,"d:ch",long_options,NULL))!=-1)switch(option){
	case 'd':
		if(open_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&display)<0){open_usage(argv[0]);return 2;}
		break;
	case 'c':choose=true;break;
	case 'h':open_usage(argv[0]);return 0;
	default:open_usage(argv[0]);return 2;
	}
	if(argc-optind!=1){open_usage(argv[0]);return 2;}
	path=argv[optind];state->path=path,state->output=display;
	if(backend->inspect(NULL,path,&state->info)<0){perror("open");goto done;}
	options.display=display,options.pass_display=true;
	if(S_ISDIR(state->info.mode)||!S_ISREG(state->info.mode)||
		(state->info.mode&(S_IXUSR|S_IXGRP|S_IXOTH))){
		if(gui_app_launcher_resolve(path,&state->info,&options,&request)<0){perror("open");goto done;}
		if(backend->execute(NULL,&request)<0){perror("open");goto done;}
		result=0;goto done;
	}
	state->media_type=gui_app_launcher_detect_type(path,&state->info);
	if(!state->media_type){perror("open: detect type");goto done;}
	if(gui_app_registry_query(&state->registry)<0){perror("open: application registry");goto done;}
	{
		char id[GUI_APP_REGISTRY_ID_MAX];
		if(!choose&&gui_app_registry_get_default(
			&state->registry,state->media_type,id,sizeof(id)
		)==0){
			options.registry=&state->registry,options.default_app_id=id;
			if(gui_app_launcher_resolve(path,&state->info,&options,&request)<0||
				backend->execute(NULL,&request)<0){perror("open");goto done;}
			result=0;goto done;
		}
		if(!choose&&errno!=ENOENT){perror("open: default application");goto done;}
	}
	if(open_capable_apps(state)<0){perror("open: capable applications");goto done;}
	if(open_choose(state)<0){perror("open: dialog");goto done;}
	if(!state->accepted){result=0;goto done;}
	if(state->always_use&&gui_app_registry_set_default(
		&state->registry,state->media_type,state->selected_id
	)<0){perror("open: save default");goto done;}
	options.registry=&state->registry,options.default_app_id=state->selected_id;
	if(gui_app_launcher_resolve(path,&state->info,&options,&request)<0||
		backend->execute(NULL,&request)<0){perror("open");goto done;}
	result=0;
done:
	if(state->dialog)aux_lv_dialog_close(state->dialog);
	gui_app_registry_clear(&state->registry);
	free(state);
	return result;
}
