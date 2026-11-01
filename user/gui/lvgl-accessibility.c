/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"lvgl-accessibility.h"
#include<gui/lvgl-window.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<misc/lv_area_private.h>
#include<misc/lv_text_private.h>
#include<widgets/table/lv_table_private.h>

#define AUX_LV_ACCESSIBILITY_NODE_LIMIT 512U
#define AUX_LV_ACCESSIBILITY_TEXT_LIMIT 65536U
/* A text area's value is told up to this much: an editor's whole file would not fit in a tree. */
#define AUX_LV_ACCESSIBILITY_VALUE_LIMIT 4096U
/* All the names and values of a tree, under what the window system takes. */
#define AUX_LV_ACCESSIBILITY_TREE_TEXT_LIMIT (WINDOW_ACCESSIBILITY_TEXT_MAX/2U)
#define AUX_LV_ACCESSIBILITY_ROOT UINT64_C(1)
#define AUX_LV_ACCESSIBILITY_HASH_OFFSET UINT64_C(1469598103934665603)
#define AUX_LV_ACCESSIBILITY_HASH_PRIME UINT64_C(1099511628211)

struct aux_lv_accessibility{
	char title[WINDOW_TITLE_MAX];
	gui_accessibility_node nodes[AUX_LV_ACCESSIBILITY_NODE_LIMIT];
	/* The objects the nodes were read from, by node, to act on them, and the table row a node is, or -1. */
	lv_obj_t*objects[AUX_LV_ACCESSIBILITY_NODE_LIMIT];
	int32_t rows[AUX_LV_ACCESSIBILITY_NODE_LIMIT];
	gui_accessibility_tree tree;
	/* Names and values that are not an object's own text, as this read made them. */
	char text[AUX_LV_ACCESSIBILITY_TEXT_LIMIT];
	size_t text_used;
	/* What the nodes of this read tell in all. */
	size_t tree_text;
	uint64_t hash;
	uint64_t last_ms;
	bool published;
	bool dirty;
	/* The output has no accessibility: nothing is published, and nothing asked again. */
	bool unsupported;
};

/* What an icon says, for buttons that show nothing but one. */
static const struct{const char*symbol;const char*name;}aux_lv_symbol_names[]={
	{LV_SYMBOL_CLOSE,"Close"},{LV_SYMBOL_OK,"OK"},{LV_SYMBOL_PLUS,"Add"},{LV_SYMBOL_MINUS,"Remove"},
	{LV_SYMBOL_LEFT,"Back"},{LV_SYMBOL_RIGHT,"Forward"},{LV_SYMBOL_UP,"Up"},{LV_SYMBOL_DOWN,"Down"},
	{LV_SYMBOL_HOME,"Home"},{LV_SYMBOL_SETTINGS,"Settings"},{LV_SYMBOL_TRASH,"Delete"},
	{LV_SYMBOL_SAVE,"Save"},{LV_SYMBOL_EDIT,"Edit"},{LV_SYMBOL_REFRESH,"Refresh"},
	{LV_SYMBOL_POWER,"Power"},{LV_SYMBOL_LIST,"Menu"},{LV_SYMBOL_BARS,"Menu"},
	{LV_SYMBOL_DIRECTORY,"Folder"},{LV_SYMBOL_FILE,"File"},{LV_SYMBOL_COPY,"Copy"},
	{LV_SYMBOL_PASTE,"Paste"},{LV_SYMBOL_CUT,"Cut"},{LV_SYMBOL_PLAY,"Play"},{LV_SYMBOL_PAUSE,"Pause"},
	{LV_SYMBOL_STOP,"Stop"},{LV_SYMBOL_PREV,"Previous"},{LV_SYMBOL_NEXT,"Next"},
	{LV_SYMBOL_EYE_OPEN,"Show"},{LV_SYMBOL_EYE_CLOSE,"Hide"},{LV_SYMBOL_KEYBOARD,"Keyboard"},
	{LV_SYMBOL_BACKSPACE,"Backspace"},{LV_SYMBOL_NEW_LINE,"Enter"},{LV_SYMBOL_DOWNLOAD,"Download"},
	{LV_SYMBOL_UPLOAD,"Upload"},{LV_SYMBOL_IMAGE,"Image"},{LV_SYMBOL_WARNING,"Warning"},
	{LV_SYMBOL_BELL,"Notifications"},{LV_SYMBOL_WIFI,"Wi-Fi"},{LV_SYMBOL_BLUETOOTH,"Bluetooth"},
	{LV_SYMBOL_VOLUME_MAX,"Volume"},{LV_SYMBOL_MUTE,"Mute"},{LV_SYMBOL_ENVELOPE,"Mail"},
	{LV_SYMBOL_GPS,"Location"},{LV_SYMBOL_CALL,"Call"},{LV_SYMBOL_DRIVE,"Drive"},
	{LV_SYMBOL_SHUFFLE,"Shuffle"},{LV_SYMBOL_LOOP,"Repeat"},{LV_SYMBOL_EJECT,"Eject"},
};

static uint64_t aux_lv_accessibility_now_ms(void){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

aux_lv_accessibility*aux_lv_accessibility_create(const char*title){
	aux_lv_accessibility*accessibility=calloc(1,sizeof(*accessibility));
	if(!accessibility)return NULL;
	if(title)strlcpy(accessibility->title,title,sizeof(accessibility->title));
	accessibility->dirty=true;
	return accessibility;
}

void aux_lv_accessibility_destroy(aux_lv_accessibility*accessibility){
	free(accessibility);
}

void aux_lv_accessibility_invalidate(aux_lv_accessibility*accessibility){
	if(accessibility)accessibility->dirty=true;
}

bool aux_lv_accessibility_pending(const aux_lv_accessibility*accessibility){
	return accessibility&&accessibility->dirty&&!accessibility->unsupported;
}

/* An object's own name rides on the handler that frees it with the object. */
static void aux_lv_accessible_name_free(lv_event_t*event){
	free(lv_event_get_user_data(event));
}

static lv_event_dsc_t*aux_lv_accessible_name_dsc(lv_obj_t*object,uint32_t*index){
	uint32_t count=lv_obj_get_event_count(object);
	for(uint32_t at=0;at<count;at++){
		lv_event_dsc_t*dsc=lv_obj_get_event_dsc(object,at);
		if(dsc&&lv_event_dsc_get_cb(dsc)==aux_lv_accessible_name_free){
			if(index)*index=at;
			return dsc;
		}
	}
	return NULL;
}

int aux_lv_set_accessible_name(void*object,const char*name){
	lv_event_dsc_t*dsc;
	uint32_t index;
	char*copy=NULL;
	if(!object){errno=EINVAL;return -1;}
	if(name&&!(copy=strdup(name)))return -1;
	if((dsc=aux_lv_accessible_name_dsc(object,&index))){
		free(lv_event_dsc_get_user_data(dsc));
		(void)lv_obj_remove_event(object,index);
	}
	if(copy)lv_obj_add_event_cb(object,aux_lv_accessible_name_free,LV_EVENT_DELETE,copy);
	return 0;
}

static const char*aux_lv_accessible_name(lv_obj_t*object){
	lv_event_dsc_t*dsc=aux_lv_accessible_name_dsc(object,NULL);
	return dsc?lv_event_dsc_get_user_data(dsc):NULL;
}

/* A private-use glyph: LVGL's symbols start with one. */
static size_t aux_lv_symbol_length(const char*text){
	const uint8_t*bytes=(const uint8_t*)text;
	if(bytes[0]==0xEF&&bytes[1]>=0x80&&bytes[1]<=0xA3&&bytes[2])return 3;
	return 0;
}

static const char*aux_lv_symbol_name(const char*text){
	for(size_t index=0;index<sizeof(aux_lv_symbol_names)/sizeof(aux_lv_symbol_names[0]);index++)
		if(!strncmp(text,aux_lv_symbol_names[index].symbol,strlen(aux_lv_symbol_names[index].symbol)))
			return aux_lv_symbol_names[index].name;
	return NULL;
}

/* Text kept for this read; NULL when there is no room left, which leaves the node unnamed. */
static char*aux_lv_accessibility_keep(aux_lv_accessibility*accessibility,const char*text,size_t length){
	char*kept;
	if(length>=sizeof(accessibility->text)-accessibility->text_used)return NULL;
	kept=accessibility->text+accessibility->text_used;
	memcpy(kept,text,length);
	kept[length]=0;
	accessibility->text_used+=length+1;
	return kept;
}

/*
 * What a control is called: the text of the labels in it, icons left out,
 * or the name of its icon when it shows nothing else.
 */
static void aux_lv_collect_label_text(lv_obj_t*object,char*buffer,size_t capacity,size_t*used,const char**icon){
	uint32_t count=lv_obj_get_child_count(object);
	if(lv_obj_has_class(object,&lv_label_class)&&!lv_obj_has_flag(object,LV_OBJ_FLAG_HIDDEN)){
		const char*text=lv_label_get_text(object);
		size_t skip,length;
		if(text&&(skip=aux_lv_symbol_length(text))){
			if(!*icon)*icon=aux_lv_symbol_name(text);
			text+=skip;
			while(*text==' ')text++;
		}
		length=text?strlen(text):0;
		if(length&&*used+length+2<capacity){
			if(*used)buffer[(*used)++]=' ';
			memcpy(buffer+*used,text,length);
			*used+=length;
			buffer[*used]=0;
		}
	}
	for(uint32_t index=0;index<count;index++)
		aux_lv_collect_label_text(lv_obj_get_child(object,(int32_t)index),buffer,capacity,used,icon);
}

static const char*aux_lv_control_name(aux_lv_accessibility*accessibility,lv_obj_t*object){
	char buffer[256]={0};
	const char*icon=NULL;
	size_t used=0;
	aux_lv_collect_label_text(object,buffer,sizeof(buffer),&used,&icon);
	if(used)return aux_lv_accessibility_keep(accessibility,buffer,used);
	return icon;
}

/* A plain container a click handler made a control of, such as a card or a list row. */
static bool aux_lv_is_clickable_container(lv_obj_t*object){
	uint32_t handlers=lv_obj_get_event_count(object)-(aux_lv_accessible_name_dsc(object,NULL)?1U:0U);
	return lv_obj_get_class(object)==&lv_obj_class&&lv_obj_has_flag(object,LV_OBJ_FLAG_CLICKABLE)&&
		handlers>0&&lv_obj_get_child_count(object)>0;
}

bool aux_lv_accessibility_describe(lv_obj_t*object,gui_accessibility_role*role,const char**name){
	if(!object||!role)return false;
	if(name)*name=NULL;
	if(lv_obj_has_class(object,&lv_msgbox_class))*role=GUI_ACCESSIBILITY_ROLE_DIALOG;
	else if(lv_obj_has_class(object,&lv_menu_class))*role=GUI_ACCESSIBILITY_ROLE_MENU;
	else if(lv_obj_has_class(object,&lv_list_button_class))
		*role=GUI_ACCESSIBILITY_ROLE_LIST_ITEM;
	else if(lv_obj_has_class(object,&lv_list_class))*role=GUI_ACCESSIBILITY_ROLE_LIST;
	/* A message box's buttons are plain objects that look and act as buttons. */
	else if(lv_obj_has_class(object,&lv_button_class)||lv_obj_has_class(object,&lv_imagebutton_class)||
		lv_obj_has_class(object,&lv_msgbox_footer_button_class)||
		lv_obj_has_class(object,&lv_msgbox_header_button_class)||
		lv_obj_has_class(object,&lv_dropdown_class)||aux_lv_is_clickable_container(object))
		*role=GUI_ACCESSIBILITY_ROLE_BUTTON;
	else if(lv_obj_has_class(object,&lv_checkbox_class)||lv_obj_has_class(object,&lv_switch_class))
		*role=GUI_ACCESSIBILITY_ROLE_CHECKBOX;
	else if(lv_obj_has_class(object,&lv_slider_class))*role=GUI_ACCESSIBILITY_ROLE_SLIDER;
	else if(lv_obj_has_class(object,&lv_bar_class))*role=GUI_ACCESSIBILITY_ROLE_PROGRESS;
	else if(lv_obj_has_class(object,&lv_textarea_class))*role=GUI_ACCESSIBILITY_ROLE_TEXT_FIELD;
	else if(lv_obj_has_class(object,&lv_table_class))*role=GUI_ACCESSIBILITY_ROLE_LIST;
	else if(lv_obj_has_class(object,&lv_label_class))*role=GUI_ACCESSIBILITY_ROLE_LABEL;
	else if(lv_obj_get_class(object)==&lv_obj_class&&lv_obj_get_child_count(object)>0){
		if(lv_obj_has_flag(object,LV_OBJ_FLAG_SCROLLABLE))
			*role=GUI_ACCESSIBILITY_ROLE_LIST;
		else *role=GUI_ACCESSIBILITY_ROLE_GROUP;
	}
	else return false;
	if(name&&*role==GUI_ACCESSIBILITY_ROLE_LABEL&&(*name=lv_label_get_text(object))){
		/* An icon before the text is drawn, not read. */
		size_t skip=aux_lv_symbol_length(*name);
		if(skip)for(*name+=skip;**name==' ';)(*name)++;
	}
	return true;
}

/* A switch says nothing itself: the text beside it in its row names it. */
static const char*aux_lv_switch_name(aux_lv_accessibility*accessibility,lv_obj_t*object){
	lv_obj_t*row=lv_obj_get_parent(object);
	char buffer[256]={0};
	const char*icon=NULL;
	size_t used=0;
	if(!row)return NULL;
	for(uint32_t index=0;index<lv_obj_get_child_count(row);index++){
		lv_obj_t*child=lv_obj_get_child(row,(int32_t)index);
		if(child!=object)aux_lv_collect_label_text(child,buffer,sizeof(buffer),&used,&icon);
	}
	return used?aux_lv_accessibility_keep(accessibility,buffer,used):NULL;
}

static uint32_t aux_lv_object_state(lv_obj_t*object){
	uint32_t state=0;
	if(lv_obj_has_state(object,LV_STATE_DISABLED))state|=GUI_ACCESSIBILITY_STATE_DISABLED;
	if(lv_obj_has_state(object,LV_STATE_FOCUSED))state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
	if(lv_obj_has_state(object,LV_STATE_CHECKED))state|=GUI_ACCESSIBILITY_STATE_CHECKED;
	return state;
}

/* Names a node, as far as what the tree can still tell allows; past that, nodes still come, unnamed. */
static void aux_lv_accessibility_name(
	aux_lv_accessibility*accessibility,gui_accessibility_node*node,const char*name
){
	if(name&&*name){
		node->name=name;
		node->name_length=strnlen(name,AUX_LV_ACCESSIBILITY_VALUE_LIMIT);
	}
	if(node->value)node->value_length=strnlen(node->value,AUX_LV_ACCESSIBILITY_VALUE_LIMIT);
	if(accessibility->tree_text+node->name_length+node->value_length>AUX_LV_ACCESSIBILITY_TREE_TEXT_LIMIT){
		node->name=node->value=NULL;
		node->name_length=node->value_length=0;
	}
	accessibility->tree_text+=node->name_length+node->value_length;
}

/* Fills the node an object becomes; false for one that is not a control or text. */
static bool aux_lv_accessibility_node(
	aux_lv_accessibility*accessibility,lv_obj_t*object,bool inside_control,gui_accessibility_node*node
){
	gui_accessibility_role role;
	const char*name=NULL;
	lv_area_t coords;
	if(!aux_lv_accessibility_describe(object,&role,&name))return false;
	/* A control's own labels are its name, not nodes of their own. */
	if(role==GUI_ACCESSIBILITY_ROLE_LABEL&&(inside_control||!name||!*name))return false;
	lv_obj_get_coords(object,&coords);
	*node=(gui_accessibility_node){
		.id=(uint64_t)(uintptr_t)object,
		.parent_id=AUX_LV_ACCESSIBILITY_ROOT,
		.role=role,
		.state=aux_lv_object_state(object),
		.frame={coords.x1,coords.y1,(uint32_t)lv_area_get_width(&coords),(uint32_t)lv_area_get_height(&coords)},
	};
	switch(role){
	case GUI_ACCESSIBILITY_ROLE_BUTTON:
	case GUI_ACCESSIBILITY_ROLE_LIST_ITEM:
		node->actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE);
		if(lv_obj_has_class(object,&lv_dropdown_class)){
			char selected[128];
			lv_dropdown_get_selected_str(object,selected,sizeof(selected));
			node->value=aux_lv_accessibility_keep(accessibility,selected,strlen(selected));
		}
		name=aux_lv_control_name(accessibility,object);
		if(lv_obj_has_flag(object,LV_OBJ_FLAG_CHECKABLE))
			node->actions|=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_TOGGLE);
		break;
	case GUI_ACCESSIBILITY_ROLE_CHECKBOX:
		node->actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_TOGGLE);
		name=lv_obj_has_class(object,&lv_checkbox_class)?lv_checkbox_get_text(object):
			aux_lv_switch_name(accessibility,object);
		break;
	case GUI_ACCESSIBILITY_ROLE_SLIDER:
	case GUI_ACCESSIBILITY_ROLE_PROGRESS:
		node->numeric=true;
		if(role==GUI_ACCESSIBILITY_ROLE_SLIDER){
			node->value_now=lv_slider_get_value(object);
			node->value_minimum=lv_slider_get_min_value(object);
			node->value_maximum=lv_slider_get_max_value(object);
			node->actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_INCREMENT)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_DECREMENT)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_SET_VALUE);
			name=aux_lv_switch_name(accessibility,object);
		}else{
			node->value_now=lv_bar_get_value(object);
			node->value_minimum=lv_bar_get_min_value(object);
			node->value_maximum=lv_bar_get_max_value(object);
		}
		if(node->value_minimum>node->value_maximum)node->value_minimum=node->value_maximum;
		if(node->value_now<node->value_minimum)node->value_now=node->value_minimum;
		if(node->value_now>node->value_maximum)node->value_now=node->value_maximum;
		node->value_step=1;
		break;
	case GUI_ACCESSIBILITY_ROLE_TEXT_FIELD:
		node->actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE);
		if(lv_textarea_get_password_mode(object)){
			const char*masked="";
			const char*text=lv_textarea_get_text(object);
			const char*bullet=lv_textarea_get_password_bullet(object);
			size_t count=text?lv_text_get_encoded_length(text):0U;
			size_t bullet_length=strlen(bullet);
			char value[1024];
			size_t used=0;
			node->state|=GUI_ACCESSIBILITY_STATE_PROTECTED;
			while(count--&&bullet_length&&used+bullet_length<sizeof(value)){
				memcpy(value+used,bullet,bullet_length);
				used+=bullet_length;
			}
			if(used)masked=aux_lv_accessibility_keep(accessibility,value,used);
			node->value=masked;
		}
		else node->value=lv_textarea_get_text(object);
		if(!lv_textarea_get_one_line(object))node->state|=GUI_ACCESSIBILITY_STATE_MULTILINE;
		name=lv_textarea_get_placeholder_text(object);
		break;
	default:break;
	}
	if(aux_lv_accessible_name(object))name=aux_lv_accessible_name(object);
	else if(name&&aux_lv_symbol_length(name)){
		/* An icon before a placeholder or a check box's text is drawn, not read. */
		const char*text=name+aux_lv_symbol_length(name);
		while(*text==' ')text++;
		if(*text)name=text;
	}
	aux_lv_accessibility_name(accessibility,node,name);
	return true;
}

/* A table's rows are what a screen reader walks: each one in view an item, its cells read in order. */
static void aux_lv_accessibility_table(
	aux_lv_accessibility*accessibility,lv_obj_t*table,const lv_area_t*visible
){
	const lv_table_t*data=(const lv_table_t*)table;
	lv_area_t coords,row,shown;
	int32_t y;
	lv_obj_get_coords(table,&coords);
	y=coords.y1+lv_obj_get_style_pad_top(table,LV_PART_MAIN)-lv_obj_get_scroll_y(table);
	for(uint32_t index=0;index<data->row_cnt&&index<UINT16_MAX-1U;index++){
		gui_accessibility_node node;
		char text[256];
		size_t used=0;
		row=(lv_area_t){coords.x1,y,coords.x2,y+data->row_h[index]-1};
		y+=data->row_h[index];
		if(!lv_area_intersect(&shown,&row,visible))continue;
		if(accessibility->tree.count>=AUX_LV_ACCESSIBILITY_NODE_LIMIT)return;
		for(uint32_t column=0;column<data->col_cnt;column++){
			const char*cell=lv_table_get_cell_value(table,index,column);
			size_t length=cell?strlen(cell):0;
			if(!length||used+3U>=sizeof(text))continue;
			if(used)text[used++]=',',text[used++]=' ';
			if(length>sizeof(text)-used-1U)length=sizeof(text)-used-1U;
			memcpy(text+used,cell,length);
			used+=length;
		}
		/* User addresses stay below bit 48: the row rides above them. */
		node=(gui_accessibility_node){
			.id=(uint64_t)(uintptr_t)table|(uint64_t)(index+1U)<<48,
			.parent_id=(uint64_t)(uintptr_t)table,
			.role=GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
			.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
			.frame={shown.x1,shown.y1,(uint32_t)lv_area_get_width(&shown),(uint32_t)lv_area_get_height(&shown)},
		};
		aux_lv_accessibility_name(accessibility,&node,used?aux_lv_accessibility_keep(accessibility,text,used):NULL);
		accessibility->objects[accessibility->tree.count]=table;
		accessibility->rows[accessibility->tree.count]=(int32_t)index;
		accessibility->nodes[accessibility->tree.count++]=node;
	}
}

/* Every visible object under object, depth first: those that are controls or text become nodes. */
static void aux_lv_accessibility_walk(
	aux_lv_accessibility*accessibility,lv_obj_t*object,const lv_area_t*visible,
	bool inside_control,uint64_t parent_id,bool clip
){
	uint32_t count=lv_obj_get_child_count(object);
	for(uint32_t index=0;index<count;index++){
		lv_obj_t*child=lv_obj_get_child(object,(int32_t)index);
		gui_accessibility_node node;
		lv_area_t coords,shown;
		bool control=inside_control;
		uint64_t child_parent=parent_id;
		if(lv_obj_has_flag(child,LV_OBJ_FLAG_HIDDEN))continue;
		lv_obj_get_coords(child,&coords);
		if(clip){if(!lv_area_intersect(&shown,&coords,visible))continue;}
		else shown=coords;
		if(accessibility->tree.count<AUX_LV_ACCESSIBILITY_NODE_LIMIT&&
			aux_lv_accessibility_node(accessibility,child,inside_control,&node)){
			node.parent_id=parent_id;
			accessibility->objects[accessibility->tree.count]=child;
			accessibility->rows[accessibility->tree.count]=-1;
			accessibility->nodes[accessibility->tree.count++]=node;
			if(node.role!=GUI_ACCESSIBILITY_ROLE_LABEL&&
				node.role!=GUI_ACCESSIBILITY_ROLE_GROUP&&
				node.role!=GUI_ACCESSIBILITY_ROLE_LIST&&
				node.role!=GUI_ACCESSIBILITY_ROLE_DIALOG&&
				node.role!=GUI_ACCESSIBILITY_ROLE_MENU)control=true;
			child_parent=node.id;
			if(lv_obj_has_class(child,&lv_table_class))aux_lv_accessibility_table(accessibility,child,&shown);
		}
		/* What scrolls is seen only where its parent shows it. */
		aux_lv_accessibility_walk(
			accessibility,child,&shown,control,child_parent,
			clip&&!lv_obj_has_flag(child,LV_OBJ_FLAG_SCROLLABLE)
		);
	}
}

static uint64_t aux_lv_hash(uint64_t hash,const void*data,size_t length){
	const uint8_t*bytes=data;
	for(size_t index=0;index<length;index++){
		hash^=bytes[index];
		hash*=AUX_LV_ACCESSIBILITY_HASH_PRIME;
	}
	return hash;
}

static uint64_t aux_lv_accessibility_hash(const aux_lv_accessibility*accessibility){
	uint64_t hash=AUX_LV_ACCESSIBILITY_HASH_OFFSET;
	for(size_t index=0;index<accessibility->tree.count;index++){
		const gui_accessibility_node*node=&accessibility->nodes[index];
		hash=aux_lv_hash(hash,&node->id,sizeof(node->id));
		hash=aux_lv_hash(hash,&node->role,sizeof(node->role));
		hash=aux_lv_hash(hash,&node->state,sizeof(node->state));
		hash=aux_lv_hash(hash,&node->frame,sizeof(node->frame));
		hash=aux_lv_hash(hash,&node->value_now,sizeof(node->value_now));
		if(node->name)hash=aux_lv_hash(hash,node->name,node->name_length);
		hash=aux_lv_hash(hash,"",1);
		if(node->value)hash=aux_lv_hash(hash,node->value,node->value_length);
		hash=aux_lv_hash(hash,"",1);
	}
	return hash;
}

static void aux_lv_accessibility_read(
	aux_lv_accessibility*accessibility,lv_obj_t*screen
){
	lv_display_t*display;
	lv_area_t visible;
	uint64_t restore=accessibility->tree.restore_id;
	display=lv_obj_get_display(screen);
	lv_obj_get_coords(screen,&visible);
	accessibility->text_used=accessibility->tree_text=0;
	(void)gui_accessibility_tree_init(&accessibility->tree,accessibility->nodes,AUX_LV_ACCESSIBILITY_NODE_LIMIT);
	accessibility->tree.restore_id=restore;
	accessibility->tree.rtl=lv_obj_get_style_base_dir(screen,LV_PART_MAIN)==LV_BASE_DIR_RTL;
	accessibility->objects[0]=screen;
	accessibility->rows[0]=-1;
	accessibility->nodes[0]=(gui_accessibility_node){
		.id=AUX_LV_ACCESSIBILITY_ROOT,
		.role=GUI_ACCESSIBILITY_ROLE_WINDOW,
		.frame={visible.x1,visible.y1,(uint32_t)lv_area_get_width(&visible),(uint32_t)lv_area_get_height(&visible)},
		.name=accessibility->title[0]?accessibility->title:NULL,
		.name_length=strlen(accessibility->title),
	};
	accessibility->tree.count=1;
	aux_lv_accessibility_walk(
		accessibility,screen,&visible,false,AUX_LV_ACCESSIBILITY_ROOT,true
	);
	/* Dialogs and menus float on the top layer, over the screen. */
	if(display)aux_lv_accessibility_walk(
		accessibility,lv_display_get_layer_top(display),&visible,false,
		AUX_LV_ACCESSIBILITY_ROOT,true
	);
	for(size_t index=1;index<accessibility->tree.count;index++)
		if(accessibility->nodes[index].state&GUI_ACCESSIBILITY_STATE_FOCUSED)
			accessibility->tree.focused_id=accessibility->nodes[index].id;
}

int aux_lv_accessibility_sync(
	aux_lv_accessibility*accessibility,lv_obj_t*screen,gui_window_client*client,bool force
){
	uint64_t now,hash;
	bool throttled;
	if(!accessibility||!screen||!client){errno=EINVAL;return -1;}
	if(accessibility->unsupported||!client->created)return 0;
	if(client->caps_valid&&!(client->caps.features&WINDOW_FEATURE_ACCESSIBILITY)){
		accessibility->unsupported=true;
		return 0;
	}
	now=aux_lv_accessibility_now_ms();
	throttled = accessibility->published &&
		now - accessibility->last_ms < AUX_LV_ACCESSIBILITY_PERIOD_MS;
	if (!force && (!accessibility->dirty || throttled))
		return 0;
	accessibility->dirty=false,accessibility->last_ms=now;
	aux_lv_accessibility_read(accessibility,screen);
	hash=aux_lv_accessibility_hash(accessibility);
	hash=aux_lv_hash(hash,&accessibility->tree.focused_id,sizeof(accessibility->tree.focused_id));
	if(accessibility->published&&hash==accessibility->hash)return 0;
	if(gui_window_client_accessibility_set(client,&accessibility->tree,NULL)<0){
		if(errno==ENOTSUP)accessibility->unsupported=true;
		return -1;
	}
	accessibility->hash=hash,accessibility->published=true;
	return 1;
}

/* The object a node was read from, if it is still where it was, and the table row the node is. */
static lv_obj_t*aux_lv_accessibility_object(
	aux_lv_accessibility*accessibility,lv_obj_t*screen,uint64_t id,int32_t*row
){
	for(size_t index=1;index<accessibility->tree.count;index++){
		lv_obj_t*object=accessibility->objects[index];
		if(accessibility->nodes[index].id!=id)continue;
		if(row)*row=accessibility->rows[index];
		/* An object deleted since might have its memory reused: it has to be on the screen still. */
		for(lv_obj_t*ancestor=object;lv_obj_is_valid(object)&&ancestor;ancestor=lv_obj_get_parent(ancestor))
			if(ancestor==screen||ancestor==lv_display_get_layer_top(lv_obj_get_display(screen)))return object;
		return NULL;
	}
	return NULL;
}

static int aux_lv_accessibility_apply_focus(
	aux_lv_accessibility*accessibility,lv_obj_t*screen,lv_group_t*group,uint64_t id
){
	lv_obj_t*object;
	lv_group_t*owner;
	int32_t row=-1;
	if(!(object=aux_lv_accessibility_object(accessibility,screen,id,&row))){
		errno=ENOENT;
		return -1;
	}
	if(row>=0){
		lv_table_t*data=(lv_table_t*)object;
		data->row_act=(uint32_t)row,data->col_act=0;
	}
	owner=lv_obj_get_group(object);
	if(!owner)owner=group;
	if(owner){
		if(!lv_obj_get_group(object))lv_group_add_obj(owner,object);
		lv_group_focus_obj(object);
	}
	if(lv_obj_is_valid(object))lv_obj_scroll_to_view_recursive(object,LV_ANIM_OFF);
	accessibility->dirty=true;
	return 1;
}

int aux_lv_accessibility_move_direction(
	aux_lv_accessibility*accessibility,lv_obj_t*screen,lv_group_t*group,
	gui_accessibility_direction direction,bool wrap
){
	int moved;
	if(!accessibility||!screen||(unsigned)direction>=GUI_ACCESSIBILITY_DIRECTION_COUNT){
		errno=EINVAL;
		return -1;
	}
	aux_lv_accessibility_read(accessibility,screen);
	moved=gui_accessibility_move_focus_directional(
		&accessibility->tree,direction,wrap,NULL
	);
	if(moved>0&&aux_lv_accessibility_apply_focus(
		accessibility,screen,group,accessibility->tree.focused_id
	)<0)return -1;
	return moved;
}

int aux_lv_accessibility_move_sequence(
	aux_lv_accessibility*accessibility,lv_obj_t*screen,lv_group_t*group,
	bool forward,bool wrap
){
	int moved;
	if(!accessibility||!screen){errno=EINVAL;return -1;}
	aux_lv_accessibility_read(accessibility,screen);
	moved=gui_accessibility_move_focus(
		&accessibility->tree,forward?1:-1,wrap,NULL
	);
	if(moved>0&&aux_lv_accessibility_apply_focus(
		accessibility,screen,group,accessibility->tree.focused_id
	)<0)return -1;
	return moved;
}

int aux_lv_accessibility_scroll_focused(
	aux_lv_accessibility*accessibility,lv_obj_t*screen,int32_t dx,int32_t dy
){
	lv_obj_t*object;
	int32_t before;
	if(!accessibility||!screen){errno=EINVAL;return -1;}
	aux_lv_accessibility_read(accessibility,screen);
	if(!accessibility->tree.focused_id)return 0;
	object=aux_lv_accessibility_object(
		accessibility,screen,accessibility->tree.focused_id,NULL
	);
	for(;object;object=lv_obj_get_parent(object)){
		lv_dir_t direction;
		if(!lv_obj_has_flag(object,LV_OBJ_FLAG_SCROLLABLE))continue;
		direction=lv_obj_get_scroll_dir(object);
		if(dy&&(direction&LV_DIR_VER)){
			before=lv_obj_get_scroll_y(object);
			lv_obj_scroll_by_bounded(object,0,dy,LV_ANIM_OFF);
			if(lv_obj_get_scroll_y(object)!=before)return 1;
		}
		if(dx&&(direction&LV_DIR_HOR)){
			before=lv_obj_get_scroll_x(object);
			lv_obj_scroll_by_bounded(object,dx,0,LV_ANIM_OFF);
			if(lv_obj_get_scroll_x(object)!=before)return 1;
		}
	}
	return 0;
}

/* A row chosen as a tap chooses it: the table says its value changed with the row selected. */
static int aux_lv_accessibility_table_row(lv_obj_t*table,int32_t row,uint32_t action){
	lv_table_t*data=(lv_table_t*)table;
	if(row<0||(uint32_t)row>=data->row_cnt){errno=ENOENT;return -1;}
	if(action==WINDOW_ACCESSIBILITY_ACTION_FOCUS)return 1;
	if(action!=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){errno=ENOTSUP;return -1;}
	data->row_act=(uint32_t)row,data->col_act=0;
	lv_obj_send_event(table,LV_EVENT_VALUE_CHANGED,NULL);
	return 1;
}

static void aux_lv_accessibility_toggle(lv_obj_t*object){
	if(lv_obj_has_state(object,LV_STATE_CHECKED))lv_obj_remove_state(object,LV_STATE_CHECKED);
	else lv_obj_add_state(object,LV_STATE_CHECKED);
	lv_obj_send_event(object,LV_EVENT_VALUE_CHANGED,NULL);
}

int aux_lv_accessibility_perform(
	aux_lv_accessibility*accessibility,lv_obj_t*screen,const struct window_event*event
){
	lv_obj_t*object;
	int32_t value,row=-1;
	if(!accessibility||!screen||!event){errno=EINVAL;return -1;}
	if(event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION)return 0;
	if(!(object=aux_lv_accessibility_object(accessibility,screen,event->accessibility.node_id,&row)))return 0;
	if(lv_obj_has_state(object,LV_STATE_DISABLED)){errno=EACCES;return -1;}
	if(row>=0){
		accessibility->dirty=true;
		return aux_lv_accessibility_table_row(object,row,event->accessibility.action);
	}
	switch(event->accessibility.action){
	case WINDOW_ACCESSIBILITY_ACTION_FOCUS:
		if(lv_obj_get_group(object))lv_group_focus_obj(object);
		else lv_obj_scroll_to_view_recursive(object,LV_ANIM_OFF);
		break;
	case WINDOW_ACCESSIBILITY_ACTION_TOGGLE:
		aux_lv_accessibility_toggle(object);
		break;
	case WINDOW_ACCESSIBILITY_ACTION_ACTIVATE:
		/* What a tap does: a check box or switch flips, and the click goes to whoever listens. */
		if(lv_obj_has_class(object,&lv_checkbox_class)||lv_obj_has_class(object,&lv_switch_class)||
			lv_obj_has_flag(object,LV_OBJ_FLAG_CHECKABLE))aux_lv_accessibility_toggle(object);
		if(lv_obj_has_class(object,&lv_textarea_class)&&lv_obj_get_group(object))lv_group_focus_obj(object);
		/* A short tap: some listen for the short click, most for the click after it. */
		lv_obj_send_event(object,LV_EVENT_SHORT_CLICKED,NULL);
		if(lv_obj_is_valid(object))lv_obj_send_event(object,LV_EVENT_CLICKED,NULL);
		break;
	case WINDOW_ACCESSIBILITY_ACTION_INCREMENT:
	case WINDOW_ACCESSIBILITY_ACTION_DECREMENT:
	case WINDOW_ACCESSIBILITY_ACTION_SET_VALUE:
		if(!lv_obj_has_class(object,&lv_slider_class)){errno=ENOTSUP;return -1;}
		value=lv_slider_get_value(object);
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_INCREMENT)value++;
		else if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_DECREMENT)value--;
		else value=(int32_t)event->accessibility.value;
		lv_slider_set_value(object,value,LV_ANIM_OFF);
		lv_obj_send_event(object,LV_EVENT_VALUE_CHANGED,NULL);
		break;
	default:errno=ENOTSUP;return -1;
	}
	accessibility->dirty=true;
	return 1;
}
