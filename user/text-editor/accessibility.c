/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<gui/i18n.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static const char*const text_editor_accessibility_toolbar_names[]={
	"New","Open","Save","Save As","Undo","Redo","Find","Replace",
};

static const gui_text_editor_action text_editor_accessibility_toolbar_actions[]={
	GUI_TEXT_EDITOR_ACTION_NEW,
	GUI_TEXT_EDITOR_ACTION_OPEN,
	GUI_TEXT_EDITOR_ACTION_SAVE,
	GUI_TEXT_EDITOR_ACTION_SAVE_AS,
	GUI_TEXT_EDITOR_ACTION_UNDO,
	GUI_TEXT_EDITOR_ACTION_REDO,
	GUI_TEXT_EDITOR_ACTION_FIND,
	GUI_TEXT_EDITOR_ACTION_REPLACE,
};

static const uint32_t text_editor_accessibility_toolbar_widths[]={
	44,44,44,62,44,44,44,62,
};

static size_t text_editor_accessibility_utf8_prefix(
	const char*text,size_t length
){
	size_t start,need;
	unsigned char first;
	if(!length)return 0;
	start=length-1;
	while(start&&((unsigned char)text[start]&0xc0U)==0x80U)start--;
	first=(unsigned char)text[start];
	if(first<0x80U)need=1;
	else if(first>=0xc2U&&first<=0xdfU)need=2;
	else if(first>=0xe0U&&first<=0xefU)need=3;
	else if(first>=0xf0U&&first<=0xf4U)need=4;
	else need=1;
	return length-start<need?start:length;
}

static int text_editor_accessibility_copy_text(
	text_editor_accessibility*accessibility,const gui_text_editor*editor
){
	size_t length=editor->document.length;
	if(length>=accessibility->text_capacity)
		length=accessibility->text_capacity-1U;
	length=text_editor_accessibility_utf8_prefix(editor->document.text,length);
	if(length)memcpy(accessibility->text,editor->document.text,length);
	accessibility->text[length]='\0';
	accessibility->text_length=length;
	return 0;
}

static int text_editor_accessibility_add(
	text_editor_accessibility*accessibility,
	const gui_accessibility_node*node
){
	return gui_accessibility_upsert(&accessibility->tree,node);
}

static bool text_editor_accessibility_toolbar_enabled(
	const gui_text_editor*editor,size_t index
){
	if(editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT)return false;
	if(index==4)return editor->history.index!=0;
	if(index==5)return editor->history.index<editor->history.count;
	return true;
}

static gui_rect text_editor_accessibility_body(
	uint32_t width,uint32_t height
){
	return (gui_rect){
		0,(int32_t)(TEXT_EDITOR_TOOLBAR_HEIGHT+TEXT_EDITOR_PATH_HEIGHT),width,
		height-TEXT_EDITOR_TOOLBAR_HEIGHT-TEXT_EDITOR_PATH_HEIGHT-
			TEXT_EDITOR_STATUS_HEIGHT,
	};
}

int text_editor_accessibility_init(
	text_editor_accessibility*accessibility
){
	if(!accessibility){errno=EINVAL;return -1;}
	memset(accessibility,0,sizeof(*accessibility));
	accessibility->text_capacity=TEXT_EDITOR_ACCESSIBILITY_TEXT_MAX;
	accessibility->text=malloc(accessibility->text_capacity);
	if(!accessibility->text){accessibility->text_capacity=0;return -1;}
	accessibility->focused_id=GUI_ACCESSIBILITY_ID_NONE;
	return 0;
}

void text_editor_accessibility_destroy(
	text_editor_accessibility*accessibility
){
	if(!accessibility)return;
	free(accessibility->text);
	accessibility->text=NULL,accessibility->text_capacity=0;
	accessibility->text_length=0,accessibility->focused_id=GUI_ACCESSIBILITY_ID_NONE;
	accessibility->tree=(gui_accessibility_tree){0};
}

int text_editor_accessibility_build(
	text_editor_accessibility*accessibility,
	const gui_text_editor*editor,uint32_t width,uint32_t height
){
	gui_accessibility_node node;
	gui_rect toolbar,path,body,status;
	const char*path_value;
	bool document_enabled;
	if(!accessibility||!editor||!accessibility->text||!width||
		height<TEXT_EDITOR_TOOLBAR_HEIGHT+TEXT_EDITOR_PATH_HEIGHT+
			TEXT_EDITOR_STATUS_HEIGHT+1U){errno=EINVAL;return -1;}
	if(text_editor_accessibility_copy_text(accessibility,editor)<0)return -1;
	if(gui_accessibility_tree_init(
		&accessibility->tree,accessibility->nodes,
		TEXT_EDITOR_ACCESSIBILITY_NODE_CAPACITY
	)<0)return -1;
	toolbar=(gui_rect){0,0,width,TEXT_EDITOR_TOOLBAR_HEIGHT};
	path=(gui_rect){0,(int32_t)TEXT_EDITOR_TOOLBAR_HEIGHT,width,
		TEXT_EDITOR_PATH_HEIGHT};
	body=text_editor_accessibility_body(width,height);
	status=(gui_rect){0,(int32_t)(height-TEXT_EDITOR_STATUS_HEIGHT),width,
		TEXT_EDITOR_STATUS_HEIGHT};
	document_enabled=editor->mode==GUI_TEXT_EDITOR_MODE_EDIT;
	node=(gui_accessibility_node){
		.id=TEXT_EDITOR_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_APPLICATION,
		.frame=(gui_rect){0,0,width,height},
		.name=gui_i18n_tr("Text Editor"),
		.name_length=strlen(gui_i18n_tr("Text Editor")),
	};
	if(text_editor_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=TEXT_EDITOR_ACCESSIBILITY_WINDOW_ID,
		.parent_id=TEXT_EDITOR_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_WINDOW,
		.frame=(gui_rect){0,0,width,height},
		.name=gui_i18n_tr("Text Editor"),
		.name_length=strlen(gui_i18n_tr("Text Editor")),
	};
	if(text_editor_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=TEXT_EDITOR_ACCESSIBILITY_TOOLBAR_ID,
		.parent_id=TEXT_EDITOR_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_GROUP,
		.frame=toolbar,
		.name=gui_i18n_tr("Editor actions"),
		.name_length=strlen(gui_i18n_tr("Editor actions")),
	};
	if(text_editor_accessibility_add(accessibility,&node)<0)return -1;
	path_value=editor->path[0]?editor->path:gui_i18n_tr("Untitled");
	node=(gui_accessibility_node){
		.id=TEXT_EDITOR_ACCESSIBILITY_PATH_ID,
		.parent_id=TEXT_EDITOR_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_LABEL,
		.state=GUI_ACCESSIBILITY_STATE_READ_ONLY,
		.frame=path,
		.name=gui_i18n_tr("File"),
		.name_length=strlen(gui_i18n_tr("File")),
		.value=path_value,
		.value_length=strlen(path_value),
	};
	if(text_editor_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=TEXT_EDITOR_ACCESSIBILITY_DOCUMENT_ID,
		.parent_id=TEXT_EDITOR_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_TEXT_FIELD,
		.state=GUI_ACCESSIBILITY_STATE_MULTILINE|(document_enabled?0:
			GUI_ACCESSIBILITY_STATE_DISABLED),
		.actions=document_enabled?GUI_ACCESSIBILITY_ACTION_BIT(
			GUI_ACCESSIBILITY_ACTION_FOCUS):0,
		.frame=body,
		.name=gui_i18n_tr("Document"),
		.name_length=strlen(gui_i18n_tr("Document")),
		.value=accessibility->text,
		.value_length=accessibility->text_length,
		.description=gui_i18n_tr(editor->status),
		.description_length=strlen(gui_i18n_tr(editor->status)),
	};
	if(accessibility->focused_id==node.id&&document_enabled)
		node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
	else if(accessibility->focused_id==node.id)
		accessibility->focused_id=GUI_ACCESSIBILITY_ID_NONE;
	if(text_editor_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=TEXT_EDITOR_ACCESSIBILITY_STATUS_ID,
		.parent_id=TEXT_EDITOR_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_LABEL,
		.state=GUI_ACCESSIBILITY_STATE_READ_ONLY,
		.frame=status,
		.name=gui_i18n_tr("Status"),
		.name_length=strlen(gui_i18n_tr("Status")),
		.value=gui_i18n_tr(editor->status),
		.value_length=strlen(gui_i18n_tr(editor->status)),
	};
	if(text_editor_accessibility_add(accessibility,&node)<0)return -1;
	for(size_t index=0;index<sizeof(text_editor_accessibility_toolbar_actions)/
		sizeof(text_editor_accessibility_toolbar_actions[0]);index++){
		int32_t x=8;
		bool enabled=text_editor_accessibility_toolbar_enabled(editor,index);
		for(size_t prior=0;prior<index;prior++)
			x+=(int32_t)text_editor_accessibility_toolbar_widths[prior]+6;
		if((uint64_t)(uint32_t)x+text_editor_accessibility_toolbar_widths[index]>width)
			break;
		node=(gui_accessibility_node){
			.id=TEXT_EDITOR_ACCESSIBILITY_TOOLBAR_BASE+index,
			.parent_id=TEXT_EDITOR_ACCESSIBILITY_TOOLBAR_ID,
			.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
			.state=enabled?0:
				GUI_ACCESSIBILITY_STATE_DISABLED,
			.actions=enabled?
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE):0,
			.frame=(gui_rect){x,4,text_editor_accessibility_toolbar_widths[index],
				TEXT_EDITOR_TOOLBAR_HEIGHT-8},
			.name=gui_i18n_tr(text_editor_accessibility_toolbar_names[index]),
			.name_length=strlen(gui_i18n_tr(text_editor_accessibility_toolbar_names[index])),
		};
		if(accessibility->focused_id==node.id&&enabled)
			node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
		else if(accessibility->focused_id==node.id)
			accessibility->focused_id=GUI_ACCESSIBILITY_ID_NONE;
		if(text_editor_accessibility_add(accessibility,&node)<0)return -1;
	}
	if(editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT){
		node=(gui_accessibility_node){
			.id=TEXT_EDITOR_ACCESSIBILITY_PROMPT_ID,
			.parent_id=TEXT_EDITOR_ACCESSIBILITY_WINDOW_ID,
			.role=GUI_ACCESSIBILITY_ROLE_TEXT_FIELD,
			.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS),
			.frame=body,
			.name=gui_i18n_tr("Input"),
			.name_length=strlen(gui_i18n_tr("Input")),
			.value=editor->prompt.text,
			.value_length=editor->prompt.length,
		};
		if(accessibility->focused_id==node.id)
			node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
		if(text_editor_accessibility_add(accessibility,&node)<0)return -1;
	}
	return 0;
}

int text_editor_accessibility_publish(
	text_editor_accessibility*accessibility,const gui_text_editor*editor,
	gui_window_client*client,uint32_t width,uint32_t height
){
	uint64_t generation;
	if(!accessibility||!editor||!client){errno=EINVAL;return -1;}
	if(!(client->caps.features&WINDOW_FEATURE_ACCESSIBILITY))return 0;
	if(text_editor_accessibility_build(accessibility,editor,width,height)<0)return -1;
	return gui_window_client_accessibility_set(
		client,&accessibility->tree,&generation
	);
}

int text_editor_accessibility_handle_event(
	text_editor_accessibility*accessibility,gui_text_editor*editor,
	const struct window_event*event,uint32_t width,uint32_t height
){
	uint64_t id;
	size_t index;
	int result;
	(void)width,(void)height;
	if(!accessibility||!editor||!event){errno=EINVAL;return -1;}
	if(event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION)return 0;
	if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	id=event->accessibility.node_id;
	if(id==TEXT_EDITOR_ACCESSIBILITY_DOCUMENT_ID||
		id==TEXT_EDITOR_ACCESSIBILITY_PROMPT_ID){
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			if(id==TEXT_EDITOR_ACCESSIBILITY_DOCUMENT_ID&&
				editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT){
				errno=EACCES;
				return -1;
			}
			accessibility->focused_id=id,editor->focused=true;
			return 1;
		}
		errno=ENOTSUP;
		return -1;
	}
	if(id<TEXT_EDITOR_ACCESSIBILITY_TOOLBAR_BASE||
		id>=TEXT_EDITOR_ACCESSIBILITY_TOOLBAR_BASE+
			sizeof(text_editor_accessibility_toolbar_actions)/
			sizeof(text_editor_accessibility_toolbar_actions[0])){
		errno=ENOENT;
		return -1;
	}
	index=(size_t)(id-TEXT_EDITOR_ACCESSIBILITY_TOOLBAR_BASE);
	if(!text_editor_accessibility_toolbar_enabled(editor,index)){
		errno=EACCES;
		return -1;
	}
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
		accessibility->focused_id=id,editor->focused=true;
		return 1;
	}
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
		result=gui_text_editor_dispatch(
			editor,text_editor_accessibility_toolbar_actions[index],NULL
		);
		if(result<0)return -1;
		accessibility->focused_id=editor->mode==GUI_TEXT_EDITOR_MODE_EDIT?id:
			TEXT_EDITOR_ACCESSIBILITY_PROMPT_ID;
		editor->focused=true;
		return result?:1;
	}
	errno=ENOTSUP;
	return -1;
}
