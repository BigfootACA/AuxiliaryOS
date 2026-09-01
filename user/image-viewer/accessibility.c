/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<gui/i18n.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

static const char*const image_viewer_accessibility_toolbar_names[]={
	"Previous","Next","Zoom out","Zoom in","Fit","Actual size","Rotate","Open",
};

static const gui_image_viewer_action image_viewer_accessibility_toolbar_actions[]={
	GUI_IMAGE_VIEWER_ACTION_PREVIOUS,
	GUI_IMAGE_VIEWER_ACTION_NEXT,
	GUI_IMAGE_VIEWER_ACTION_ZOOM_OUT,
	GUI_IMAGE_VIEWER_ACTION_ZOOM_IN,
	GUI_IMAGE_VIEWER_ACTION_FIT,
	GUI_IMAGE_VIEWER_ACTION_ACTUAL,
	GUI_IMAGE_VIEWER_ACTION_ROTATE_CLOCKWISE,
	GUI_IMAGE_VIEWER_ACTION_OPEN,
};

static const char*image_viewer_accessibility_name(
	const gui_image_viewer*viewer
){
	const char*path,*slash;
	if(!viewer||!viewer->path[0])return gui_i18n_tr("No image");
	path=viewer->path;
	slash=strrchr(path,'/');
	return slash&&slash[1]?slash+1:path;
}

static int image_viewer_accessibility_add(
	image_viewer_accessibility*accessibility,
	const gui_accessibility_node*node
){
	return gui_accessibility_upsert(&accessibility->tree,node);
}

static void image_viewer_accessibility_sync_focus(
	image_viewer_accessibility*accessibility,const gui_image_viewer*viewer
){
	bool dialog_focus=accessibility->focused_id>=IMAGE_VIEWER_ACCESSIBILITY_DIALOG_ID&&
		accessibility->focused_id<=IMAGE_VIEWER_ACCESSIBILITY_DIALOG_CANCEL_ID;
	if(viewer->open_dialog){
		if(!dialog_focus||accessibility->focused_id==IMAGE_VIEWER_ACCESSIBILITY_DIALOG_ID)
			accessibility->focused_id=IMAGE_VIEWER_ACCESSIBILITY_PROMPT_ID;
	}else if(dialog_focus)accessibility->focused_id=IMAGE_VIEWER_ACCESSIBILITY_IMAGE_ID;
}

static int image_viewer_accessibility_add_dialog_button(
	image_viewer_accessibility*accessibility,uint64_t id,
	const gui_rect*frame,const char*label
){
	gui_accessibility_node node={
		.id=id,
		.parent_id=IMAGE_VIEWER_ACCESSIBILITY_DIALOG_ID,
		.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
		.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
		.frame=*frame,
		.name=gui_i18n_tr(label),
		.name_length=strlen(gui_i18n_tr(label)),
	};
	if(accessibility->focused_id==id)
		node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
	return image_viewer_accessibility_add(accessibility,&node);
}

static uint32_t image_viewer_accessibility_button_state(
	const gui_image_viewer*viewer,size_t index
){
	if((index==4&&viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_FIT)||
		(index==5&&viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_ACTUAL))
		return GUI_ACCESSIBILITY_STATE_SELECTED|
			(viewer->open_dialog?GUI_ACCESSIBILITY_STATE_DISABLED:0);
	return viewer->open_dialog?GUI_ACCESSIBILITY_STATE_DISABLED:0;
}

int image_viewer_accessibility_init(
	image_viewer_accessibility*accessibility
){
	if(!accessibility){errno=EINVAL;return -1;}
	memset(accessibility,0,sizeof(*accessibility));
	accessibility->focused_id=GUI_ACCESSIBILITY_ID_NONE;
	return 0;
}

void image_viewer_accessibility_destroy(
	image_viewer_accessibility*accessibility
){
	if(!accessibility)return;
	accessibility->focused_id=GUI_ACCESSIBILITY_ID_NONE;
	accessibility->tree=(gui_accessibility_tree){0};
}

int image_viewer_accessibility_build(
	image_viewer_accessibility*accessibility,
	const gui_image_viewer*viewer,uint32_t width,uint32_t height
){
	image_viewer_layout layout;
	gui_accessibility_node node;
	const char*name;
	int length;
	if(!accessibility||!viewer||!width||!height){errno=EINVAL;return -1;}
	if(image_viewer_layout_compute(&layout,width,height)<0)return -1;
	if(gui_accessibility_tree_init(
		&accessibility->tree,accessibility->nodes,
		IMAGE_VIEWER_ACCESSIBILITY_NODE_CAPACITY
	)<0)return -1;
	image_viewer_accessibility_sync_focus(accessibility,viewer);
	name=image_viewer_accessibility_name(viewer);
	if(viewer->image.pixels)length=snprintf(
		accessibility->image_value,sizeof(accessibility->image_value),
		"%ux%u %s",viewer->image.width,viewer->image.height,
		gui_image_viewer_format_name(viewer->image.format)
	);
	else length=snprintf(
		accessibility->image_value,sizeof(accessibility->image_value),"%s",
		gui_i18n_tr("No image")
	);
	if(length<0)accessibility->image_value[0]='\0';
	else if((size_t)length>=sizeof(accessibility->image_value))
		accessibility->image_value[sizeof(accessibility->image_value)-1]='\0';
	node=(gui_accessibility_node){
		.id=IMAGE_VIEWER_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_APPLICATION,
		.frame=(gui_rect){0,0,width,height},
		.name=gui_i18n_tr("Image Viewer"),
		.name_length=strlen(gui_i18n_tr("Image Viewer")),
	};
	if(image_viewer_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=IMAGE_VIEWER_ACCESSIBILITY_WINDOW_ID,
		.parent_id=IMAGE_VIEWER_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_WINDOW,
		.frame=(gui_rect){0,0,width,height},
		.name=gui_i18n_tr("Image Viewer"),
		.name_length=strlen(gui_i18n_tr("Image Viewer")),
	};
	if(image_viewer_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_ID,
		.parent_id=IMAGE_VIEWER_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_GROUP,
		.frame=layout.toolbar,
		.name=gui_i18n_tr("Image actions"),
		.name_length=strlen(gui_i18n_tr("Image actions")),
	};
	if(image_viewer_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=IMAGE_VIEWER_ACCESSIBILITY_PATH_ID,
		.parent_id=IMAGE_VIEWER_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_LABEL,
		.state=GUI_ACCESSIBILITY_STATE_READ_ONLY,
		.frame=layout.status,
		.name=gui_i18n_tr("File"),
		.name_length=strlen(gui_i18n_tr("File")),
		.value=viewer->path[0]?viewer->path:name,
		.value_length=strlen(viewer->path[0]?viewer->path:name),
	};
	if(image_viewer_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=IMAGE_VIEWER_ACCESSIBILITY_IMAGE_ID,
		.parent_id=IMAGE_VIEWER_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_IMAGE,
		.state=GUI_ACCESSIBILITY_STATE_READ_ONLY|(viewer->open_dialog?
			GUI_ACCESSIBILITY_STATE_DISABLED:0),
		.actions=viewer->open_dialog?0:
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS),
		.frame=layout.content,
		.name=gui_i18n_tr("Image"),
		.name_length=strlen(gui_i18n_tr("Image")),
		.value=accessibility->image_value,
		.value_length=strlen(accessibility->image_value),
		.description=gui_i18n_tr(viewer->status),
		.description_length=strlen(gui_i18n_tr(viewer->status)),
	};
	if(accessibility->focused_id==node.id)
		node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
	if(image_viewer_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=IMAGE_VIEWER_ACCESSIBILITY_STATUS_ID,
		.parent_id=IMAGE_VIEWER_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_LABEL,
		.state=GUI_ACCESSIBILITY_STATE_READ_ONLY,
		.frame=layout.status,
		.name=gui_i18n_tr("Status"),
		.name_length=strlen(gui_i18n_tr("Status")),
		.value=gui_i18n_tr(viewer->status),
		.value_length=strlen(gui_i18n_tr(viewer->status)),
	};
	if(image_viewer_accessibility_add(accessibility,&node)<0)return -1;
	for(size_t index=0;index<sizeof(image_viewer_accessibility_toolbar_actions)/
		sizeof(image_viewer_accessibility_toolbar_actions[0]);index++){
		node=(gui_accessibility_node){
			.id=IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_BASE+index,
			.parent_id=IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_ID,
			.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
			.state=image_viewer_accessibility_button_state(viewer,index),
			.actions=viewer->open_dialog?0:
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
			.frame=layout.buttons[index],
			.name=gui_i18n_tr(image_viewer_accessibility_toolbar_names[index]),
			.name_length=strlen(gui_i18n_tr(image_viewer_accessibility_toolbar_names[index])),
		};
		if(accessibility->focused_id==node.id)
			node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
		if(image_viewer_accessibility_add(accessibility,&node)<0)return -1;
	}
	if(viewer->open_dialog){
		node=(gui_accessibility_node){
			.id=IMAGE_VIEWER_ACCESSIBILITY_DIALOG_ID,
			.parent_id=IMAGE_VIEWER_ACCESSIBILITY_WINDOW_ID,
			.role=GUI_ACCESSIBILITY_ROLE_DIALOG,
			.frame=layout.dialog,
			.name=gui_i18n_tr("Open image"),
			.name_length=strlen(gui_i18n_tr("Open image")),
		};
		if(image_viewer_accessibility_add(accessibility,&node)<0)return -1;
		node=(gui_accessibility_node){
			.id=IMAGE_VIEWER_ACCESSIBILITY_PROMPT_ID,
			.parent_id=IMAGE_VIEWER_ACCESSIBILITY_DIALOG_ID,
			.role=GUI_ACCESSIBILITY_ROLE_TEXT_FIELD,
			.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS),
			.frame=layout.dialog_field,
			.name=gui_i18n_tr("File"),
			.name_length=strlen(gui_i18n_tr("File")),
			.value=viewer->prompt.text,
			.value_length=viewer->prompt.length,
		};
		if(accessibility->focused_id==node.id)
			node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
		if(image_viewer_accessibility_add(accessibility,&node)<0||
			image_viewer_accessibility_add_dialog_button(
				accessibility,IMAGE_VIEWER_ACCESSIBILITY_DIALOG_CANCEL_ID,
				&layout.dialog_cancel,"Cancel"
			)<0||image_viewer_accessibility_add_dialog_button(
				accessibility,IMAGE_VIEWER_ACCESSIBILITY_DIALOG_OPEN_ID,
				&layout.dialog_open,"Open"
			)<0)return -1;
	}
	return 0;
}

int image_viewer_accessibility_publish(
	image_viewer_accessibility*accessibility,
	const gui_image_viewer*viewer,gui_window_client*client,
	uint32_t width,uint32_t height
){
	uint64_t generation;
	if(!accessibility||!viewer||!client){errno=EINVAL;return -1;}
	if(!(client->caps.features&WINDOW_FEATURE_ACCESSIBILITY))return 0;
	if(image_viewer_accessibility_build(accessibility,viewer,width,height)<0)return -1;
	return gui_window_client_accessibility_set(
		client,&accessibility->tree,&generation
	);
}

int image_viewer_accessibility_handle_event(
	image_viewer_accessibility*accessibility,gui_image_viewer*viewer,
	const struct window_event*event,uint32_t width,uint32_t height
){
	uint64_t id;
	size_t index;
	int result;
	if(!accessibility||!viewer||!event){errno=EINVAL;return -1;}
	if(event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION)return 0;
	if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	id=event->accessibility.node_id;
	if(id>=IMAGE_VIEWER_ACCESSIBILITY_DIALOG_ID&&
		id<=IMAGE_VIEWER_ACCESSIBILITY_DIALOG_CANCEL_ID){
		if(!viewer->open_dialog){errno=ENOENT;return -1;}
		if(id==IMAGE_VIEWER_ACCESSIBILITY_DIALOG_ID){errno=ENOTSUP;return -1;}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			accessibility->focused_id=id,viewer->focused=true;
			return 1;
		}
		if(event->accessibility.action!=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE||
			id==IMAGE_VIEWER_ACCESSIBILITY_PROMPT_ID){errno=ENOTSUP;return -1;}
		if(id==IMAGE_VIEWER_ACCESSIBILITY_DIALOG_OPEN_ID)
			result=image_viewer_submit_open(viewer);
		else result=gui_image_viewer_dispatch(
			viewer,GUI_IMAGE_VIEWER_ACTION_CANCEL,width,height
		);
		if(result<0)return viewer->status_code?1:-1;
		accessibility->focused_id=viewer->open_dialog?
			IMAGE_VIEWER_ACCESSIBILITY_PROMPT_ID:IMAGE_VIEWER_ACCESSIBILITY_IMAGE_ID;
		viewer->focused=true;
		return result?:1;
	}
	if(id==IMAGE_VIEWER_ACCESSIBILITY_IMAGE_ID){
		if(viewer->open_dialog){errno=EACCES;return -1;}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			accessibility->focused_id=id,viewer->focused=true;
			return 1;
		}
		errno=ENOTSUP;
		return -1;
	}
	if(id<IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_BASE||
		id>=IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_BASE+
			sizeof(image_viewer_accessibility_toolbar_actions)/
			sizeof(image_viewer_accessibility_toolbar_actions[0])){
		errno=ENOENT;
		return -1;
	}
	index=(size_t)(id-IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_BASE);
	if(viewer->open_dialog){errno=EACCES;return -1;}
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
		accessibility->focused_id=id,viewer->focused=true;
		return 1;
	}
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
		result=gui_image_viewer_dispatch(
			viewer,image_viewer_accessibility_toolbar_actions[index],width,height
		);
		if(result<0)return -1;
		accessibility->focused_id=viewer->open_dialog?
			IMAGE_VIEWER_ACCESSIBILITY_PROMPT_ID:id;
		viewer->focused=true;
		return result?:1;
	}
	errno=ENOTSUP;
	return -1;
}
