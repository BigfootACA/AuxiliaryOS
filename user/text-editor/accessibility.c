/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<gui/i18n.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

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

static int text_editor_accessibility_add_button(
	text_editor_accessibility*accessibility,uint64_t id,const gui_rect*frame,
	const char*label
){
	gui_accessibility_node node={
		.id=id,
		.parent_id=TEXT_EDITOR_ACCESSIBILITY_DIALOG_ID,
		.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
		.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
		.frame=*frame,
		.name=gui_i18n_tr(label),
		.name_length=strlen(gui_i18n_tr(label)),
	};
	if(accessibility->focused_id==id)
		node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
	return text_editor_accessibility_add(accessibility,&node);
}

static void text_editor_accessibility_sync_focus(
	text_editor_accessibility*accessibility,const gui_text_editor*editor
){
	bool dialog_focus=accessibility->focused_id>=TEXT_EDITOR_ACCESSIBILITY_PROMPT_ID&&
		accessibility->focused_id<=TEXT_EDITOR_ACCESSIBILITY_DIALOG_SECONDARY_ID;
	bool menu_focus=accessibility->focused_id>=
		TEXT_EDITOR_ACCESSIBILITY_CONTEXT_MENU_BASE&&
		accessibility->focused_id<TEXT_EDITOR_ACCESSIBILITY_CONTEXT_MENU_BASE+
			text_editor_context_menu_control_count();
	if(editor->context_menu_visible){
		if(editor->context_menu_focus<text_editor_context_menu_control_count())
			accessibility->focused_id=TEXT_EDITOR_ACCESSIBILITY_CONTEXT_MENU_BASE+
				editor->context_menu_focus;
		return;
	}
	if(menu_focus)accessibility->focused_id=TEXT_EDITOR_ACCESSIBILITY_DOCUMENT_ID;
	if(editor->mode==GUI_TEXT_EDITOR_MODE_EDIT){
		if(dialog_focus)accessibility->focused_id=TEXT_EDITOR_ACCESSIBILITY_DOCUMENT_ID;
	}else if(editor->mode==GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD){
		if(!dialog_focus||accessibility->focused_id==TEXT_EDITOR_ACCESSIBILITY_PROMPT_ID)
			accessibility->focused_id=TEXT_EDITOR_ACCESSIBILITY_DIALOG_PRIMARY_ID;
	}else if(!dialog_focus)
		accessibility->focused_id=TEXT_EDITOR_ACCESSIBILITY_PROMPT_ID;
}

static void text_editor_accessibility_focus_after_action(
	text_editor_accessibility*accessibility,const gui_text_editor*editor,
	uint64_t edit_focus
){
	if(editor->mode==GUI_TEXT_EDITOR_MODE_EDIT)
		accessibility->focused_id=edit_focus;
	else if(editor->mode==GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD)
		accessibility->focused_id=TEXT_EDITOR_ACCESSIBILITY_DIALOG_PRIMARY_ID;
	else accessibility->focused_id=TEXT_EDITOR_ACCESSIBILITY_PROMPT_ID;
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
	text_editor_layout layout;
	gui_rect frame={0,0,width,height};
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
	if(text_editor_layout_build(
		editor,&frame,gui_font_builtin(),&layout
	)<0)return -1;
	text_editor_accessibility_sync_focus(accessibility,editor);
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
		.frame=layout.toolbar,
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
		.frame=layout.path,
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
		.frame=layout.body,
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
		.frame=layout.status,
		.name=gui_i18n_tr("Status"),
		.name_length=strlen(gui_i18n_tr("Status")),
		.value=gui_i18n_tr(editor->status),
		.value_length=strlen(gui_i18n_tr(editor->status)),
	};
	if(text_editor_accessibility_add(accessibility,&node)<0)return -1;
	for(size_t index=0;index<layout.toolbar_count;index++){
		const char*label=text_editor_toolbar_control_label(index);
		bool enabled=text_editor_toolbar_control_enabled(editor,index);
		node=(gui_accessibility_node){
			.id=TEXT_EDITOR_ACCESSIBILITY_TOOLBAR_BASE+index,
			.parent_id=TEXT_EDITOR_ACCESSIBILITY_TOOLBAR_ID,
			.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
			.state=enabled?0:
				GUI_ACCESSIBILITY_STATE_DISABLED,
			.actions=enabled?
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE):0,
			.frame=layout.toolbar_controls[index],
			.name=gui_i18n_tr(label),
			.name_length=strlen(gui_i18n_tr(label)),
		};
		if(accessibility->focused_id==node.id&&enabled)
			node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
		else if(accessibility->focused_id==node.id)
			accessibility->focused_id=GUI_ACCESSIBILITY_ID_NONE;
		if(text_editor_accessibility_add(accessibility,&node)<0)return -1;
	}
	if(editor->context_menu_visible){
		node=(gui_accessibility_node){
			.id=TEXT_EDITOR_ACCESSIBILITY_CONTEXT_MENU_ID,
			.parent_id=TEXT_EDITOR_ACCESSIBILITY_WINDOW_ID,
			.role=GUI_ACCESSIBILITY_ROLE_MENU,
			.frame=layout.context_menu,
			.name=gui_i18n_tr("Edit actions"),
			.name_length=strlen(gui_i18n_tr("Edit actions")),
		};
		if(text_editor_accessibility_add(accessibility,&node)<0)return -1;
		for(size_t index=0;index<layout.context_menu_count;index++){
			const char*label=text_editor_context_menu_control_label(index);
			bool enabled=text_editor_context_menu_control_enabled(editor,index);
			node=(gui_accessibility_node){
				.id=TEXT_EDITOR_ACCESSIBILITY_CONTEXT_MENU_BASE+index,
				.parent_id=TEXT_EDITOR_ACCESSIBILITY_CONTEXT_MENU_ID,
				.role=GUI_ACCESSIBILITY_ROLE_MENU_ITEM,
				.state=enabled?0:GUI_ACCESSIBILITY_STATE_DISABLED,
				.actions=enabled?
					GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
					GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE):0,
				.frame=layout.context_menu_controls[index],
				.name=gui_i18n_tr(label),
				.name_length=strlen(gui_i18n_tr(label)),
			};
			if(accessibility->focused_id==node.id&&enabled)
				node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
			if(text_editor_accessibility_add(accessibility,&node)<0)return -1;
		}
	}
	if(editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT){
		const char*dialog_name=editor->mode==GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD?
			gui_i18n_tr("Unsaved changes"):gui_i18n_tr(text_editor_prompt_label(editor->mode));
		node=(gui_accessibility_node){
			.id=TEXT_EDITOR_ACCESSIBILITY_DIALOG_ID,
			.parent_id=TEXT_EDITOR_ACCESSIBILITY_WINDOW_ID,
			.role=GUI_ACCESSIBILITY_ROLE_DIALOG,
			.frame=layout.dialog,
			.name=dialog_name,
			.name_length=strlen(dialog_name),
		};
		if(text_editor_accessibility_add(accessibility,&node)<0)return -1;
	}
	if(editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT&&
		editor->mode!=GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD){
		const char*label=text_editor_prompt_label(editor->mode);
		size_t prompt_length=editor->prompt.length;
		if(prompt_length>=TEXT_EDITOR_ACCESSIBILITY_TEXT_MAX)
			prompt_length=TEXT_EDITOR_ACCESSIBILITY_TEXT_MAX-1U;
		prompt_length=text_editor_accessibility_utf8_prefix(
			editor->prompt.text,prompt_length
		);
		node=(gui_accessibility_node){
			.id=TEXT_EDITOR_ACCESSIBILITY_PROMPT_ID,
			.parent_id=TEXT_EDITOR_ACCESSIBILITY_DIALOG_ID,
			.role=GUI_ACCESSIBILITY_ROLE_TEXT_FIELD,
			.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS),
			.frame=layout.dialog_field,
			.name=gui_i18n_tr(label),
			.name_length=strlen(gui_i18n_tr(label)),
			.value=editor->prompt.text,
			.value_length=prompt_length,
		};
		if(accessibility->focused_id==node.id)
			node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
		if(text_editor_accessibility_add(accessibility,&node)<0)return -1;
		if(text_editor_accessibility_add_button(
			accessibility,TEXT_EDITOR_ACCESSIBILITY_DIALOG_CANCEL_ID,
			&layout.dialog_cancel,"Cancel"
		)<0||text_editor_accessibility_add_button(
			accessibility,TEXT_EDITOR_ACCESSIBILITY_DIALOG_PRIMARY_ID,
			&layout.dialog_primary,text_editor_dialog_primary_label(editor->mode)
		)<0)return -1;
		if(editor->mode==GUI_TEXT_EDITOR_MODE_REPLACE_WITH&&
			text_editor_accessibility_add_button(
				accessibility,TEXT_EDITOR_ACCESSIBILITY_DIALOG_SECONDARY_ID,
				&layout.dialog_secondary,text_editor_dialog_secondary_label(editor->mode)
			)<0)return -1;
	}else if(editor->mode==GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD){
		if(text_editor_accessibility_add_button(
			accessibility,TEXT_EDITOR_ACCESSIBILITY_DIALOG_CANCEL_ID,
			&layout.dialog_cancel,"Cancel"
		)<0||text_editor_accessibility_add_button(
			accessibility,TEXT_EDITOR_ACCESSIBILITY_DIALOG_SECONDARY_ID,
			&layout.dialog_secondary,"Discard"
		)<0||text_editor_accessibility_add_button(
			accessibility,TEXT_EDITOR_ACCESSIBILITY_DIALOG_PRIMARY_ID,
			&layout.dialog_primary,"Save"
		)<0)return -1;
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
	text_editor_pointer_target target=TEXT_EDITOR_POINTER_NONE;
	size_t index;
	int result;
	(void)width,(void)height;
	if(!accessibility||!editor||!event){errno=EINVAL;return -1;}
	if(event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION)return 0;
	if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	id=event->accessibility.node_id;
	if(id>=TEXT_EDITOR_ACCESSIBILITY_CONTEXT_MENU_BASE&&
		id<TEXT_EDITOR_ACCESSIBILITY_CONTEXT_MENU_BASE+
			text_editor_context_menu_control_count()){
		if(!editor->context_menu_visible){errno=ENOENT;return -1;}
		index=(size_t)(id-TEXT_EDITOR_ACCESSIBILITY_CONTEXT_MENU_BASE);
		if(!text_editor_context_menu_control_enabled(editor,index)){
			errno=EACCES;
			return -1;
		}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			editor->context_menu_focus=index;
			accessibility->focused_id=id,editor->focused=true;
			return 1;
		}
		if(event->accessibility.action!=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
			errno=ENOTSUP;
			return -1;
		}
		result=text_editor_activate_control(
			editor,(text_editor_pointer_target)(
				TEXT_EDITOR_POINTER_CONTEXT_MENU_BASE+index
			)
		);
		if(result<0&&!editor->status_code)return -1;
		accessibility->focused_id=TEXT_EDITOR_ACCESSIBILITY_DOCUMENT_ID;
		editor->focused=true;
		return result<0?1:result?:1;
	}
	if(id==TEXT_EDITOR_ACCESSIBILITY_DOCUMENT_ID||id==TEXT_EDITOR_ACCESSIBILITY_PROMPT_ID){
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			if((id==TEXT_EDITOR_ACCESSIBILITY_DOCUMENT_ID&&
				editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT)||
				(id==TEXT_EDITOR_ACCESSIBILITY_PROMPT_ID&&
				(editor->mode==GUI_TEXT_EDITOR_MODE_EDIT||
				editor->mode==GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD))){
				errno=EACCES;
				return -1;
			}
			accessibility->focused_id=id,editor->focused=true;
			return 1;
		}
		errno=ENOTSUP;
		return -1;
	}
	if(id==TEXT_EDITOR_ACCESSIBILITY_DIALOG_CANCEL_ID)
		target=TEXT_EDITOR_POINTER_DIALOG_CANCEL;
	else if(id==TEXT_EDITOR_ACCESSIBILITY_DIALOG_PRIMARY_ID)
		target=TEXT_EDITOR_POINTER_DIALOG_PRIMARY;
	else if(id==TEXT_EDITOR_ACCESSIBILITY_DIALOG_SECONDARY_ID)
		target=TEXT_EDITOR_POINTER_DIALOG_SECONDARY;
	if(target!=TEXT_EDITOR_POINTER_NONE){
		if(editor->mode==GUI_TEXT_EDITOR_MODE_EDIT||
			(target==TEXT_EDITOR_POINTER_DIALOG_SECONDARY&&
			editor->mode!=GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD&&
			editor->mode!=GUI_TEXT_EDITOR_MODE_REPLACE_WITH)){
			errno=EACCES;
			return -1;
		}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			accessibility->focused_id=id,editor->focused=true;
			return 1;
		}
		if(event->accessibility.action!=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
			errno=ENOTSUP;
			return -1;
		}
		result=text_editor_activate_control(editor,target);
		if(result<0&&!editor->status_code)return -1;
		text_editor_accessibility_focus_after_action(
			accessibility,editor,TEXT_EDITOR_ACCESSIBILITY_DOCUMENT_ID
		);
		editor->focused=true;
		return result<0?1:result?:1;
	}
	if(id<TEXT_EDITOR_ACCESSIBILITY_TOOLBAR_BASE||
		id>=TEXT_EDITOR_ACCESSIBILITY_TOOLBAR_BASE+
			text_editor_toolbar_control_count()){
		errno=ENOENT;
		return -1;
	}
	index=(size_t)(id-TEXT_EDITOR_ACCESSIBILITY_TOOLBAR_BASE);
	if(!text_editor_toolbar_control_enabled(editor,index)){
		errno=EACCES;
		return -1;
	}
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
		accessibility->focused_id=id,editor->focused=true;
		return 1;
	}
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
		result=text_editor_activate_control(
			editor,(text_editor_pointer_target)(TEXT_EDITOR_POINTER_TOOLBAR_BASE+index)
		);
		if(result<0&&!editor->status_code)return -1;
		text_editor_accessibility_focus_after_action(accessibility,editor,id);
		editor->focused=true;
		return result<0?1:result?:1;
	}
	errno=ENOTSUP;
	return -1;
}
