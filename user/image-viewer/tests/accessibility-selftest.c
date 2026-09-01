/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../image-viewer-private.h"
#include<errno.h>
#include<string.h>

static const uint8_t accessibility_image[]={
	'P','6','\n','2',' ','1','\n','2','5','5','\n',255,0,0,0,255,0,
};

static image_viewer_test_backend accessibility_backend;
static gui_image_viewer accessibility_viewer;

static void accessibility_setup(void){
	const char*paths[]={"/pictures/sample.ppm","/pictures/other.ppm"};
	accessibility_backend=(image_viewer_test_backend){
		.data=accessibility_image,
		.length=sizeof(accessibility_image),
	};
	image_viewer_test_check(gui_image_viewer_init(
		&accessibility_viewer,&image_viewer_test_backend_ops,
		&accessibility_backend
	)==0&&gui_image_viewer_set_files(
		&accessibility_viewer,paths,2,0
	)==0&&gui_image_viewer_load_current(&accessibility_viewer)>0,
		"accessibility fixture loads an image and a navigation peer");
}

static struct window_event accessibility_event(
	uint64_t node_id,uint32_t action
){
	return (struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={
			.node_id=node_id,
			.action=action,
		},
	};
}

static void test_accessibility_tree(void){
	image_viewer_accessibility accessibility;
	const gui_accessibility_node*image;
	const gui_accessibility_node*path;
	const gui_accessibility_node*open;
	image_viewer_test_check(image_viewer_accessibility_init(&accessibility)==0&&
		image_viewer_accessibility_build(
			&accessibility,&accessibility_viewer,640,400
		)==0&&accessibility.tree.count==14,
		"accessibility publishes the complete image viewer hierarchy");
	image=gui_accessibility_find(
		&accessibility.tree,IMAGE_VIEWER_ACCESSIBILITY_IMAGE_ID
	);
	path=gui_accessibility_find(
		&accessibility.tree,IMAGE_VIEWER_ACCESSIBILITY_PATH_ID
	);
	open=gui_accessibility_find(
		&accessibility.tree,IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_BASE+7
	);
	image_viewer_test_check(image&&image->role==GUI_ACCESSIBILITY_ROLE_IMAGE&&
		image->value&&strstr(image->value,"2x1")&&path&&path->value&&
		!strcmp(path->value,"/pictures/sample.ppm")&&open&&
		open->role==GUI_ACCESSIBILITY_ROLE_BUTTON&&open->name&&
		!strcmp(open->name,"Open"),
		"image, file, and Open nodes expose the viewer content and toolbar action");
	image_viewer_accessibility_destroy(&accessibility);
}

static void test_accessibility_actions(void){
	image_viewer_accessibility accessibility;
	struct window_event event;
	const gui_accessibility_node*dialog,*prompt,*image;
	gui_color*visible;
	image_viewer_test_check(image_viewer_accessibility_init(&accessibility)==0&&
		image_viewer_accessibility_build(
			&accessibility,&accessibility_viewer,640,400
		)==0,
		"accessibility action fixture builds its semantic tree");
	event=accessibility_event(
		IMAGE_VIEWER_ACCESSIBILITY_IMAGE_ID,
		WINDOW_ACCESSIBILITY_ACTION_FOCUS
	);
	image_viewer_test_check(image_viewer_accessibility_handle_event(
		&accessibility,&accessibility_viewer,&event,640,400
	)>0&&accessibility.focused_id==IMAGE_VIEWER_ACCESSIBILITY_IMAGE_ID,
		"focusing the image records the semantic focus target");
	event=accessibility_event(
		IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_BASE+3,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE
	);
	image_viewer_test_check(image_viewer_accessibility_handle_event(
		&accessibility,&accessibility_viewer,&event,640,400
	)>0&&accessibility.focused_id==IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_BASE+3&&
		accessibility_viewer.zoom_mode==GUI_IMAGE_VIEWER_ZOOM_CUSTOM,
		"activating Zoom in reuses the viewer dispatch path");
	event=accessibility_event(
		IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_BASE+6,
		WINDOW_ACCESSIBILITY_ACTION_FOCUS
	);
	image_viewer_test_check(image_viewer_accessibility_handle_event(
		&accessibility,&accessibility_viewer,&event,640,400
	)>0&&accessibility.focused_id==IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_BASE+6,
		"toolbar focus actions select their individual controls");
	event=accessibility_event(
		IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_BASE+7,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE
	);
	image_viewer_test_check(image_viewer_accessibility_handle_event(
		&accessibility,&accessibility_viewer,&event,640,400
	)>0&&accessibility_viewer.open_dialog&&
		accessibility.focused_id==IMAGE_VIEWER_ACCESSIBILITY_PROMPT_ID&&
		image_viewer_accessibility_build(
			&accessibility,&accessibility_viewer,640,400
		)==0&&accessibility.tree.count==18,
		"activating Open publishes a modal dialog and transfers semantic focus");
	dialog=gui_accessibility_find(
		&accessibility.tree,IMAGE_VIEWER_ACCESSIBILITY_DIALOG_ID
	);
	prompt=gui_accessibility_find(
		&accessibility.tree,IMAGE_VIEWER_ACCESSIBILITY_PROMPT_ID
	);
	image=gui_accessibility_find(
		&accessibility.tree,IMAGE_VIEWER_ACCESSIBILITY_IMAGE_ID
	);
	image_viewer_test_check(dialog&&dialog->role==GUI_ACCESSIBILITY_ROLE_DIALOG&&
		prompt&&prompt->role==GUI_ACCESSIBILITY_ROLE_TEXT_FIELD&&
		(prompt->state&GUI_ACCESSIBILITY_STATE_FOCUSED)&&image&&
		(image->state&GUI_ACCESSIBILITY_STATE_DISABLED),
		"the modal tree exposes its field and disables the underlying image");
	visible=accessibility_viewer.image.pixels;
	accessibility_backend.error=EACCES;
	accessibility_backend.error_path="denied.ppm";
	gui_text_edit_set_text(&accessibility_viewer.prompt,"denied.ppm",10);
	event=accessibility_event(
		IMAGE_VIEWER_ACCESSIBILITY_DIALOG_OPEN_ID,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE
	);
	image_viewer_test_check(image_viewer_accessibility_handle_event(
		&accessibility,&accessibility_viewer,&event,640,400
	)>0&&accessibility_viewer.open_dialog&&
		accessibility_viewer.image.pixels==visible,
		"a failed accessible Open activation remains recoverable in the dialog");
	accessibility_backend.error=0;
	gui_text_edit_set_text(&accessibility_viewer.prompt,"accessible.ppm",14);
	image_viewer_test_check(image_viewer_accessibility_handle_event(
		&accessibility,&accessibility_viewer,&event,640,400
	)>0&&!accessibility_viewer.open_dialog&&
		!strcmp(accessibility_viewer.path,"accessible.ppm")&&
		accessibility.focused_id==IMAGE_VIEWER_ACCESSIBILITY_IMAGE_ID,
		"a successful accessible Open activation installs the image and restores focus");
	event=accessibility_event(
		IMAGE_VIEWER_ACCESSIBILITY_TOOLBAR_BASE+7,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE
	);
	image_viewer_accessibility_handle_event(
		&accessibility,&accessibility_viewer,&event,640,400
	);
	event=accessibility_event(
		IMAGE_VIEWER_ACCESSIBILITY_DIALOG_CANCEL_ID,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE
	);
	image_viewer_test_check(image_viewer_accessibility_handle_event(
		&accessibility,&accessibility_viewer,&event,640,400
	)>0&&!accessibility_viewer.open_dialog&&
		accessibility.focused_id==IMAGE_VIEWER_ACCESSIBILITY_IMAGE_ID,
		"the accessible Cancel button closes the prompt without changing the image");
	gui_image_viewer_destroy(&accessibility_viewer);
	image_viewer_accessibility_destroy(&accessibility);
}

void image_viewer_accessibility_selftest(void){
	accessibility_setup();
	test_accessibility_tree();
	test_accessibility_actions();
}
