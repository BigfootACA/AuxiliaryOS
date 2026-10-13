/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../image-viewer-private.h"
#include<errno.h>
#include<limits.h>
#include<string.h>

#define MODEL_MANY_PATHS 5000U

static const uint8_t model_image[]={
	'P','6','\n','2',' ','1','\n','2','5','5','\n',255,0,0,0,255,0,
};
static const char*model_many_paths[MODEL_MANY_PATHS];
static image_viewer_test_backend model_backend;
static gui_image_viewer model_viewer;

static void test_transactional_open(void){
	const char*paths[]={"first.ppm","second.ppm"};
	image_viewer_test_backend*backend=&model_backend;
	gui_image_viewer*viewer=&model_viewer;
	gui_color*visible;
	*backend=(image_viewer_test_backend){
		.data=model_image,
		.length=sizeof(model_image),
	};
	image_viewer_test_check(gui_image_viewer_init(
		viewer,&image_viewer_test_backend_ops,backend
	)==0&&gui_image_viewer_set_files(viewer,paths,2,0)==0&&
		gui_image_viewer_load_current(viewer)>0,
		"transactional open fixture loads its initial image and navigation list");
	visible=viewer->image.pixels;
	backend->error=EACCES,backend->error_path="denied.ppm";
	errno=0;
	image_viewer_test_check(gui_image_viewer_open_path(viewer,"denied.ppm")<0&&
		errno==EACCES&&viewer->image.pixels==visible&&viewer->path_count==2&&
		viewer->current==0&&!strcmp(viewer->path,"first.ppm")&&
		!strcmp(viewer->paths[1],"second.ppm"),
		"a failed direct open preserves the visible image and complete navigation state");
	backend->error=0,viewer->rotation=270;
	image_viewer_test_check(gui_image_viewer_open_path(viewer,"opened.ppm")>0&&
		viewer->path_count==1&&viewer->current==0&&viewer->rotation==270&&
		!strcmp(viewer->path,"opened.ppm")&&
		!strcmp(viewer->paths[0],"opened.ppm")&&viewer->image.pixels,
		"a successful direct open atomically installs one owned path and preserves view state");
	visible=viewer->image.pixels;
	errno=0;
	image_viewer_test_check(gui_image_viewer_open_path(viewer,"")<0&&
		errno==EINVAL&&viewer->image.pixels==visible&&viewer->path_count==1&&
		!strcmp(viewer->path,"opened.ppm"),
		"invalid direct-open input reports an error without discarding the loaded image");
	image_viewer_test_check(gui_image_viewer_dispatch(
		viewer,GUI_IMAGE_VIEWER_ACTION_OPEN,640,400
	)>0&&viewer->open_dialog&&!strcmp(viewer->prompt.text,"opened.ppm"),
		"the Open action starts a path prompt initialized from the current image");
	backend->error=EACCES,backend->error_path="denied.ppm";
	gui_text_edit_set_text(&viewer->prompt,"denied.ppm",10);
	visible=viewer->image.pixels;
	image_viewer_test_check(image_viewer_submit_open(viewer)<0&&viewer->open_dialog&&
		viewer->image.pixels==visible&&!strcmp(viewer->path,"opened.ppm"),
		"a failed prompt submission remains recoverable without replacing the image");
	backend->error=0;
	gui_text_edit_set_text(&viewer->prompt,"dialog.ppm",10);
	image_viewer_test_check(image_viewer_submit_open(viewer)>0&&!viewer->open_dialog&&
		!strcmp(viewer->path,"dialog.ppm"),
		"a successful prompt submission closes the dialog and installs the image");
	gui_image_viewer_destroy(viewer);
}

static void test_file_model(void){
	const char*paths[]={"first.ppm","broken.ppm","third.ppm"};
	image_viewer_test_backend*backend=&model_backend;
	gui_image_viewer*viewer=&model_viewer;
	*backend=(image_viewer_test_backend){
		.data=model_image,
		.length=sizeof(model_image),
	};
	gui_color*loaded;
	image_viewer_test_check(gui_image_viewer_init(
		viewer,&image_viewer_test_backend_ops,backend
	)==0,"viewer initializes with an injected backend");
	image_viewer_test_check(gui_image_viewer_set_files(
		viewer,paths,3,0
	)==0&&!strcmp(viewer->paths[0],paths[0])&&viewer->paths[0]!=paths[0],
		"file selection stores an owned path list");
	image_viewer_test_check(gui_image_viewer_load_current(viewer)>0&&
		backend->loads==1&&!strcmp(backend->path,"first.ppm")&&viewer->image.width==2&&
		viewer->current==0,"current image loads through the injected backend");
	loaded=viewer->image.pixels;
	backend->error=EILSEQ,backend->error_path="broken.ppm";
	errno=0;
	image_viewer_test_check(gui_image_viewer_load_index(viewer,1)<0&&
		errno==EILSEQ&&viewer->current==0&&viewer->image.pixels==loaded&&
		viewer->status_code==EILSEQ,"failed navigation preserves the visible image and index");
	image_viewer_test_check(gui_image_viewer_dispatch(
		viewer,GUI_IMAGE_VIEWER_ACTION_NEXT,640,400
	)>0&&viewer->current==2&&!strcmp(viewer->path,"third.ppm"),
		"next navigation skips an unreadable image");
	image_viewer_test_check(gui_image_viewer_dispatch(
		viewer,GUI_IMAGE_VIEWER_ACTION_PREVIOUS,640,400
	)>0&&viewer->current==0,"previous navigation skips an unreadable image");
	loaded=viewer->image.pixels;
	backend->error=EACCES,backend->error_path=NULL;
	errno=0;
	image_viewer_test_check(gui_image_viewer_dispatch(
		viewer,GUI_IMAGE_VIEWER_ACTION_NEXT,640,400
	)<0&&errno==EACCES&&viewer->current==0&&viewer->image.pixels==loaded&&
		backend->loads==8,"navigation stops after every other file fails once");
	backend->error=ENOMEM;
	errno=0;
	image_viewer_test_check(gui_image_viewer_dispatch(
		viewer,GUI_IMAGE_VIEWER_ACTION_NEXT,640,400
	)<0&&errno==ENOMEM&&viewer->current==0&&viewer->image.pixels==loaded&&
		backend->loads==9,"navigation returns resource failures without scanning the list");
	backend->error=0;
	image_viewer_test_check(gui_image_viewer_dispatch(
		viewer,GUI_IMAGE_VIEWER_ACTION_LAST,640,400
	)>0&&viewer->current==2&&gui_image_viewer_dispatch(
		viewer,GUI_IMAGE_VIEWER_ACTION_FIRST,640,400
	)>0&&viewer->current==0,"first and last navigation select their bounded endpoints");
	gui_image_viewer_destroy(viewer);
}

static void test_geometry_and_actions(void){
	gui_image_viewer*viewer=&model_viewer;
	image_viewer_geometry geometry;
	image_viewer_layout layout;
	image_viewer_test_check(gui_image_viewer_init(viewer,NULL,NULL)==0&&
		gui_image_viewer_image_allocate(
			&viewer->image,400,200,GUI_IMAGE_VIEWER_FORMAT_PPM
		)==0,"geometry fixture allocates a bounded image");
	/*
	 * The fit is checked as a property rather than a pixel count, so the
	 * chrome is free to change height with the display density.
	 */
	image_viewer_test_check(image_viewer_layout_compute(&layout,640,400)==0&&
		image_viewer_geometry_compute(
			viewer,layout.content.width,layout.content.height,&geometry
		)==0&&geometry.source_width==400&&geometry.source_height==200&&
		geometry.width<=layout.content.width&&
		geometry.height<=layout.content.height&&
		geometry.width==(uint64_t)400*geometry.zoom_milli/1000U&&
		geometry.height==(uint64_t)200*geometry.zoom_milli/1000U&&
		(geometry.width==layout.content.width||
		geometry.height==layout.content.height),
		"fit geometry preserves aspect ratio inside the content viewport");
	image_viewer_test_check(gui_image_viewer_dispatch(
		viewer,GUI_IMAGE_VIEWER_ACTION_ROTATE_CLOCKWISE,640,400
	)>0&&viewer->rotation==90&&image_viewer_geometry_compute(
		viewer,layout.content.width,layout.content.height,&geometry
	)==0&&geometry.source_width==200&&geometry.source_height==400&&
		geometry.height<=layout.content.height,"rotation swaps effective source dimensions and refits");
	image_viewer_test_check(gui_image_viewer_dispatch(
		viewer,GUI_IMAGE_VIEWER_ACTION_ACTUAL,640,400
	)>0&&viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_ACTUAL&&viewer->zoom_milli==1000,
		"actual-size action selects one-to-one rendering");
	image_viewer_test_check(gui_image_viewer_set_zoom(
		viewer,GUI_IMAGE_VIEWER_ZOOM_MAX+1U,640,400
	)>0&&viewer->zoom_mode==GUI_IMAGE_VIEWER_ZOOM_CUSTOM&&
		viewer->zoom_milli==GUI_IMAGE_VIEWER_ZOOM_MAX,
		"arbitrary zoom selects custom mode and clamps to the public maximum");
	image_viewer_test_check(gui_image_viewer_pan(
		viewer,INT64_MAX,INT64_MIN,640,400
	)>0&&viewer->pan_x>0&&viewer->pan_y<0,
		"panning saturates arithmetic and clamps both axes to the scaled image");
	image_viewer_test_check(gui_image_viewer_dispatch(
		viewer,GUI_IMAGE_VIEWER_ACTION_ZOOM_IN,640,400
	)==0&&viewer->zoom_milli==GUI_IMAGE_VIEWER_ZOOM_MAX,
		"zoom-in is a no-op at the configured maximum");
	image_viewer_test_check(gui_image_viewer_set_zoom(viewer,0,640,400)>0&&
		viewer->zoom_milli==GUI_IMAGE_VIEWER_ZOOM_MIN&&
		viewer->pan_x==0&&viewer->pan_y==0,
		"arbitrary zoom clamps to the public minimum and revalidates pan");
	image_viewer_test_check(gui_image_viewer_dispatch(
		viewer,GUI_IMAGE_VIEWER_ACTION_ZOOM_OUT,640,400
	)==0&&viewer->zoom_milli==GUI_IMAGE_VIEWER_ZOOM_MIN,
		"zoom-out is a no-op at the configured minimum");
	image_viewer_test_check(gui_image_viewer_dispatch(
		viewer,GUI_IMAGE_VIEWER_ACTION_QUIT,640,400
	)>0&&viewer->quit_requested,"quit action records event-loop termination");
	gui_image_viewer_destroy(viewer);
}

static void test_model_bounds(void){
	gui_image_viewer*viewer=&model_viewer;
	const char*empty="";
	errno=0;
	image_viewer_test_check(gui_image_viewer_init(viewer,NULL,NULL)==0,
		"bounded model fixture initializes");
	image_viewer_test_check(gui_image_viewer_set_files(
		viewer,&empty,1,0
	)<0&&errno==EINVAL,"file selection rejects empty pathnames");
	for(size_t index=0;index<MODEL_MANY_PATHS;index++)model_many_paths[index]="image.ppm";
	image_viewer_test_check(gui_image_viewer_set_files(
		viewer,model_many_paths,MODEL_MANY_PATHS,MODEL_MANY_PATHS-1
	)==0&&viewer->path_count==MODEL_MANY_PATHS&&
		viewer->current==MODEL_MANY_PATHS-1&&viewer->paths[0]!=model_many_paths[0]&&
		!strcmp(viewer->paths[MODEL_MANY_PATHS-1],"image.ppm"),
		"file selection owns lists beyond its former fixed count limit");
	errno=0;
	image_viewer_test_check(gui_image_viewer_set_files(
		viewer,&empty,SIZE_MAX/sizeof(char*)+1U,0
	)<0&&errno==EOVERFLOW&&viewer->path_count==MODEL_MANY_PATHS,
		"file selection rejects pointer-array overflow without replacing its list");
	errno=0;
	image_viewer_test_check(gui_image_viewer_pan(viewer,1,1,0,400)<0&&
		errno==EINVAL,"panning rejects an invalid viewport");
	errno=0;
	image_viewer_test_check(gui_image_viewer_set_zoom(viewer,1000,640,0)<0&&
		errno==EINVAL,"arbitrary zoom rejects an invalid viewport");
	gui_image_viewer_destroy(viewer);
}

void image_viewer_model_selftest(void){
	test_transactional_open();
	test_file_model();
	test_geometry_and_actions();
	test_model_bounds();
}
