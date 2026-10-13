/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../image-viewer-private.h"
#include<string.h>

#define RENDER_WIDTH 360U
#define RENDER_HEIGHT 220U

static uint8_t render_pixels[RENDER_WIDTH*RENDER_HEIGHT*4U];
static gui_image_viewer render_viewer;
static gui_canvas render_canvas;
static gui_theme render_theme;

static bool rect_equal(const gui_rect*first,const gui_rect*second){
	return first->x==second->x&&first->y==second->y&&
		first->width==second->width&&first->height==second->height;
}

static int render_fixture(
	gui_image_viewer*viewer,gui_canvas*canvas,gui_theme*theme,
	const gui_rect*frame
){
	gui_theme_default(theme);
	if(gui_image_viewer_init(viewer,NULL,NULL)<0||gui_canvas_init(
		canvas,render_pixels,sizeof(render_pixels),RENDER_WIDTH,RENDER_HEIGHT,
		RENDER_WIDTH*4U,GUI_PIXEL_ARGB8888
	)<0||gui_image_viewer_image_allocate(
		&viewer->image,3,2,GUI_IMAGE_VIEWER_FORMAT_PPM
	)<0)return -1;
	viewer->zoom_mode=GUI_IMAGE_VIEWER_ZOOM_ACTUAL;
	viewer->image.pixels[0]=GUI_COLOR(255,0,0,255);
	viewer->image.pixels[1]=GUI_COLOR(0,255,0,255);
	viewer->image.pixels[2]=GUI_COLOR(0,0,255,255);
	viewer->image.pixels[3]=GUI_COLOR(255,255,0,255);
	viewer->image.pixels[4]=GUI_COLOR(255,0,255,255);
	viewer->image.pixels[5]=GUI_COLOR(0,255,255,255);
	return gui_canvas_clear(canvas,GUI_COLOR(1,2,3,255))<0||
		gui_image_viewer_render(
			viewer,canvas,frame,gui_font_builtin(),theme
		)<0?-1:0;
}

static void test_render_orientation(void){
	gui_rect frame={10,12,320,180};
	gui_image_viewer*viewer=&render_viewer;
	gui_canvas*canvas=&render_canvas;
	gui_theme*theme=&render_theme;
	image_viewer_layout layout;
	image_viewer_geometry geometry;
	gui_color color;
	image_viewer_test_check(render_fixture(
		viewer,canvas,theme,&frame
	)==0,"viewer renders a complete framed application surface");
	image_viewer_layout_compute(&layout,frame.width,frame.height);
	image_viewer_geometry_compute(
		viewer,layout.content.width,layout.content.height,&geometry
	);
	image_viewer_test_check(gui_canvas_get_pixel(
		canvas,frame.x+layout.content.x+(int32_t)geometry.x,
		frame.y+layout.content.y+(int32_t)geometry.y,&color
	)==0&&image_viewer_test_color(color,255,0,0,255),
		"unrotated rendering places the source top-left pixel at image origin");
	viewer->rotation=90;
	image_viewer_test_check(gui_image_viewer_render(
		viewer,canvas,&frame,gui_font_builtin(),theme
	)==0&&image_viewer_geometry_compute(
		viewer,layout.content.width,layout.content.height,&geometry
	)==0&&gui_canvas_get_pixel(
		canvas,frame.x+layout.content.x+(int32_t)geometry.x,
		frame.y+layout.content.y+(int32_t)geometry.y,&color
	)==0&&image_viewer_test_color(color,255,255,0,255),
		"clockwise rendering maps the source bottom-left pixel to rotated top-left");
	gui_image_viewer_destroy(viewer);
}

static void test_render_clip_and_damage(void){
	gui_rect frame={10,12,320,180},clip={160,70,8,8},restored;
	gui_image_viewer*viewer=&render_viewer;
	gui_canvas*canvas=&render_canvas;
	gui_theme*theme=&render_theme;
	gui_color outside;
	image_viewer_test_check(render_fixture(
		viewer,canvas,theme,&frame
	)==0,"clip fixture renders its initial frame");
	gui_canvas_clear(canvas,GUI_COLOR(1,2,3,255));
	(void)gui_canvas_take_damage(canvas,NULL);
	gui_canvas_set_clip(canvas,&clip);
	image_viewer_test_check(gui_image_viewer_render(
		viewer,canvas,&frame,gui_font_builtin(),theme
	)==0&&gui_canvas_get_clip(canvas,&restored)==0&&rect_equal(&restored,&clip)&&
		gui_canvas_get_pixel(canvas,frame.x,frame.y,&outside)==0&&
		image_viewer_test_color(outside,1,2,3,255),
		"rendering honors and restores a caller-provided narrow clip");
	image_viewer_test_check(gui_canvas_take_damage(canvas,&restored)&&
		restored.x>=clip.x&&restored.y>=clip.y&&
		(int64_t)restored.x+restored.width<=(int64_t)clip.x+clip.width&&
		(int64_t)restored.y+restored.height<=(int64_t)clip.y+clip.height,
		"render damage remains bounded by the active clip");
	gui_image_viewer_destroy(viewer);
}

static void test_render_open_dialog(void){
	gui_rect frame={10,12,320,180};
	gui_image_viewer*viewer=&render_viewer;
	gui_canvas*canvas=&render_canvas;
	gui_theme*theme=&render_theme;
	image_viewer_layout layout;
	gui_color color;
	image_viewer_test_check(render_fixture(
		viewer,canvas,theme,&frame
	)==0&&gui_image_viewer_dispatch(
		viewer,GUI_IMAGE_VIEWER_ACTION_OPEN,frame.width,frame.height
	)>0&&gui_text_edit_set_text(
		&viewer->prompt,"/pictures/a-very-long-image-name.ppm",36
	)==0&&gui_text_edit_set_selection(&viewer->prompt,10,36)==0&&
		gui_image_viewer_render(
			viewer,canvas,&frame,gui_font_builtin(),theme
		)==0,"the open dialog renders long selected path text without escaping its frame");
	image_viewer_layout_compute(&layout,frame.width,frame.height);
	/* The dialog has rounded corners, so its border is sampled mid-edge. */
	image_viewer_test_check(layout.dialog_field.height>0&&
		image_viewer_dialog_hit(
			&layout,layout.dialog_open.x+1,layout.dialog_open.y+1
		)==IMAGE_VIEWER_POINTER_DIALOG_OPEN&&gui_canvas_get_pixel(
			canvas,frame.x+layout.dialog.x+(int32_t)(layout.dialog.width/2U),
			frame.y+layout.dialog.y,&color
		)==0&&image_viewer_test_color(
			color,theme->border.red,theme->border.green,theme->border.blue,
			theme->border.alpha
		),
		"dialog layout exposes bounded field and button hit regions with a drawn border");
	gui_image_viewer_destroy(viewer);
}

static void test_render_validation(void){
	gui_image_viewer*viewer=&render_viewer;
	gui_canvas*canvas=&render_canvas;
	gui_theme*theme=&render_theme;
	gui_rect too_small={0,0,199,100};
	gui_image_viewer_init(viewer,NULL,NULL);
	gui_theme_default(theme);
	image_viewer_test_check(gui_canvas_init(
		canvas,render_pixels,sizeof(render_pixels),RENDER_WIDTH,RENDER_HEIGHT,
		RENDER_WIDTH*4U,GUI_PIXEL_ARGB8888
	)==0&&gui_image_viewer_render(
		viewer,canvas,&too_small,gui_font_builtin(),theme
	)<0,"rendering rejects frames below the interaction layout minimum");
	gui_image_viewer_destroy(viewer);
}

void image_viewer_render_selftest(void){
	test_render_orientation();
	test_render_clip_and_damage();
	test_render_open_dialog();
	test_render_validation();
}
