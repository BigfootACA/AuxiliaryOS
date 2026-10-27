/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-script-ui.h>
#include"../script/script.h"
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>

#define UI_LISTENER_MAX 64U
#define UI_EVENT_MAX 64U
#define UI_CALLBACK_NAME_MAX 64U

enum ui_handle_kind{UI_HANDLE_WIDGET,UI_HANDLE_LISTENER};

typedef struct ui_listener{
	aux_lv_script_ui*ui;
	char*name;
	script_callback*callback;
	bool linked;
	struct ui_listener*next;
}ui_listener;

typedef struct ui_event{
	script_callback*callback;
	char*trigger,*user_data,*target;
	struct ui_event*next;
}ui_event;

typedef struct ui_handle{
	aux_lv_script_ui*ui;
	enum ui_handle_kind kind;
	lv_obj_t*obj;
	ui_listener*listener;
	struct ui_handle*next;
}ui_handle;

struct aux_lv_script_ui{
	unsigned refs;
	struct script*script;
	aux_lv_xml_doc*doc;
	aux_css_sheet*css;
	ui_listener*listeners;
	ui_event*event_head,*event_tail;
	ui_handle*handles;
	unsigned pending,overflows;
	size_t listener_count;
	bool restricted_before;
	int last_error;
	bool closed,dispatching,detached,failed,redraw;
};

static void ui_unref(aux_lv_script_ui*ui);

static void event_free(ui_event*event){
	if(!event)return;
	script_callback_unref(event->callback);
	free(event->trigger);free(event->user_data);free(event->target);free(event);
}

static void events_clear(aux_lv_script_ui*ui){
	while(ui->event_head){
		ui_event*event=ui->event_head;
		ui->event_head=event->next;
		event_free(event);
	}
	ui->event_tail=NULL;
	ui->pending=0;
}

static void listener_unlink(ui_listener*listener){
	aux_lv_script_ui*ui=listener->ui;
	ui_listener**link;
	if(!listener->linked)return;
	for(link=&ui->listeners;*link;link=&(*link)->next)
		if(*link==listener)break;
	if(*link)*link=listener->next;
	listener->next=NULL;
	listener->linked=false;
	ui->listener_count--;
	script_callback_unref(listener->callback);
	listener->callback=NULL;
}

static void listeners_clear(aux_lv_script_ui*ui){
	while(ui->listeners)listener_unlink(ui->listeners);
}

static void handle_unlink(ui_handle*handle){
	aux_lv_script_ui*ui=handle->ui;
	ui_handle**link;
	for(link=&ui->handles;*link;link=&(*link)->next)
		if(*link==handle)break;
	if(*link)*link=handle->next;
	handle->next=NULL;
}

static void handle_release(void*data){
	ui_handle*handle=data;
	if(!handle)return;
	handle_unlink(handle);
	if(handle->listener){
		listener_unlink(handle->listener);
		free(handle->listener->name);
		free(handle->listener);
	}
	ui_unref(handle->ui);
	free(handle);
}

static void ui_free(aux_lv_script_ui*ui){
	events_clear(ui);
	listeners_clear(ui);
	if(ui->doc)aux_lv_xml_close(ui->doc);
	aux_css_free(ui->css);
	free(ui);
}

static void ui_unref(aux_lv_script_ui*ui){
	if(ui&&!--ui->refs)ui_free(ui);
}

static ui_handle*handle_new(
	aux_lv_script_ui*ui,lv_obj_t*obj,ui_listener*listener,
	enum ui_handle_kind kind
){
	ui_handle*handle;
	if(ui->closed){ errno=ENOENT;return NULL; }
	if(!(handle=calloc(1,sizeof(*handle))))return NULL;
	handle->ui=ui;handle->obj=obj;handle->listener=listener;handle->kind=kind;
	handle->next=ui->handles;
	ui->handles=handle;
	ui->refs++;
	return handle;
}

static bool handle_known(aux_lv_script_ui*ui,const void*data){
	for(ui_handle*handle=ui->handles;handle;handle=handle->next)
		if(handle==data)return true;
	return false;
}

static ui_handle*value_handle(script_value*value){
	void*data;
	aux_lv_script_ui*ui;
	if(!value||!value->object){ errno=EINVAL;return NULL; }
	ui=script_app_data(value->object->owner);
	if(!ui){ errno=EINVAL;return NULL; }
	if(!(data=script_object_native_data(value->object))||!handle_known(ui,data)){
		errno=EINVAL;return NULL;
	}
	return data;
}

static int handle_object(script_value*value,lv_obj_t**obj){
	ui_handle*handle=value_handle(value);
	if(!handle||handle->kind!=UI_HANDLE_WIDGET){ errno=EINVAL;return -1; }
	if(handle->ui->closed||!handle->ui->doc){ errno=ENOENT;return -1; }
	if(!aux_lv_xml_contains(handle->ui->doc,handle->obj)){ errno=ENOENT;return -1; }
	*obj=handle->obj;
	return 0;
}

static const char*value_string(const script_value*value,size_t*length){
	size_t len;
	const char*text=ipcbus_value_as_string(value->value,&len);
	if(!text||strlen(text)!=len){ errno=EINVAL;return NULL; }
	if(length)*length=len;
	return text;
}

static int value_int(const script_value*value,int32_t*number){
	int64_t result;
	if(!ipcbus_value_as_int(value->value,&result)||
	   result<INT32_MIN||result>INT32_MAX){ errno=EINVAL;return -1; }
	*number=result;
	return 0;
}

static int value_bool(const script_value*value,bool*enabled){
	if(!ipcbus_value_as_bool(value->value,enabled)){ errno=EINVAL;return -1; }
	return 0;
}

static ui_listener*listener_find(aux_lv_script_ui*ui,const char*name){
	for(ui_listener*listener=ui->listeners;listener;listener=listener->next)
		if(!strcmp(listener->name,name))return listener;
	return NULL;
}

static int event_queue(
	aux_lv_script_ui*ui,const char*callback,lv_obj_t*target,
	const char*trigger,const char*user_data
){
	ui_listener*listener=listener_find(ui,callback);
	ui_event*event;
	const char*target_name;
	if(!listener){ errno=ENOENT;return -1; }
	if(ui->pending>=UI_EVENT_MAX){
		ui->overflows++;ui->last_error=E2BIG;errno=E2BIG;return -1;
	}
	if(!(event=calloc(1,sizeof(*event)))){ ui->failed=true;return -1; }
	event->callback=listener->callback;
	script_callback_ref(event->callback);
	event->trigger=strdup(trigger?trigger:"");
	event->target=strdup((target_name=aux_lv_xml_name_of(ui->doc,target))?target_name:"");
	if(user_data)event->user_data=strdup(user_data);
	if(!event->trigger||!event->target||(user_data&&!event->user_data)){
		event_free(event);ui->failed=true;errno=ENOMEM;return -1;
	}
	if(ui->event_tail)ui->event_tail->next=event;
	else ui->event_head=event;
	ui->event_tail=event;
	ui->pending++;
	return 0;
}

static ipcbus_value*event_payload(const ui_event*event){
	ipcbus_value*payload=ipcbus_value_map();
	if(!payload)return NULL;
	if(script_tree_set(payload,"trigger",ipcbus_value_string(event->trigger))<0||
	   script_tree_set(payload,"target",ipcbus_value_string(event->target))<0||
	   script_tree_set(payload,"user_data",event->user_data?
		ipcbus_value_string(event->user_data):ipcbus_value_null())<0){
		script_tree_free(payload);
		return NULL;
	}
	return payload;
}

static int xml_event(
	void*opaque,const char*callback,lv_obj_t*target,
	const char*trigger,const char*user_data
){
	aux_lv_script_ui*ui=opaque;
	if(!ui||ui->closed){ errno=ENOENT;return -1; }
	return event_queue(ui,callback,target,trigger,user_data);
}

static void xml_closing(void*opaque){
	aux_lv_script_ui*ui=opaque;
	if(!ui)return;
	ui->closed=true;
	ui->redraw=true;
	ui->doc=NULL;
	listeners_clear(ui);
	events_clear(ui);
}

static int ui_find(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	const char*name;
	lv_obj_t*obj;
	ui_handle*handle;
	(void)count;
	if(!ui||ui->closed){ errno=ENOENT;return -1; }
	if(!(name=value_string(args,NULL)))return -1;
	if(!(obj=aux_lv_xml_find(ui->doc,name)))return -1;
	if(!(handle=handle_new(ui,obj,NULL,UI_HANDLE_WIDGET)))return -1;
	if(!(result->object=script_object_native(script,handle,handle_release))){
		handle_release(handle);return -1;
	}
	return 0;
}

static int ui_text(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	lv_obj_t*obj;
	const char*text;
	if(handle_object(args,&obj)<0)return -1;
	if(count==2&&!(text=value_string(args+1,NULL)))return -1;
	if(count==2){
		if(lv_obj_check_type(obj,&lv_label_class))lv_label_set_text(obj,text);
		else if(lv_obj_check_type(obj,&lv_checkbox_class))lv_checkbox_set_text(obj,text);
		else{ errno=ENOTSUP;return -1; }
		ui->redraw=true;
	}
	if(lv_obj_check_type(obj,&lv_label_class))text=lv_label_get_text(obj);
	else if(lv_obj_check_type(obj,&lv_checkbox_class))text=lv_checkbox_get_text(obj);
	else{ errno=ENOTSUP;return -1; }
	result->value=ipcbus_value_string(text?text:"");
	return result->value?0:-1;
}

static int ui_value(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	lv_obj_t*obj;
	int32_t number;
	if(handle_object(args,&obj)<0)return -1;
	if(count==2&&value_int(args+1,&number)<0)return -1;
	if(lv_obj_check_type(obj,&lv_slider_class)){
		if(count==2){
			lv_slider_set_value(obj,number,LV_ANIM_OFF);
			ui->redraw=true;
		}
		number=lv_slider_get_value(obj);
	}else if(lv_obj_check_type(obj,&lv_bar_class)){
		if(count==2){
			lv_bar_set_value(obj,number,LV_ANIM_OFF);
			ui->redraw=true;
		}
		number=lv_bar_get_value(obj);
	}else if(lv_obj_check_type(obj,&lv_arc_class)){
		if(count==2){
			lv_arc_set_value(obj,number);
			ui->redraw=true;
		}
		number=lv_arc_get_value(obj);
	}else{ errno=ENOTSUP;return -1; }
	result->value=ipcbus_value_int(number);
	return result->value?0:-1;
}

static int ui_checked(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	lv_obj_t*obj;
	bool checked;
	if(handle_object(args,&obj)<0)return -1;
	if(count==2&&value_bool(args+1,&checked)<0)return -1;
	if(count==2){
		if(checked)lv_obj_add_state(obj,LV_STATE_CHECKED);
		else lv_obj_remove_state(obj,LV_STATE_CHECKED);
		ui->redraw=true;
	}
	result->value=ipcbus_value_bool(lv_obj_has_state(obj,LV_STATE_CHECKED));
	return result->value?0:-1;
}

static int ui_visible(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	lv_obj_t*obj;
	bool visible;
	if(handle_object(args,&obj)<0)return -1;
	if(count==2&&value_bool(args+1,&visible)<0)return -1;
	if(count==2){
		if(visible)lv_obj_remove_flag(obj,LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(obj,LV_OBJ_FLAG_HIDDEN);
		ui->redraw=true;
	}
	result->value=ipcbus_value_bool(!lv_obj_has_flag(obj,LV_OBJ_FLAG_HIDDEN));
	return result->value?0:-1;
}

static int ui_enabled(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	lv_obj_t*obj;
	bool enabled;
	if(handle_object(args,&obj)<0)return -1;
	if(count==2&&value_bool(args+1,&enabled)<0)return -1;
	if(count==2){
		if(enabled)lv_obj_remove_state(obj,LV_STATE_DISABLED);
		else lv_obj_add_state(obj,LV_STATE_DISABLED);
		ui->redraw=true;
	}
	result->value=ipcbus_value_bool(!lv_obj_has_state(obj,LV_STATE_DISABLED));
	return result->value?0:-1;
}

static int ui_class(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	lv_obj_t*obj;
	const char*classes;
	if(handle_object(args,&obj)<0)return -1;
	if(count==2){
		if(!(classes=value_string(args+1,NULL)))return -1;
		if(aux_css_set_class(obj,classes)<0)return -1;
		if(ui->css&&aux_css_apply_object(ui->css,obj)<0)return -1;
		ui->redraw=true;
	}
	classes=aux_css_get_class(obj);
	result->value=ipcbus_value_string(classes?classes:"");
	return result->value?0:-1;
}

static int ui_focus(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	lv_obj_t*obj;
	lv_group_t*group;
	(void)count;(void)result;
	if(handle_object(args,&obj)<0)return -1;
	if(!(group=lv_obj_get_group(obj))){ errno=ENOTSUP;return -1; }
	lv_group_focus_obj(obj);
	ui->redraw=true;
	return 0;
}

static int ui_on(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	const char*name;
	size_t length;
	ui_listener*listener;
	ui_handle*handle;
	(void)count;
	if(!ui||ui->closed){ errno=ENOENT;return -1; }
	if(!(name=value_string(args,&length)))return -1;
	if(!length){ errno=EINVAL;return -1; }
	if(length>=UI_CALLBACK_NAME_MAX){ errno=E2BIG;return -1; }
	if(ui->listener_count>=UI_LISTENER_MAX){ errno=E2BIG;return -1; }
	if(listener_find(ui,name)){ errno=EEXIST;return -1; }
	if(!(listener=calloc(1,sizeof(*listener))))return -1;
	if(!(listener->name=strdup(name))){ free(listener);return -1; }
	listener->ui=ui;
	listener->callback=args[1].callback;
	script_callback_ref(listener->callback);
	listener->linked=true;
	listener->next=ui->listeners;
	ui->listeners=listener;
	ui->listener_count++;
	if(!(handle=handle_new(ui,NULL,listener,UI_HANDLE_LISTENER))){
		listener_unlink(listener);free(listener->name);free(listener);return -1;
	}
	if(!(result->object=script_object_native(script,handle,handle_release))){
		handle_release(handle);return -1;
	}
	return 0;
}

static int ui_close(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	(void)args;(void)count;(void)result;
	if(!ui){ errno=EINVAL;return -1; }
	return aux_lv_script_ui_close(ui);
}

static const script_api ui_apis[]={
	{"ui.find","s",'o',ui_find},
	{"ui.text","ov?",'v',ui_text},
	{"ui.value","ov?",'v',ui_value},
	{"ui.checked","ov?",'v',ui_checked},
	{"ui.visible","ob?",'v',ui_visible},
	{"ui.enabled","ob?",'v',ui_enabled},
	{"ui.class","os?",'v',ui_class},
	{"ui.focus","o",'-',ui_focus},
	{"ui.on","sc",'o',ui_on},
	{"ui.close","",'-',ui_close},
};

aux_lv_script_ui*aux_lv_script_ui_load(
	struct script*script,lv_obj_t*parent,
	const char*xml,size_t xml_length,const char*xml_path,
	const char*css,size_t css_length,const char*css_path,
	aux_lv_script_ui_diag*diag
){
	aux_lv_script_ui*ui=NULL;
	aux_css_sheet*sheet=NULL;
	struct aux_lv_xml_options options={0};
	if(diag)*diag=(aux_lv_script_ui_diag){0};
	if(!script||!parent||!xml){ errno=EINVAL;return NULL; }
	if(script->app_apis||script->app_api_count){ errno=EBUSY;return NULL; }
	if(css&&css_length){
		if(!(sheet=aux_css_parse(css,css_length,css_path?css_path:"<css>",
		   diag?&diag->css:NULL)))return NULL;
	}
	if(!(ui=calloc(1,sizeof(*ui)))){
		aux_css_free(sheet);return NULL;
	}
	ui->refs=1;ui->script=script;ui->css=sheet;
	ui->restricted_before=script->restricted;
	options.css=sheet;
	options.event=xml_event;options.event_opaque=ui;
	options.closing=xml_closing;options.closing_opaque=ui;
	if(!(ui->doc=aux_lv_xml_load(parent,xml,xml_length,xml_path,&options,
	   diag?&diag->xml:NULL))){
		int error=errno;
		ui_unref(ui);errno=error;return NULL;
	}
	script_set_restricted(script,true);
	script_set_app_apis(script,ui_apis,sizeof(ui_apis)/sizeof(*ui_apis),ui);
	return ui;
}

int aux_lv_script_ui_dispatch(aux_lv_script_ui*ui,size_t max_events){
	size_t handled=0;
	if(!ui){ errno=EINVAL;return -1; }
	if(ui->dispatching){ errno=EBUSY;return -1; }
	if(ui->closed||ui->failed){ errno=ui->closed?ENOENT:ui->last_error?:EIO;return -1; }
	if(!max_events||max_events>UI_EVENT_MAX)max_events=UI_EVENT_MAX;
	ui->dispatching=true;
	while(ui->event_head&&handled<max_events){
		ui_event*event=ui->event_head;
		ipcbus_value*payload;
		int rc;
		ui->event_head=event->next;
		if(!ui->event_head)ui->event_tail=NULL;
		ui->pending--;
		if(!(payload=event_payload(event))){
			ui->failed=true;ui->last_error=ENOMEM;
			event_free(event);errno=ENOMEM;break;
		}
		rc=event->callback->invoke(event->callback,payload);
		script_tree_free(payload);
		event_free(event);
		handled++;
		if(rc<0){
			ui->failed=true;ui->last_error=EIO;errno=EIO;break;
		}
		if(ui->closed)break;
	}
	ui->dispatching=false;
	return ui->failed?-1:0;
}

int aux_lv_script_ui_close(aux_lv_script_ui*ui){
	if(!ui){ errno=EINVAL;return -1; }
	if(ui->closed)return 0;
	ui->closed=true;
	ui->redraw=true;
	listeners_clear(ui);
	events_clear(ui);
	if(ui->doc){
		lv_obj_t*root=aux_lv_xml_root(ui->doc);
		if(root)aux_css_clear(root);
		aux_lv_xml_close(ui->doc);
		ui->doc=NULL;
	}
	aux_css_free(ui->css);
	ui->css=NULL;
	return 0;
}

void aux_lv_script_ui_destroy(aux_lv_script_ui*ui){
	if(!ui)return;
	if(!ui->detached&&ui->script&&script_app_data(ui->script)==ui){
		script_set_app_apis(ui->script,NULL,0,NULL);
		script_set_restricted(ui->script,ui->restricted_before);
		ui->detached=true;
	}
	(void)aux_lv_script_ui_close(ui);
	ui_unref(ui);
}

lv_obj_t*aux_lv_script_ui_root(const aux_lv_script_ui*ui){
	if(!ui||ui->closed||!ui->doc){ errno=ENOENT;return NULL; }
	return aux_lv_xml_root(ui->doc);
}

bool aux_lv_script_ui_closed(const aux_lv_script_ui*ui){ return !ui||ui->closed; }
unsigned aux_lv_script_ui_pending(const aux_lv_script_ui*ui){ return ui?ui->pending:0; }
unsigned aux_lv_script_ui_overflows(const aux_lv_script_ui*ui){ return ui?ui->overflows:0; }
bool aux_lv_script_ui_take_redraw(aux_lv_script_ui*ui){
	bool redraw;
	if(!ui)return false;
	redraw=ui->redraw;
	ui->redraw=false;
	return redraw;
}
