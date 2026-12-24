/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"lvgl-accessibility.h"
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<misc/lv_area_private.h>
#include<misc/lv_event_private.h>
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
#define AUX_LV_ACCESSIBILITY_LABEL_MAX 255U
#define AUX_LV_ACCESSIBILITY_IDENTITY_LIMIT 1024U
#define AUX_LV_ACCESSIBILITY_TABLE_LIMIT 64U
#define AUX_LV_ACCESSIBILITY_DEPTH_LIMIT 64U
#define AUX_LV_ACCESSIBILITY_WORK_LIMIT 4096U
#define AUX_LV_ACCESSIBILITY_TABLE_ROW_LIMIT 4096U
#define AUX_LV_ACCESSIBILITY_PASSWORD_MASK "*"
#define AUX_LV_ACCESSIBILITY_ROW_ID_BASE UINT64_C(0x4000000000000000)

typedef struct aux_lv_accessible_metadata aux_lv_accessible_metadata;
typedef struct aux_lv_accessibility_identity aux_lv_accessibility_identity;
typedef struct aux_lv_accessibility_table_identity aux_lv_accessibility_table_identity;

struct aux_lv_accessible_metadata{
	char*name;
	gui_accessibility_role role;
	bool role_set;
};

struct aux_lv_accessibility_identity{
	lv_obj_t*object;
	uint64_t id;
};

struct aux_lv_accessibility_table_identity{
	lv_obj_t*object;
	uint64_t id;
	uint64_t signature;
	uint64_t generation;
	uint64_t row_base;
	uint32_t row_count;
};

typedef struct {
	uint64_t key;
	uint64_t ticket;
} aux_lv_recycler_identity;

struct aux_lv_accessibility{
	struct aux_lv_accessibility*next;
	char title[WINDOW_TITLE_MAX];
	gui_accessibility_node nodes[AUX_LV_ACCESSIBILITY_NODE_LIMIT];
	/* The objects the nodes were read from, by node, to act on them, and the table row a node is, or -1. */
	lv_obj_t*objects[AUX_LV_ACCESSIBILITY_NODE_LIMIT];
	int32_t rows[AUX_LV_ACCESSIBILITY_NODE_LIMIT];
	uint64_t row_generations[AUX_LV_ACCESSIBILITY_NODE_LIMIT];
	uint64_t row_signatures[AUX_LV_ACCESSIBILITY_NODE_LIMIT];
	aux_lv_accessibility_identity identities[AUX_LV_ACCESSIBILITY_IDENTITY_LIMIT];
	size_t identity_count;
	uint64_t next_id;
	uint64_t next_row_id;
	aux_lv_accessibility_table_identity tables[AUX_LV_ACCESSIBILITY_TABLE_LIMIT];
	size_t table_count;
	gui_accessibility_tree tree;
	gui_accessibility_node saved_nodes[AUX_LV_ACCESSIBILITY_NODE_LIMIT];
	lv_obj_t*saved_objects[AUX_LV_ACCESSIBILITY_NODE_LIMIT];
	int32_t saved_rows[AUX_LV_ACCESSIBILITY_NODE_LIMIT];
	uint64_t saved_row_generations[AUX_LV_ACCESSIBILITY_NODE_LIMIT];
	uint64_t saved_row_signatures[AUX_LV_ACCESSIBILITY_NODE_LIMIT];
	gui_accessibility_tree saved_tree;
	/* Names and values that are not an object's own text, as this read made them. */
	char text[AUX_LV_ACCESSIBILITY_TEXT_LIMIT];
	char saved_text[AUX_LV_ACCESSIBILITY_TEXT_LIMIT];
	size_t text_used;
	size_t saved_text_used;
	/* What the nodes of this read tell in all. */
	size_t tree_text;
	size_t saved_tree_text;
	uint64_t hash;
	uint64_t saved_hash;
	uint64_t published_generation;
	aux_lv_recycler_identity recycler[AUX_LV_ACCESSIBILITY_NODE_LIMIT];
	aux_lv_recycler_identity published_recycler[AUX_LV_ACCESSIBILITY_NODE_LIMIT];
	uint64_t last_ms;
	size_t work_remaining;
	bool label_collection_failed;
	bool tree_matches_published;
	bool published;
	/* A frame went out since the tree was last read: actions wait for the next read. */
	bool stale;
	bool dirty;
	bool focus_available;
	/* The output has no accessibility: nothing is published, and nothing asked again. */
	bool unsupported;
};

static aux_lv_accessibility*aux_lv_accessibilities;
static uint64_t aux_lv_hash(uint64_t hash,const void*data,size_t length);
static void aux_lv_accessibility_identity_delete(lv_event_t*event);
static bool aux_lv_accessibility_has_activate(lv_obj_t*object);
static bool aux_lv_accessibility_has_input(lv_obj_t*object);
static bool aux_lv_accessibility_has_activate_handler(lv_obj_t*object);
static size_t aux_lv_accessibility_utf8_prefix(
	const char*text,size_t length,size_t limit
);
static bool aux_lv_accessibility_work(aux_lv_accessibility*accessibility,size_t amount);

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
	if(title){
		size_t length=strnlen(title,sizeof(accessibility->title));
		size_t kept=aux_lv_accessibility_utf8_prefix(
			title,length,sizeof(accessibility->title)-1U
		);
		memcpy(accessibility->title,title,kept);
		accessibility->title[kept]=0;
	}
	accessibility->next_id=2;
	accessibility->next_row_id=AUX_LV_ACCESSIBILITY_ROW_ID_BASE;
	accessibility->focus_available=true;
	accessibility->dirty=true;
	accessibility->next=aux_lv_accessibilities;
	aux_lv_accessibilities=accessibility;
	return accessibility;
}

void aux_lv_accessibility_set_focus_available(
	aux_lv_accessibility*accessibility,bool available
){
	if(!accessibility)return;
	if(accessibility->focus_available==available)return;
	accessibility->focus_available=available;
	accessibility->dirty=true;
}

void aux_lv_accessibility_destroy(aux_lv_accessibility*accessibility){
	aux_lv_accessibility**at;
	if(!accessibility)return;
	for(at=&aux_lv_accessibilities;*at;at=&(*at)->next)
		if(*at==accessibility){*at=accessibility->next;break;}
	for(size_t index=0;index<accessibility->identity_count;index++){
		aux_lv_accessibility_identity*identity=&accessibility->identities[index];
		lv_obj_t*object=identity->object;
		if(!object)continue;
		for(uint32_t at=0;at<lv_obj_get_event_count(object);at++){
			lv_event_dsc_t*dsc=lv_obj_get_event_dsc(object,at);
			if(dsc&&lv_event_dsc_get_cb(dsc)==aux_lv_accessibility_identity_delete&&
				lv_event_dsc_get_user_data(dsc)==identity){
				(void)lv_obj_remove_event(object,at);
				break;
			}
		}
		identity->object=NULL;
	}
	free(accessibility);
}

void aux_lv_accessibility_invalidate(aux_lv_accessibility*accessibility){
	if(accessibility){
		accessibility->dirty=true;
		accessibility->stale=true;
	}
}

bool aux_lv_accessibility_pending(const aux_lv_accessibility*accessibility){
	return accessibility&&accessibility->dirty&&!accessibility->unsupported;
}

bool aux_lv_accessibility_stale(const aux_lv_accessibility*accessibility){
	return accessibility&&accessibility->stale;
}

static bool aux_lv_accessibility_utf8(const char*text,size_t length){
	size_t offset=0;
	if(length&&!text)return false;
	while(offset<length){
		uint8_t first=(uint8_t)text[offset++];
		if(first<0x80){if(!first)return false;continue;}
		if(first>=0xc2&&first<=0xdf){
			if(offset>=length||(text[offset]&0xc0)!=0x80)return false;
			offset++;
			continue;
		}
		if(first>=0xe0&&first<=0xef){
			uint8_t second;
			if(length-offset<2)return false;
			second=(uint8_t)text[offset++];
			if((second&0xc0)!=0x80||(first==0xe0&&second<0xa0)||
				(first==0xed&&second>=0xa0)||(text[offset]&0xc0)!=0x80)return false;
			offset++;
			continue;
		}
		if(first>=0xf0&&first<=0xf4){
			uint8_t second;
			if(length-offset<3)return false;
			second=(uint8_t)text[offset++];
			if((second&0xc0)!=0x80||(first==0xf0&&second<0x90)||
				(first==0xf4&&second>=0x90)||(text[offset]&0xc0)!=0x80||
				(text[offset+1]&0xc0)!=0x80)return false;
			offset+=2;
			continue;
		}
		return false;
	}
	return true;
}

static size_t aux_lv_accessibility_utf8_prefix(
	const char*text,size_t length,size_t limit
){
	size_t offset=0;
	while(offset<length&&offset<limit){
		const uint8_t*bytes=(const uint8_t*)text+offset;
		size_t remaining=length-offset,width=1;
		if(bytes[0]<0x80)width=1;
		else if(bytes[0]>=0xc2&&bytes[0]<=0xdf)width=2;
		else if(bytes[0]>=0xe0&&bytes[0]<=0xef)width=3;
		else if(bytes[0]>=0xf0&&bytes[0]<=0xf4)width=4;
		else break;
		if(width>remaining||width>limit-offset||
			!aux_lv_accessibility_utf8((const char*)bytes,width))break;
		offset+=width;
	}
	return offset;
}

static bool aux_lv_accessibility_password_count(
	aux_lv_accessibility*accessibility,const char*text,size_t*count
){
	size_t offset=0,characters=0;
	if(!text){*count=0;return true;}
	while(text[offset]){
		uint8_t first=(uint8_t)text[offset];
		size_t width;
		if(first<0x80)width=1;
		else if(first>=0xc2&&first<=0xdf)width=2;
		else if(first>=0xe0&&first<=0xef)width=3;
		else if(first>=0xf0&&first<=0xf4)width=4;
		else return false;
		if(!aux_lv_accessibility_utf8(text+offset,width)||
			!aux_lv_accessibility_work(accessibility,1))return false;
		offset+=width;
		characters++;
	}
	*count=characters;
	return true;
}

static bool aux_lv_accessibility_work(aux_lv_accessibility*accessibility,size_t amount){
	if(amount>accessibility->work_remaining)return false;
	accessibility->work_remaining-=amount;
	return true;
}

/* An object's semantic metadata rides on the handler that frees it with the object. */
static void aux_lv_accessible_metadata_free(lv_event_t*event){
	aux_lv_accessible_metadata*metadata=lv_event_get_user_data(event);
	if(metadata){free(metadata->name);free(metadata);}
}

static lv_event_dsc_t*aux_lv_accessible_metadata_dsc(lv_obj_t*object,uint32_t*index){
	uint32_t count=lv_obj_get_event_count(object);
	for(uint32_t at=0;at<count;at++){
		lv_event_dsc_t*dsc=lv_obj_get_event_dsc(object,at);
		if(dsc&&lv_event_dsc_get_cb(dsc)==aux_lv_accessible_metadata_free){
			if(index)*index=at;
			return dsc;
		}
	}
	return NULL;
}

static aux_lv_accessible_metadata*aux_lv_accessible_metadata_get(lv_obj_t*object){
	lv_event_dsc_t*dsc=aux_lv_accessible_metadata_dsc(object,NULL);
	return dsc?lv_event_dsc_get_user_data(dsc):NULL;
}

static void aux_lv_accessibility_mark_object(void*object){
	for(aux_lv_accessibility*accessibility=aux_lv_accessibilities;accessibility;accessibility=accessibility->next)
		for(size_t index=0;index<accessibility->identity_count;index++)
			if(accessibility->identities[index].object==object){accessibility->dirty=true;break;}
}

int aux_lv_set_accessible_name(void*object,const char*name){
	lv_event_dsc_t*dsc;
	aux_lv_accessible_metadata*old,*metadata=NULL;
	uint32_t index;
	size_t length;
	if(!object){errno=EINVAL;return -1;}
	length=name?strlen(name):0;
	if(name&&!length){errno=EINVAL;return -1;}
	if(length>AUX_LV_ACCESSIBILITY_LABEL_MAX){errno=E2BIG;return -1;}
	if(name&&!aux_lv_accessibility_utf8(name,length)){errno=EILSEQ;return -1;}
	old=aux_lv_accessible_metadata_get(object);
	if(name){
		metadata=calloc(1,sizeof(*metadata));
		if(!metadata||(metadata->name=strdup(name))==NULL){free(metadata);return -1;}
		if(old){metadata->role=old->role;metadata->role_set=old->role_set;}
	}
	else if(old&&old->role_set){
		metadata=calloc(1,sizeof(*metadata));
		if(!metadata)return -1;
		metadata->role=old->role,metadata->role_set=true;
	}
	if((dsc=aux_lv_accessible_metadata_dsc(object,&index))){
		if(metadata&&!lv_obj_add_event_cb(object,aux_lv_accessible_metadata_free,LV_EVENT_DELETE,metadata)){
			free(metadata->name),free(metadata);
			return -1;
		}
		if(!metadata)metadata=NULL;
		free(old?old->name:NULL),free(old);
		(void)lv_obj_remove_event(object,index);
	}
	if(!dsc&&metadata&&!lv_obj_add_event_cb(object,aux_lv_accessible_metadata_free,LV_EVENT_DELETE,metadata)){
		free(metadata->name),free(metadata);
		return -1;
	}
	aux_lv_accessibility_mark_object(object);
	return 0;
}

const char *aux_lv_get_accessible_name(void *object)
{
	aux_lv_accessible_metadata *metadata;

	if (!object)
		return NULL;
	metadata = aux_lv_accessible_metadata_get(object);
	return metadata ? metadata->name : NULL;
}

static bool aux_lv_role_compatible(lv_obj_t*object,gui_accessibility_role native,gui_accessibility_role role){
	if(role==native)return true;
	if((native==GUI_ACCESSIBILITY_ROLE_GROUP||native==GUI_ACCESSIBILITY_ROLE_LIST)&&
		(role==GUI_ACCESSIBILITY_ROLE_GROUP||role==GUI_ACCESSIBILITY_ROLE_LIST))return true;
	if(native==GUI_ACCESSIBILITY_ROLE_GROUP&&
		(role==GUI_ACCESSIBILITY_ROLE_DIALOG||role==GUI_ACCESSIBILITY_ROLE_MENU||
			role==GUI_ACCESSIBILITY_ROLE_TERMINAL))return true;
	if((native==GUI_ACCESSIBILITY_ROLE_BUTTON||native==GUI_ACCESSIBILITY_ROLE_LIST_ITEM)&&
		(role==GUI_ACCESSIBILITY_ROLE_MENU_ITEM||role==GUI_ACCESSIBILITY_ROLE_LIST_ITEM))
		return aux_lv_accessibility_has_activate_handler(object);
	return false;
}

static bool aux_lv_accessibility_internal_event(lv_event_dsc_t*dsc){
	if(!dsc)return false;
	lv_event_cb_t callback=lv_event_dsc_get_cb(dsc);
	return callback==aux_lv_accessible_metadata_free||callback==aux_lv_accessibility_identity_delete;
}

static bool aux_lv_accessibility_event_matches(
	lv_event_dsc_t*dsc,lv_event_code_t code
){
	return dsc&&(dsc->filter==LV_EVENT_ALL||dsc->filter==(uint32_t)code);
}

static bool aux_lv_accessibility_has_activate(lv_obj_t*object){
	uint32_t count=lv_obj_get_event_count(object);
	for(uint32_t index=0;index<count;index++){
		lv_event_dsc_t*dsc=lv_obj_get_event_dsc(object,index);
		if(aux_lv_accessibility_internal_event(dsc))continue;
		if(aux_lv_accessibility_event_matches(dsc,LV_EVENT_CLICKED)||
			aux_lv_accessibility_event_matches(dsc,LV_EVENT_SHORT_CLICKED))return true;
	}
	return lv_obj_has_class(object,&lv_button_class)||
		lv_obj_has_class(object,&lv_imagebutton_class)||
		lv_obj_has_class(object,&lv_dropdown_class)||
		lv_obj_has_class(object,&lv_list_button_class)||
		lv_obj_has_class(object,&lv_msgbox_footer_button_class)||
		lv_obj_has_class(object,&lv_msgbox_header_button_class);
}

static bool aux_lv_accessibility_has_activate_handler(lv_obj_t*object){
	uint32_t count=lv_obj_get_event_count(object);
	for(uint32_t index=0;index<count;index++){
		lv_event_dsc_t*dsc=lv_obj_get_event_dsc(object,index);
		if(!aux_lv_accessibility_internal_event(dsc)&&
			(aux_lv_accessibility_event_matches(dsc,LV_EVENT_CLICKED)||
				aux_lv_accessibility_event_matches(dsc,LV_EVENT_SHORT_CLICKED)))return true;
	}
	return false;
}

static bool aux_lv_accessibility_has_input(lv_obj_t*object){
	return lv_obj_has_flag(object,LV_OBJ_FLAG_CLICK_FOCUSABLE)||
		(lv_obj_get_class(object)==&lv_obj_class&&lv_obj_get_child_count(object)==0&&
			lv_obj_has_flag(object,LV_OBJ_FLAG_CLICKABLE))||
		aux_lv_accessibility_has_activate(object);
}

int aux_lv_set_accessible_role(void*object,gui_accessibility_role role){
	lv_obj_t*lv_object=object;
	gui_accessibility_role native;
	aux_lv_accessible_metadata*old,*metadata;
	lv_event_dsc_t*dsc;
	uint32_t index;
	if(!lv_object||(unsigned)role>GUI_ACCESSIBILITY_ROLE_COUNT){errno=EINVAL;return -1;}
	if(role!=GUI_ACCESSIBILITY_ROLE_COUNT){
		if(!aux_lv_accessibility_describe(lv_object,&native,NULL)){
			/* A container is given its role before its children, which make it a node. */
			bool container=lv_obj_get_class(lv_object)==&lv_obj_class&&
				aux_lv_role_compatible(lv_object,GUI_ACCESSIBILITY_ROLE_GROUP,role);
			if(!container&&(role!=GUI_ACCESSIBILITY_ROLE_IMAGE||aux_lv_accessibility_has_input(lv_object))){
				errno=EINVAL;
				return -1;
			}
		}else if(!aux_lv_role_compatible(lv_object,native,role)){errno=EINVAL;return -1;}
	}
	old=aux_lv_accessible_metadata_get(lv_object);
	if(role==GUI_ACCESSIBILITY_ROLE_COUNT&&(!old||!old->name)){
		if(!old)return 0;
		dsc=aux_lv_accessible_metadata_dsc(lv_object,&index);
		free(old->name),free(old);
		if(dsc)(void)lv_obj_remove_event(lv_object,index);
		aux_lv_accessibility_mark_object(lv_object);
		return 0;
	}
	metadata=calloc(1,sizeof(*metadata));
	if(!metadata)return -1;
	metadata->role=role,metadata->role_set=role!=GUI_ACCESSIBILITY_ROLE_COUNT;
	if(old&&old->name&&(metadata->name=strdup(old->name))==NULL){free(metadata);return -1;}
	dsc=aux_lv_accessible_metadata_dsc(lv_object,&index);
	if(dsc){
		if(!lv_obj_add_event_cb(lv_object,aux_lv_accessible_metadata_free,LV_EVENT_DELETE,metadata)){
			free(metadata->name),free(metadata);
			return -1;
		}
		free(old->name),free(old);
		(void)lv_obj_remove_event(lv_object,index);
	}else if(!lv_obj_add_event_cb(lv_object,aux_lv_accessible_metadata_free,LV_EVENT_DELETE,metadata)){
		free(metadata->name),free(metadata);
		return -1;
	}
	aux_lv_accessibility_mark_object(lv_object);
	return 0;
}

int aux_lv_clear_accessible_role(void*object){
	return aux_lv_set_accessible_role(object,GUI_ACCESSIBILITY_ROLE_COUNT);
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

static void aux_lv_accessibility_identity_delete(lv_event_t*event){
	aux_lv_accessibility_identity*identity=lv_event_get_user_data(event);
	if(identity)identity->object=NULL;
}

static uint64_t aux_lv_accessibility_identity_id(
	aux_lv_accessibility*accessibility,lv_obj_t*object
){
	aux_lv_accessibility_identity*identity=NULL;
	if(!object)return 0;
	for(size_t index=0;index<accessibility->identity_count;index++)
		if(accessibility->identities[index].object==object)return accessibility->identities[index].id;
	for(size_t index=0;index<accessibility->identity_count;index++)
		if(!accessibility->identities[index].object){identity=&accessibility->identities[index];break;}
	if(!identity){
		if(accessibility->identity_count>=AUX_LV_ACCESSIBILITY_IDENTITY_LIMIT||
			accessibility->next_id>=AUX_LV_ACCESSIBILITY_ROW_ID_BASE)return 0;
		identity=&accessibility->identities[accessibility->identity_count++];
	}
	if(accessibility->next_id>=AUX_LV_ACCESSIBILITY_ROW_ID_BASE)return 0;
	identity->object=object,identity->id=accessibility->next_id++;
	if(!lv_obj_add_event_cb(object,aux_lv_accessibility_identity_delete,LV_EVENT_DELETE,identity)){
		identity->object=NULL;
		if(identity==&accessibility->identities[accessibility->identity_count-1])accessibility->identity_count--;
		return 0;
	}
	return identity->id;
}

static bool aux_lv_accessibility_table_signature(
	aux_lv_accessibility*accessibility,lv_obj_t*object,uint64_t*signature
){
	const lv_table_t*table=(const lv_table_t*)object;
	uint64_t hash=AUX_LV_ACCESSIBILITY_HASH_OFFSET;
	if(table->row_cnt>AUX_LV_ACCESSIBILITY_TABLE_ROW_LIMIT||
		!aux_lv_accessibility_work(accessibility,1))return false;
	hash=aux_lv_hash(hash,&table->row_cnt,sizeof(table->row_cnt));
	hash=aux_lv_hash(hash,&table->col_cnt,sizeof(table->col_cnt));
	for(uint32_t row=0;row<table->row_cnt;row++)for(uint32_t column=0;column<table->col_cnt;column++){
		if(!aux_lv_accessibility_work(accessibility,1))return false;
		const char*text=lv_table_get_cell_value(object,row,column);
		size_t length=text?strnlen(text,AUX_LV_ACCESSIBILITY_VALUE_LIMIT+1U):0;
		if(length>AUX_LV_ACCESSIBILITY_VALUE_LIMIT||
			(text&&!aux_lv_accessibility_utf8(text,length)))return false;
		hash=aux_lv_hash(hash,&row,sizeof(row));
		hash=aux_lv_hash(hash,&column,sizeof(column));
		hash=aux_lv_hash(hash,&length,sizeof(length));
		if(text)for(size_t index=0;index<length;index++){
			hash^=(uint8_t)text[index];
			hash*=AUX_LV_ACCESSIBILITY_HASH_PRIME;
		}
	}
	if(signature)*signature=hash;
	return true;
}

static bool aux_lv_accessibility_table_rows(
	aux_lv_accessibility*accessibility,
	aux_lv_accessibility_table_identity*entry,uint32_t row_count
){
	uint64_t last;
	if(!row_count){entry->row_base=0;entry->row_count=0;return true;}
	if(accessibility->next_row_id<AUX_LV_ACCESSIBILITY_ROW_ID_BASE||
		accessibility->next_row_id>INT64_MAX-(uint64_t)row_count)return false;
	last=accessibility->next_row_id+(uint64_t)row_count-1U;
	if(last>INT64_MAX)return false;
	entry->row_base=accessibility->next_row_id;
	entry->row_count=row_count;
	accessibility->next_row_id=last+1U;
	return true;
}

static uint64_t aux_lv_accessibility_table_generation(
	aux_lv_accessibility*accessibility,lv_obj_t*object,uint64_t*table_id
){
	uint64_t signature=0;
	aux_lv_accessibility_table_identity*entry=NULL;
	uint64_t id;
	uint32_t row_count=((lv_table_t*)object)->row_cnt;
	if(!aux_lv_accessibility_table_signature(accessibility,object,&signature))return 0;
	/* Find a slot before allocating an object identity.  A full table history
	 * must not consume identities for rows that cannot be published. */
	for(size_t index=0;index<accessibility->table_count;index++)
		if(accessibility->tables[index].object==object){entry=&accessibility->tables[index];break;}
	/* A deleted table may leave its address in the bounded history. */
	if(!entry)for(size_t index=0;index<accessibility->table_count;index++)
		if(accessibility->tables[index].object==NULL){entry=&accessibility->tables[index];break;}
	if(!entry)for(size_t index=0;index<accessibility->table_count;index++){
		bool live=false;
		for(size_t identity=0;identity<accessibility->identity_count;identity++)
			if(accessibility->identities[identity].object==accessibility->tables[index].object&&
				accessibility->identities[identity].id==accessibility->tables[index].id){
				live=true;
				break;
			}
		if(!live){entry=&accessibility->tables[index];break;}
	}
	if(!entry&&accessibility->table_count>=AUX_LV_ACCESSIBILITY_TABLE_LIMIT)return 0;
	if(!entry&&row_count&&
		accessibility->next_row_id>INT64_MAX-(uint64_t)row_count)return 0;
	if(!(id=aux_lv_accessibility_identity_id(accessibility,object)))return 0;
	if(!entry){
		entry=&accessibility->tables[accessibility->table_count++];
		*entry=(aux_lv_accessibility_table_identity){
			.object=object,.id=id,.signature=signature,.generation=1
		};
		if(!aux_lv_accessibility_table_rows(accessibility,entry,row_count)){
			entry->object=NULL;
			return 0;
		}
	}else if(entry->id!=id){
		*entry=(aux_lv_accessibility_table_identity){
			.object=object,.id=id,.signature=signature,.generation=1
		};
		if(!aux_lv_accessibility_table_rows(accessibility,entry,row_count)){
			entry->object=NULL;
			return 0;
		}
	}else if(entry->signature!=signature){
		if(entry->generation==UINT64_MAX||
			!aux_lv_accessibility_table_rows(accessibility,entry,row_count))return 0;
		entry->signature=signature;
		entry->generation++;
	}
	if(table_id)*table_id=entry->id;
	return entry->generation;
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
static bool aux_lv_accessibility_name_child_control(lv_obj_t*object){
	gui_accessibility_role role;
	if(!aux_lv_accessibility_describe(object,&role,NULL))return aux_lv_accessibility_has_input(object);
	return role!=GUI_ACCESSIBILITY_ROLE_LABEL&&role!=GUI_ACCESSIBILITY_ROLE_GROUP&&
		role!=GUI_ACCESSIBILITY_ROLE_LIST&&role!=GUI_ACCESSIBILITY_ROLE_DIALOG&&
		role!=GUI_ACCESSIBILITY_ROLE_MENU;
}

static bool aux_lv_collect_label_text(
	aux_lv_accessibility*accessibility,lv_obj_t*object,char*buffer,size_t capacity,
	size_t*used,const char**icon,size_t depth
){
	uint32_t count=lv_obj_get_child_count(object);
	if(depth>=AUX_LV_ACCESSIBILITY_DEPTH_LIMIT||!aux_lv_accessibility_work(accessibility,1)){
		accessibility->label_collection_failed=true;
		return false;
	}
	if(lv_obj_has_flag(object,LV_OBJ_FLAG_HIDDEN))return true;
	if(lv_obj_has_class(object,&lv_label_class)&&!lv_obj_has_flag(object,LV_OBJ_FLAG_HIDDEN)){
		const char*text=lv_label_get_text(object);
		size_t skip,length;
		if(text&&(skip=aux_lv_symbol_length(text))){
			if(!*icon)*icon=aux_lv_symbol_name(text);
			text+=skip;
			while(*text==' ')text++;
		}
		length=text?strnlen(text,AUX_LV_ACCESSIBILITY_VALUE_LIMIT+1U):0;
		if(length>AUX_LV_ACCESSIBILITY_VALUE_LIMIT){
			accessibility->label_collection_failed=true;
			return false;
		}
		if(length&&*used+length+2<capacity){
			if(*used)buffer[(*used)++]=' ';
			memcpy(buffer+*used,text,length);
			*used+=length;
			buffer[*used]=0;
		}
	}
	for(uint32_t index=0;index<count;index++){
		lv_obj_t*child=lv_obj_get_child(object,(int32_t)index);
		if(aux_lv_accessibility_name_child_control(child)){
			if(!aux_lv_accessibility_work(accessibility,1)){
				accessibility->label_collection_failed=true;
				return false;
			}
			continue;
		}
		if(!aux_lv_collect_label_text(accessibility,child,buffer,capacity,used,icon,depth+1))return false;
	}
	return true;
}

static const char*aux_lv_control_name(aux_lv_accessibility*accessibility,lv_obj_t*object){
	char buffer[256]={0};
	const char*icon=NULL;
	char*kept;
	size_t used=0;
	accessibility->label_collection_failed=false;
	if(!aux_lv_collect_label_text(accessibility,object,buffer,sizeof(buffer),&used,&icon,0))return NULL;
	if(used){
		if(!(kept=aux_lv_accessibility_keep(accessibility,buffer,used)))
			accessibility->label_collection_failed=true;
		return kept;
	}
	return icon;
}

/* A plain container a click handler made a control of, such as a card or a list row. */
static bool aux_lv_is_clickable_container(lv_obj_t*object){
	uint32_t count=lv_obj_get_event_count(object);
	for(uint32_t index=0;index<count;index++)
		if(!aux_lv_accessibility_internal_event(lv_obj_get_event_dsc(object,index)))
			return lv_obj_get_class(object)==&lv_obj_class&&lv_obj_has_flag(object,LV_OBJ_FLAG_CLICKABLE)&&
				lv_obj_get_child_count(object)>0;
	return false;
}

/* A keyboard that types into a field of its window and can take the focus. */
static bool aux_lv_is_field_keyboard(lv_obj_t*object){
	return lv_obj_has_class(object,&lv_keyboard_class)&&lv_keyboard_get_textarea(object)&&lv_obj_get_group(object);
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
	else if(aux_lv_is_field_keyboard(object))*role=GUI_ACCESSIBILITY_ROLE_GROUP;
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
	char*kept;
	size_t used=0;
	if(!row)return NULL;
	accessibility->label_collection_failed=false;
	for(uint32_t index=0;index<lv_obj_get_child_count(row);index++){
		lv_obj_t*child=lv_obj_get_child(row,(int32_t)index);
		if(child!=object&&
			!aux_lv_collect_label_text(accessibility,child,buffer,sizeof(buffer),&used,&icon,0))return NULL;
	}
	if(!used)return NULL;
	if(!(kept=aux_lv_accessibility_keep(accessibility,buffer,used)))
		accessibility->label_collection_failed=true;
	return kept;
}

static uint32_t aux_lv_object_state(lv_obj_t*object){
	uint32_t state=0;
	if(lv_obj_has_state(object,LV_STATE_DISABLED))state|=GUI_ACCESSIBILITY_STATE_DISABLED;
	if(lv_obj_has_state(object,LV_STATE_FOCUSED))state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
	if(lv_obj_has_state(object,LV_STATE_CHECKED))state|=GUI_ACCESSIBILITY_STATE_CHECKED;
	return state;
}

/* Names a node within the tree budget, or rejects the node if it cannot fit. */
static bool aux_lv_accessibility_name(
	aux_lv_accessibility*accessibility,gui_accessibility_node*node,const char*name
){
	size_t name_length=name?aux_lv_accessibility_utf8_prefix(
		name,strnlen(name,AUX_LV_ACCESSIBILITY_VALUE_LIMIT+1U),AUX_LV_ACCESSIBILITY_VALUE_LIMIT
	):0;
	size_t value_length=node->value?aux_lv_accessibility_utf8_prefix(
		node->value,strnlen(node->value,AUX_LV_ACCESSIBILITY_VALUE_LIMIT+1U),
		AUX_LV_ACCESSIBILITY_VALUE_LIMIT
	):0;
	if(node->actions&&!name_length)return false;
	if(name_length)node->name=name,node->name_length=name_length;
	if (node->value)
		node->value_length = value_length;
	if(name_length+value_length>AUX_LV_ACCESSIBILITY_TREE_TEXT_LIMIT-accessibility->tree_text)return false;
	accessibility->tree_text+=name_length+value_length;
	return true;
}

/* Fills the node an object becomes; false for one that is not a control or text. */
static bool aux_lv_accessibility_node(
	aux_lv_accessibility*accessibility,lv_obj_t*object,bool inside_control,
	gui_accessibility_node*node,bool*drop
){
	gui_accessibility_role role,native_role;
	aux_lv_accessible_metadata*metadata=aux_lv_accessible_metadata_get(object);
	const char*name=NULL;
	lv_area_t coords;
	size_t saved_text_used=accessibility->text_used;
	size_t saved_tree_text=accessibility->tree_text;
	if(drop)*drop=false;
	if(!aux_lv_accessibility_describe(object,&native_role,&name)){
		if(!metadata||!metadata->role_set||metadata->role!=GUI_ACCESSIBILITY_ROLE_IMAGE)return false;
		if(!metadata->name||!*metadata->name||aux_lv_accessibility_has_input(object)){
			if(drop)*drop=true;
			return false;
		}
		native_role=GUI_ACCESSIBILITY_ROLE_IMAGE;
	}else if(metadata&&metadata->role_set){
		if(!aux_lv_role_compatible(object,native_role,metadata->role)){
			if(drop)*drop=true;
			return false;
		}
		native_role=metadata->role;
	}
	role=native_role;
	if(metadata&&metadata->name)name=metadata->name;
	/* A control's own labels are its name, not nodes of their own. */
	if(role==GUI_ACCESSIBILITY_ROLE_LABEL&&(inside_control||!name||!*name))return false;
	lv_obj_get_coords(object,&coords);
	*node=(gui_accessibility_node){
		.parent_id=AUX_LV_ACCESSIBILITY_ROOT,
		.role=role,
		.state=aux_lv_object_state(object),
		.frame={coords.x1,coords.y1,(uint32_t)lv_area_get_width(&coords),(uint32_t)lv_area_get_height(&coords)},
	};
	if(lv_obj_has_class(object,&lv_table_class))node->state&=~GUI_ACCESSIBILITY_STATE_FOCUSED;
	switch(role){
	case GUI_ACCESSIBILITY_ROLE_BUTTON:
	case GUI_ACCESSIBILITY_ROLE_MENU_ITEM:
	case GUI_ACCESSIBILITY_ROLE_LIST_ITEM:
		node->actions=(accessibility->focus_available?
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS):0)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE);
		if(lv_obj_has_class(object,&lv_dropdown_class)){
			char selected[128];
			lv_dropdown_get_selected_str(object,selected,sizeof(selected));
			node->value=aux_lv_accessibility_keep(accessibility,selected,strlen(selected));
			if(selected[0]&&!node->value){if(drop)*drop=true;goto fail;}
		}
		name=aux_lv_control_name(accessibility,object);
		if(accessibility->label_collection_failed){if(drop)*drop=true;goto fail;}
		if(lv_obj_has_flag(object,LV_OBJ_FLAG_CHECKABLE))
			node->actions|=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_TOGGLE);
		break;
	case GUI_ACCESSIBILITY_ROLE_CHECKBOX:
		node->actions=(accessibility->focus_available?
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS):0)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_TOGGLE);
		if(lv_obj_has_class(object,&lv_checkbox_class))name=lv_checkbox_get_text(object);
		else{
			name=aux_lv_switch_name(accessibility,object);
			if(accessibility->label_collection_failed){if(drop)*drop=true;goto fail;}
		}
		break;
	case GUI_ACCESSIBILITY_ROLE_SLIDER:
	case GUI_ACCESSIBILITY_ROLE_PROGRESS:
		node->numeric=true;
		if(role==GUI_ACCESSIBILITY_ROLE_SLIDER){
			node->value_now=lv_slider_get_value(object);
			node->value_minimum=lv_slider_get_min_value(object);
			node->value_maximum=lv_slider_get_max_value(object);
			node->actions=(accessibility->focus_available?
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS):0)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_INCREMENT)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_DECREMENT)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_SET_VALUE);
			name=aux_lv_switch_name(accessibility,object);
			if(accessibility->label_collection_failed){if(drop)*drop=true;goto fail;}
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
		node->actions=(accessibility->focus_available?
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS):0)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE);
		if(lv_textarea_get_password_mode(object)){
			const char*masked="";
			const char*text=lv_textarea_get_text(object);
			size_t count=0;
			const char*mask=AUX_LV_ACCESSIBILITY_PASSWORD_MASK;
			size_t mask_length=sizeof(AUX_LV_ACCESSIBILITY_PASSWORD_MASK)-1U;
			char value[1024];
			size_t used=0;
			node->state|=GUI_ACCESSIBILITY_STATE_PROTECTED;
			if(!aux_lv_accessibility_password_count(accessibility,text,&count)){
				if(drop)*drop=true;
				goto fail;
			}
			while(count--&&used+mask_length<sizeof(value)){
				memcpy(value+used,mask,mask_length);
				used+=mask_length;
			}
			if(used)masked=aux_lv_accessibility_keep(accessibility,value,used);
			node->value=masked;
			if(used&&!node->value){if(drop)*drop=true;goto fail;}
		}
		else node->value=lv_textarea_get_text(object);
		if(!lv_textarea_get_one_line(object))node->state|=GUI_ACCESSIBILITY_STATE_MULTILINE;
		name=lv_textarea_get_placeholder_text(object);
		break;
	case GUI_ACCESSIBILITY_ROLE_GROUP:
		if(!aux_lv_is_field_keyboard(object))break;
		if(accessibility->focus_available)
			node->actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS);
		/* LVGL marks a keyboard focused as long as it has a field. */
		if(lv_group_get_focused(lv_obj_get_group(object))!=object)node->state&=~GUI_ACCESSIBILITY_STATE_FOCUSED;
		name="Keyboard";
		break;
	case GUI_ACCESSIBILITY_ROLE_TERMINAL:
		/* The cells are drawn; the label in the terminal holds them as text. */
		node->state|=GUI_ACCESSIBILITY_STATE_MULTILINE;
		for(uint32_t index=0;index<lv_obj_get_child_count(object)&&!node->value;index++){
			lv_obj_t*child=lv_obj_get_child(object,(int32_t)index);
			if(lv_obj_has_class(child,&lv_label_class))node->value=lv_label_get_text(child);
		}
		break;
	default:break;
	}
	if(metadata&&metadata->name)name=metadata->name;
	else if(name&&aux_lv_symbol_length(name)){
		/* An icon before a placeholder or a check box's text is drawn, not read. */
		const char*text=name+aux_lv_symbol_length(name);
		while(*text==' ')text++;
		if(*text)name=text;
	}
	if(!name||!*name)switch(role){
	case GUI_ACCESSIBILITY_ROLE_BUTTON:name="Button";break;
	case GUI_ACCESSIBILITY_ROLE_MENU_ITEM:name="Menu item";break;
	case GUI_ACCESSIBILITY_ROLE_LIST_ITEM:name="List item";break;
	case GUI_ACCESSIBILITY_ROLE_CHECKBOX:name="Checkbox";break;
	case GUI_ACCESSIBILITY_ROLE_SLIDER:name="Slider";break;
	case GUI_ACCESSIBILITY_ROLE_TEXT_FIELD:name="Text field";break;
	default:break;
	}
	if(!aux_lv_accessibility_name(accessibility,node,name)){
		if(drop)*drop=true;
		goto fail;
	}
	if(!(node->id=aux_lv_accessibility_identity_id(accessibility,object))){
		if(drop)*drop=true;
		goto fail;
	}
	return true;

fail:
	accessibility->text_used=saved_text_used;
	accessibility->tree_text=saved_tree_text;
	return false;
}

/* A table's rows are what a screen reader walks: each one in view an item, its cells read in order. */
static void aux_lv_accessibility_table(
	aux_lv_accessibility*accessibility,lv_obj_t*table,const lv_area_t*visible
){
	const lv_table_t*data=(const lv_table_t*)table;
	lv_area_t coords,row,shown;
	uint64_t table_id;
	uint64_t table_generation;
	int32_t y;
	if(!(table_generation=aux_lv_accessibility_table_generation(accessibility,table,&table_id)))return;
	lv_obj_get_coords(table,&coords);
	y=coords.y1+lv_obj_get_style_pad_top(table,LV_PART_MAIN)-lv_obj_get_scroll_y(table);
	(void)visible;
	for(uint32_t index=0;index<data->row_cnt&&index<AUX_LV_ACCESSIBILITY_TABLE_ROW_LIMIT&&
		index<UINT16_MAX-1U;index++){
		gui_accessibility_node node;
		aux_lv_accessibility_table_identity*entry=NULL;
		char text[256];
		size_t saved_text_used=accessibility->text_used;
		size_t saved_tree_text=accessibility->tree_text;
		size_t used=0;
		if(!aux_lv_accessibility_work(accessibility,1))break;
		row=(lv_area_t){coords.x1,y,coords.x2,y+data->row_h[index]-1};
		y+=data->row_h[index];
		shown=row;
		if(accessibility->tree.count>=AUX_LV_ACCESSIBILITY_NODE_LIMIT)return;
		for(size_t table_index=0;table_index<accessibility->table_count;table_index++)
			if(accessibility->tables[table_index].object==table&&
				accessibility->tables[table_index].id==table_id){
				entry=&accessibility->tables[table_index];
				break;
			}
		if(!entry||index>=entry->row_count||entry->row_base>INT64_MAX-(uint64_t)index)return;
		for(uint32_t column=0;column<data->col_cnt;column++){
			const char*cell=lv_table_get_cell_value(table,index,column);
			size_t length=cell?strnlen(cell,AUX_LV_ACCESSIBILITY_VALUE_LIMIT+1U):0;
			if(length>AUX_LV_ACCESSIBILITY_VALUE_LIMIT)continue;
			if(!length||used+3U>=sizeof(text))continue;
			if(used)text[used++]=',',text[used++]=' ';
			length=aux_lv_accessibility_utf8_prefix(cell,length,sizeof(text)-used-1U);
			if(!length)continue;
			memcpy(text+used,cell,length);
			used+=length;
		}
		node=(gui_accessibility_node){
			.id=entry->row_base+index,
			.parent_id=table_id,
			.role=GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
			.state=(data->row_act==index&&data->col_act!=LV_TABLE_CELL_NONE)?
				GUI_ACCESSIBILITY_STATE_SELECTED:0,
			.actions=(accessibility->focus_available?
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS):0)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
			.frame={shown.x1,shown.y1,(uint32_t)lv_area_get_width(&shown),(uint32_t)lv_area_get_height(&shown)},
		};
		if(data->row_act==index&&data->col_act!=LV_TABLE_CELL_NONE&&
			lv_obj_has_state(table,LV_STATE_FOCUSED))
			node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
		if(!aux_lv_accessibility_name(
			accessibility,&node,used?aux_lv_accessibility_keep(accessibility,text,used):NULL
		)){
			accessibility->text_used=saved_text_used;
			accessibility->tree_text=saved_tree_text;
			continue;
		}
		accessibility->objects[accessibility->tree.count]=table;
		accessibility->rows[accessibility->tree.count]=(int32_t)index;
		accessibility->row_generations[accessibility->tree.count]=table_generation;
		accessibility->row_signatures[accessibility->tree.count]=entry->signature;
		accessibility->nodes[accessibility->tree.count++]=node;
	}
}

/* Every visible object under object, depth first: those that are controls or text become nodes. */
static void aux_lv_accessibility_walk(
	aux_lv_accessibility*accessibility,lv_obj_t*object,const lv_area_t*visible,
	bool inside_control,uint64_t parent_id,bool clip,size_t depth
){
	uint32_t count=lv_obj_get_child_count(object);
	if(depth>=AUX_LV_ACCESSIBILITY_DEPTH_LIMIT)return;
	for(uint32_t index=0;index<count;index++){
		lv_obj_t*child=lv_obj_get_child(object,(int32_t)index);
		gui_accessibility_node node;
		lv_area_t coords,shown;
		bool control=inside_control;
		bool drop=false;
		uint64_t child_parent=parent_id;
		if(!aux_lv_accessibility_work(accessibility,1))return;
		if(lv_obj_has_flag(child,LV_OBJ_FLAG_HIDDEN))continue;
		lv_obj_get_coords(child,&coords);
		if(clip){if(!lv_area_intersect(&shown,&coords,visible))continue;}
		else shown=coords;
		if(accessibility->tree.count<AUX_LV_ACCESSIBILITY_NODE_LIMIT&&
			aux_lv_accessibility_node(accessibility,child,inside_control,&node,&drop)){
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
			aux_lv_accessibility_walk(
				accessibility,child,&shown,control,child_parent,
				clip&&!lv_obj_has_flag(child,LV_OBJ_FLAG_SCROLLABLE),depth+1
			);
		}else if(drop||accessibility->tree.count>=AUX_LV_ACCESSIBILITY_NODE_LIMIT){
			continue;
		}else{
			aux_lv_accessibility_walk(
				accessibility,child,&shown,control,child_parent,
				clip&&!lv_obj_has_flag(child,LV_OBJ_FLAG_SCROLLABLE),depth+1
			);
		}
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

static aux_lv_recycler_identity aux_lv_accessibility_recycler_identity(lv_obj_t*object){
	aux_lv_recycler_identity identity={0};

	for(lv_obj_t*at=object;at;at=lv_obj_get_parent(at))
		if(aux_m3_recycler_item(at,NULL,&identity.key,&identity.ticket)==0)break;
	return identity;
}

static uint64_t aux_lv_accessibility_hash(aux_lv_accessibility*accessibility){
	uint64_t hash=AUX_LV_ACCESSIBILITY_HASH_OFFSET;
	hash=aux_lv_hash(hash,&accessibility->tree.count,sizeof(accessibility->tree.count));
	hash=aux_lv_hash(hash,&accessibility->tree.rtl,sizeof(accessibility->tree.rtl));
	for(size_t index=0;index<accessibility->tree.count;index++){
		const gui_accessibility_node*node=&accessibility->nodes[index];
		aux_lv_recycler_identity*identity=&accessibility->recycler[index];
		*identity=aux_lv_accessibility_recycler_identity(accessibility->objects[index]);
		hash=aux_lv_hash(hash,&identity->key,sizeof(identity->key));
		hash=aux_lv_hash(hash,&identity->ticket,sizeof(identity->ticket));
		hash=aux_lv_hash(hash,&node->id,sizeof(node->id));
		hash=aux_lv_hash(hash,&node->parent_id,sizeof(node->parent_id));
		hash=aux_lv_hash(hash,&node->role,sizeof(node->role));
		hash=aux_lv_hash(hash,&node->state,sizeof(node->state));
		hash=aux_lv_hash(hash,&node->actions,sizeof(node->actions));
		hash=aux_lv_hash(hash,&node->numeric,sizeof(node->numeric));
		hash=aux_lv_hash(hash,&node->frame,sizeof(node->frame));
		hash=aux_lv_hash(hash,&node->value_now,sizeof(node->value_now));
		hash=aux_lv_hash(hash,&node->value_minimum,sizeof(node->value_minimum));
		hash=aux_lv_hash(hash,&node->value_maximum,sizeof(node->value_maximum));
		hash=aux_lv_hash(hash,&node->value_step,sizeof(node->value_step));
		hash=aux_lv_hash(hash,&node->name_length,sizeof(node->name_length));
		if(node->name)hash=aux_lv_hash(hash,node->name,node->name_length);
		hash=aux_lv_hash(hash,"",1);
		hash=aux_lv_hash(hash,&node->value_length,sizeof(node->value_length));
		if(node->value)hash=aux_lv_hash(hash,node->value,node->value_length);
		hash=aux_lv_hash(hash,"",1);
		hash=aux_lv_hash(hash,&node->description_length,sizeof(node->description_length));
		if(node->description)hash=aux_lv_hash(hash,node->description,node->description_length);
		hash=aux_lv_hash(hash,"",1);
	}
	return hash;
}

/* A sheet is a dialog inside its scrim on the top layer. */
static bool aux_lv_accessibility_has_sheet(lv_obj_t*layer){
	for(uint32_t index=0;index<lv_obj_get_child_count(layer);index++){
		lv_obj_t*scrim=lv_obj_get_child(layer,(int32_t)index);
		if(lv_obj_has_flag(scrim,LV_OBJ_FLAG_HIDDEN))continue;
		for(uint32_t at=0;at<lv_obj_get_child_count(scrim);at++){
			aux_lv_accessible_metadata*metadata=
				aux_lv_accessible_metadata_get(lv_obj_get_child(scrim,(int32_t)at));
			if(metadata&&metadata->role_set&&metadata->role==GUI_ACCESSIBILITY_ROLE_DIALOG)return true;
		}
	}
	return false;
}

static void aux_lv_accessibility_read(
	aux_lv_accessibility*accessibility,lv_obj_t*screen
){
	lv_display_t*display;
	lv_obj_t*layers[2]={screen,NULL};
	lv_area_t visible;
	uint64_t restore=accessibility->tree.restore_id;
	display=lv_obj_get_display(screen);
	accessibility->tree_matches_published=false;
	lv_obj_get_coords(screen,&visible);
	accessibility->text_used=accessibility->tree_text=0;
	accessibility->work_remaining=AUX_LV_ACCESSIBILITY_WORK_LIMIT;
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
		.name_length=aux_lv_accessibility_utf8_prefix(
			accessibility->title,strlen(accessibility->title),sizeof(accessibility->title)-1U
		),
	};
	accessibility->tree.count=1;
	/* Dialogs and menus float on the top layer, over the screen. */
	if(display)layers[1]=lv_display_get_layer_top(display);
	/* A sheet that a full screen left no room for could not keep the focus. */
	if(layers[1]&&aux_lv_accessibility_has_sheet(layers[1]))
		layers[0]=layers[1],layers[1]=screen;
	for(size_t index=0;index<2U;index++)if(layers[index])aux_lv_accessibility_walk(
		accessibility,layers[index],&visible,false,AUX_LV_ACCESSIBILITY_ROOT,true,0
	);
	for(size_t index=1;index<accessibility->tree.count;index++)
		if(accessibility->nodes[index].state&GUI_ACCESSIBILITY_STATE_FOCUSED)
			accessibility->tree.focused_id=accessibility->nodes[index].id;
}

static void aux_lv_accessibility_save_published(aux_lv_accessibility *accessibility)
{
	size_t count;

	if (!accessibility->published)
		return;
	count = accessibility->tree.count;
	if (count > AUX_LV_ACCESSIBILITY_NODE_LIMIT)
		count = AUX_LV_ACCESSIBILITY_NODE_LIMIT;
	if (count) {
		memcpy(accessibility->saved_nodes, accessibility->nodes,
		       count * sizeof(*accessibility->nodes));
		memcpy(accessibility->saved_objects, accessibility->objects,
		       count * sizeof(*accessibility->objects));
		memcpy(accessibility->saved_rows, accessibility->rows,
		       count * sizeof(*accessibility->rows));
		memcpy(accessibility->saved_row_generations,
		       accessibility->row_generations,
		       count * sizeof(*accessibility->row_generations));
		memcpy(accessibility->saved_row_signatures,
		       accessibility->row_signatures,
		       count * sizeof(*accessibility->row_signatures));
	}
	if (accessibility->text_used) {
		size_t used = accessibility->text_used;

		if (used > sizeof(accessibility->text))
			used = sizeof(accessibility->text);
		memcpy(accessibility->saved_text, accessibility->text, used);
	}
	accessibility->saved_tree = accessibility->tree;
	accessibility->saved_text_used = accessibility->text_used;
	accessibility->saved_tree_text = accessibility->tree_text;
	accessibility->saved_hash = accessibility->hash;
}

static void aux_lv_accessibility_restore_published(aux_lv_accessibility *accessibility)
{
	size_t count;

	if (!accessibility->published) {
		(void)gui_accessibility_tree_init(
			&accessibility->tree, accessibility->nodes,
			AUX_LV_ACCESSIBILITY_NODE_LIMIT
		);
		accessibility->tree.count = 0;
		accessibility->text_used = accessibility->tree_text = 0;
		accessibility->tree_matches_published = false;
		return;
	}
	count = accessibility->saved_tree.count;
	if (count > AUX_LV_ACCESSIBILITY_NODE_LIMIT)
		count = AUX_LV_ACCESSIBILITY_NODE_LIMIT;
	if (count) {
		memcpy(accessibility->nodes, accessibility->saved_nodes,
		       count * sizeof(*accessibility->nodes));
		memcpy(accessibility->objects, accessibility->saved_objects,
		       count * sizeof(*accessibility->objects));
		memcpy(accessibility->rows, accessibility->saved_rows,
		       count * sizeof(*accessibility->rows));
		memcpy(accessibility->row_generations,
		       accessibility->saved_row_generations,
		       count * sizeof(*accessibility->row_generations));
		memcpy(accessibility->row_signatures,
		       accessibility->saved_row_signatures,
		       count * sizeof(*accessibility->row_signatures));
	}
	if (accessibility->saved_text_used) {
		size_t used = accessibility->saved_text_used;

		if (used > sizeof(accessibility->text))
			used = sizeof(accessibility->text);
		memcpy(accessibility->text, accessibility->saved_text, used);
	}
	accessibility->tree = accessibility->saved_tree;
	accessibility->tree.nodes = accessibility->nodes;
	accessibility->text_used = accessibility->saved_text_used;
	accessibility->tree_text = accessibility->saved_tree_text;
	accessibility->hash = accessibility->saved_hash;
	accessibility->tree_matches_published = true;
}

int aux_lv_accessibility_sync(
	aux_lv_accessibility*accessibility,lv_obj_t*screen,gui_window_client*client,bool force
){
	uint64_t now,hash,generation=0;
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
	aux_lv_accessibility_save_published(accessibility);
	aux_lv_accessibility_read(accessibility,screen);
	hash=aux_lv_accessibility_hash(accessibility);
	hash=aux_lv_hash(hash,&accessibility->tree.focused_id,sizeof(accessibility->tree.focused_id));
	/* The same tree again: what was published still stands, and so does its generation. */
	if(accessibility->published&&hash==accessibility->hash){
		accessibility->stale=false;
		accessibility->dirty=false;
		accessibility->last_ms=now;
		accessibility->tree_matches_published=true;
		return 0;
	}
	if(gui_window_client_accessibility_set(client,&accessibility->tree,&generation)<0){
		aux_lv_accessibility_restore_published(accessibility);
		/* The content has moved on: refuse actions on the tree still out there. */
		accessibility->stale=true;
		accessibility->dirty=true;
		accessibility->last_ms=0;
		if(errno==ENOTSUP)accessibility->unsupported=true;
		return -1;
	}
	if(!generation){
		aux_lv_accessibility_restore_published(accessibility);
		accessibility->stale=true;
		accessibility->dirty=true;
		accessibility->last_ms=0;
		errno=EIO;
		return -1;
	}
	accessibility->hash=hash,accessibility->published=true;
	accessibility->published_generation=generation;
	memcpy(accessibility->published_recycler,accessibility->recycler,
		accessibility->tree.count*sizeof(accessibility->recycler[0]));
	accessibility->tree_matches_published=true;
	accessibility->stale=false;
	accessibility->dirty=false,accessibility->last_ms=now;
	return 1;
}

/* The object a node was read from, if it is still where it was, and the table row the node is. */
static lv_obj_t*aux_lv_accessibility_object(
	aux_lv_accessibility*accessibility,lv_obj_t*screen,uint64_t id,int32_t*row
){
	for(size_t index=1;index<accessibility->tree.count;index++){
		lv_obj_t*object=accessibility->objects[index];
		uint64_t identity_id;
		if(accessibility->nodes[index].id!=id)continue;
		if(row)*row=accessibility->rows[index];
		identity_id=accessibility->rows[index]>=0?
			accessibility->nodes[index].parent_id:id;
		for(size_t identity=0;identity<accessibility->identity_count;identity++)
			if(accessibility->identities[identity].object==object&&
				accessibility->identities[identity].id==identity_id)goto identity_live;
		return NULL;
	identity_live:
		/* An object deleted since might have its memory reused: it has to be on the screen still. */
		for(lv_obj_t*ancestor=object;lv_obj_is_valid(ancestor);ancestor=lv_obj_get_parent(ancestor)){
			if(lv_obj_has_flag(ancestor,LV_OBJ_FLAG_HIDDEN)||
				lv_obj_has_state(ancestor,LV_STATE_DISABLED))return NULL;
			if(ancestor==screen||ancestor==lv_display_get_layer_top(lv_obj_get_display(screen)))return object;
		}
		return NULL;
	}
	return NULL;
}

/* Select and reveal a table row for every semantic focus entry point. */
static int aux_lv_accessibility_focus_table_row(
	lv_obj_t*table,lv_group_t*group,int32_t row
){
	lv_table_t*data;
	lv_group_t*owner;
	int32_t top,bottom,delta;
	if(!table||!lv_obj_is_valid(table)){errno=ENOENT;return -1;}
	data=(lv_table_t*)table;
	if(row<0||(uint32_t)row>=data->row_cnt){errno=ENOENT;return -1;}
	owner=lv_obj_get_group(table);
	if(!owner)owner=group;
	if(!owner){errno=ENOTSUP;return -1;}
	data->row_act=(uint32_t)row,data->col_act=0;
	if(!lv_obj_get_group(table))lv_group_add_obj(owner,table);
	if(!lv_obj_is_valid(table)){errno=ENOENT;return -1;}
	data=(lv_table_t*)table;
	if((uint32_t)row>=data->row_cnt){errno=EAGAIN;return -1;}
	lv_group_focus_obj(table);
	if(!lv_obj_is_valid(table)){errno=ENOENT;return -1;}
	data=(lv_table_t*)table;
	if((uint32_t)row>=data->row_cnt){errno=EAGAIN;return -1;}
	/* As for other objects: the theme draws the active cell only for key focus. */
	if(lv_obj_has_state(table,LV_STATE_FOCUSED))
		lv_obj_add_state(table,LV_STATE_FOCUS_KEY);
	lv_obj_invalidate(table);
	top=lv_obj_get_style_pad_top(table,LV_PART_MAIN)-lv_obj_get_scroll_y(table);
	for(int32_t index=0;index<row;index++)top+=(int32_t)data->row_h[index];
	bottom=top+(int32_t)data->row_h[row]-1;
	if(top<0)delta=-top;
	else if(bottom>lv_obj_get_height(table))delta=lv_obj_get_height(table)-bottom;
	else delta=0;
	if(delta)lv_obj_scroll_by_bounded(table,0,delta,LV_ANIM_OFF);
	if(lv_obj_is_valid(table))lv_obj_scroll_to_view_recursive(table,LV_ANIM_OFF);
	return 1;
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
		if(aux_lv_accessibility_focus_table_row(object,group,row)<0)return -1;
	}else{
		owner=lv_obj_get_group(object);
		if(!owner)owner=group;
		if(!owner){errno=ENOTSUP;return -1;}
		if(!lv_obj_get_group(object))lv_group_add_obj(owner,object);
		if(!lv_obj_is_valid(object)){errno=ENOENT;return -1;}
		lv_group_focus_obj(object);
		if(!lv_obj_is_valid(object)||lv_group_get_focused(owner)!=object){
			errno=EAGAIN;
			return -1;
		}
		/* LVGL picks a first key only for a keypad, and this focus has no input device. */
		if(aux_lv_is_field_keyboard(object)&&
			lv_buttonmatrix_get_selected_button(object)==LV_BUTTONMATRIX_BUTTON_NONE)
			lv_buttonmatrix_set_selected_button(object,0);
		lv_obj_scroll_to_view_recursive(object,LV_ANIM_OFF);
		/* Focused outside an indev read, so LVGL cannot tell it was a key. */
		if(lv_obj_has_state(object,LV_STATE_FOCUSED))
			lv_obj_add_state(object,LV_STATE_FOCUS_KEY);
	}
	accessibility->dirty=true;
	return 1;
}

/* Whether a node is scrolled out of a container that focus is not in. */
static bool aux_lv_accessibility_scrolled_away(
	aux_lv_accessibility*accessibility,size_t index,lv_obj_t*focused
){
	const gui_rect*frame=&accessibility->nodes[index].frame;
	lv_obj_t*object=accessibility->objects[index];
	lv_area_t shown={frame->x,frame->y,frame->x+(int32_t)frame->width-1,frame->y+(int32_t)frame->height-1};
	if(accessibility->rows[index]<0)object=lv_obj_get_parent(object);
	for(;object;object=lv_obj_get_parent(object)){
		lv_obj_t*at=focused;
		lv_area_t view;
		if(!lv_obj_has_flag(object,LV_OBJ_FLAG_SCROLLABLE))continue;
		while(at&&at!=object)at=lv_obj_get_parent(at);
		if(at)return false;
		lv_obj_get_coords(object,&view);
		if(!lv_area_intersect(&shown,&shown,&view))return true;
	}
	return false;
}

/* An arrow into a scrolled container lands on what it shows, not on what lies hidden under its neighbours. */
static void aux_lv_accessibility_skip_scrolled(aux_lv_accessibility*accessibility,lv_obj_t*screen){
	lv_obj_t*focused=accessibility->tree.focused_id?aux_lv_accessibility_object(
		accessibility,screen,accessibility->tree.focused_id,NULL
	):NULL;
	if(!focused)return;
	for(size_t index=1;index<accessibility->tree.count;index++)
		if(aux_lv_accessibility_scrolled_away(accessibility,index,focused))
			accessibility->nodes[index].actions&=~GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS);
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
	aux_lv_accessibility_skip_scrolled(accessibility,screen);
	moved=gui_accessibility_move_focus_directional(
		&accessibility->tree,direction,wrap,NULL
	);
	if(!moved){
		aux_lv_accessibility_read(accessibility,screen);
		moved=gui_accessibility_move_focus_directional(
			&accessibility->tree,direction,wrap,NULL
		);
	}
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

static int aux_lv_accessibility_table_action_valid(
	aux_lv_accessibility*accessibility,lv_obj_t*table,size_t node_index
){
	aux_lv_accessibility_table_identity*entry=NULL;
	uint64_t signature;
	for(size_t index=0;index<accessibility->table_count;index++)
		if(accessibility->tables[index].object==table&&
			accessibility->tables[index].id==accessibility->nodes[node_index].parent_id){
			entry=&accessibility->tables[index];
			break;
		}
	if(!entry||entry->generation!=accessibility->row_generations[node_index]){
		errno=EAGAIN;
		return -1;
	}
	accessibility->work_remaining=AUX_LV_ACCESSIBILITY_WORK_LIMIT;
	if(!aux_lv_accessibility_table_signature(accessibility,table,&signature)||
		signature!=accessibility->row_signatures[node_index]||signature!=entry->signature){
		errno=EAGAIN;
		return -1;
	}
	return 0;
}

/* A row chosen as a tap chooses it: the table says its value changed with the row selected. */
static int aux_lv_accessibility_table_row(lv_obj_t*table,int32_t row,uint32_t action){
	lv_table_t*data=(lv_table_t*)table;
	if(row<0||(uint32_t)row>=data->row_cnt){errno=ENOENT;return -1;}
	if(action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
		return aux_lv_accessibility_focus_table_row(table,NULL,row);
	}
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
	aux_lv_accessibility*accessibility,lv_obj_t*screen,lv_group_t*group,
	const struct window_event*event
){
	lv_obj_t*object;
	const gui_accessibility_node*node;
	int32_t value,row=-1;
	size_t node_index=0;
	if(!accessibility||!screen||!event){errno=EINVAL;return -1;}
	if(event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION)return 0;
	if(!accessibility->published||!accessibility->tree_matches_published||accessibility->stale||
		!event->accessibility.snapshot_generation||
		event->accessibility.snapshot_generation!=accessibility->published_generation){
		errno=EAGAIN;
		return -1;
	}
	if(event->accessibility.action>=WINDOW_ACCESSIBILITY_ACTION_COUNT){errno=ENOTSUP;return -1;}
	if(!(node=gui_accessibility_find(&accessibility->tree,event->accessibility.node_id))){
		errno=ENOENT;
		return -1;
	}
	for(;node_index<accessibility->tree.count;node_index++)
		if(&accessibility->nodes[node_index]==node)break;
	if(!(node->actions&GUI_ACCESSIBILITY_ACTION_BIT(event->accessibility.action))){
		errno=ENOTSUP;
		return -1;
	}
	if(!(object=aux_lv_accessibility_object(accessibility,screen,event->accessibility.node_id,&row))){
		errno=ENOENT;
		return -1;
	}
	{
		aux_lv_recycler_identity current=aux_lv_accessibility_recycler_identity(object);
		aux_lv_recycler_identity published=accessibility->published_recycler[node_index];
		if(current.key!=published.key||current.ticket!=published.ticket){
			errno=EAGAIN;
			return -1;
		}
	}
	if(lv_obj_has_state(object,LV_STATE_DISABLED)){errno=EACCES;return -1;}
	if(row>=0){
		if(aux_lv_accessibility_table_action_valid(accessibility,object,node_index)<0)return -1;
		accessibility->dirty=true;
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS)
			return aux_lv_accessibility_focus_table_row(object,group,row);
		return aux_lv_accessibility_table_row(object,row,event->accessibility.action);
	}
	switch(event->accessibility.action){
	case WINDOW_ACCESSIBILITY_ACTION_FOCUS:
			if(aux_lv_accessibility_apply_focus(
				accessibility,screen,group,event->accessibility.node_id
			)<0)return -1;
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
