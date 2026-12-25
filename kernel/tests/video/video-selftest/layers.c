/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "video-selftest-private.h"
#include "../../../video/window/window-private.h"
#undef TAG
#include "../../../drivers/interaction/display/core/display/display-core.h"
#undef TAG
#define TAG "video-test"
#include <kernel/task/task-api.h>
#include <kernel/time/timer.h>

static int window_update_release_worker(void*arg){
	window_compositor*compositor=arg;
	uintn_t flags;
	task_msleep(5);
	flags=spinlock_lock_irqsave(&compositor->lock);
	compositor->committing=false;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return 0;
}

static int window_content_release_worker(void*arg){
	screen*content=arg;
	uintn_t flags;
	task_msleep(5);
	flags=spinlock_lock_irqsave(&content->lock);
	content->flushing=false;
	spinlock_unlock_irqrestore(&content->lock,flags);
	return 0;
}

static int window_update_release_for_visibility_worker(void*arg){
	window_compositor*compositor=arg;
	uintn_t flags;
	task_msleep(300);
	flags=spinlock_lock_irqsave(&compositor->lock);
	compositor->updating=false;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return 0;
}

typedef struct window_warning_capture{
	unsigned update;
	unsigned flush;
}window_warning_capture;

static bool window_warning_capture_log(
	log_level level,const char*text,size_t length,void*data
){
	window_warning_capture*capture=data;
	(void)length;
	if(!capture||level!=LOG_WARNING||!text)return true;
	if(strstr(text,"window-visible: id=402 vis=0 update"))capture->update++;
	if(strstr(text,"window-visible: id=402 vis=0 flush"))capture->flush++;
	return true;
}

static __attribute__((noinline)) void test_display_row_alias(void){
	uint8_t storage[68],expected[64];
	display_layer*row_alias=NULL;
	display_test_state test={
		.modes={{
			.id=0,
			.width=4,
			.height=4,
			.stride=16,
			.buffer_length=64,
			.format=FORMAT_RGBA8888,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	display_layer_state state={.opacity=255,.visible=true,.opaque=true};
	for(size_t index=0;index<sizeof(expected);index++)
		expected[index]=(uint8_t)(index*17U+5U);
	memcpy(storage,expected,sizeof(expected));
	check(
		display_device_init(
			&test.display,&dev,storage+4,64,test.modes,1,0
		)==0&&display_layer_create_with_state(
			&dev,&row_alias,UINT32_MAX,storage,sizeof(expected),4,4,16,
			FORMAT_RGBA8888,&state
		)==0&&display_refresh(&dev)==0&&
		!memcmp(storage+4,expected,sizeof(expected)),
		"multi-row scanout aliases snapshot every source row before copying"
	);
	if(row_alias)(void)display_layer_destroy(row_alias);
	if(test.display.registered){
		(void)display_refresh(&dev);
		(void)display_device_unregister(&test.display);
	}
}

static __attribute__((noinline)) void test_display_blend_alias(void){
	uint8_t storage[387];
	screen blend_screen;
	display_layer_view blend_view={
		.info={
			.state={.opacity=128,.visible=true},
			.buffer_size=384,
			.width=128,
			.height=1,
			.stride=384,
			.format=FORMAT_RGB888,
		},
		.buffer=storage,
	};
	area blend_dirty={{0,0},{128,1}};
	uint8_t expected_first[3],expected_next[3];
	for(size_t index=0;index<sizeof(storage);index++)
		storage[index]=(uint8_t)(index*37U+11U);
	for(size_t channel=0;channel<3;channel++){
		expected_first[channel]=(uint8_t)(
			((uint32_t)storage[channel]*128U+
			(uint32_t)storage[3+channel]*127U+127U)/255U
		);
		expected_next[channel]=(uint8_t)(
			((uint32_t)storage[192+channel]*128U+
			(uint32_t)storage[195+channel]*127U+127U)/255U
		);
	}
	check(
		screen_init(
			&blend_screen,storage+3,sizeof(storage)-3,128,1,384,FORMAT_RGB888
		)==0&&display_software_blend(
			&blend_screen,&blend_view,&blend_dirty
		)==0&&!memcmp(storage+3,expected_first,sizeof(expected_first))&&
		!memcmp(storage+195,expected_next,sizeof(expected_next)),
		"transparent composition snapshots a reverse-offset source alias"
	);
}

static __attribute__((noinline)) void test_display_primary_alias(void){
	uint8_t storage[68],expected[64];
	display_layer*primary=NULL;
	screen*primary_screen=NULL;
	display_layer_state state={
		.z=INT32_MIN,
		.opacity=255,
		.visible=true,
		.opaque=true,
	};
	display_test_state test={
		.modes={{
			.id=0,
			.width=4,
			.height=4,
			.stride=16,
			.buffer_length=64,
			.format=FORMAT_RGBA8888,
			.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	for(size_t index=0;index<sizeof(expected);index++)
		expected[index]=(uint8_t)(index*29U+7U);
	memcpy(storage,expected,sizeof(expected));
	check(
		display_device_init(
			&test.display,&dev,storage+4,64,test.modes,1,0
		)==0&&display_layer_create_owned_primary(
			&dev,&primary,UINT32_MAX,storage,64,4,4,16,
			FORMAT_RGBA8888,&state,&test,display_test_storage_changed
		)==0&&(primary_screen=display_layer_get_owned_screen(
			primary,&test
		))&&primary_screen->buffer==storage+4&&
		!memcmp(storage+4,expected,sizeof(expected))&&
		display_layer_set_owned_position(primary,1,0,&test)==0&&
		primary_screen->buffer==storage&&
		!memcmp(storage,expected,sizeof(expected)),
		"primary storage transitions preserve partially overlapping surfaces"
	);
	if(primary){
		display_put_screen(primary_screen);
		primary_screen=NULL;
	}
	check(
		display_layer_destroy_owned(primary,&test)==0,
		"an aliased primary layer unregisters cleanly"
	);
	display_test_release(&test.display);
}

void test_display_primary_scanout(void){
	uint8_t output[64]={0},fallback[64]={0},top_buffer[4]={0,255,0,255};
	uint8_t alias_pattern[8]={11,22,33,255,44,55,66,255};
	display_layer*primary=NULL,*top=NULL,*alias=NULL,*offset_alias=NULL;
	screen*primary_screen=NULL;
	display_layer_state primary_state={
		.z=INT32_MIN,
		.opacity=255,
		.visible=true,
		.opaque=true,
	};
	display_layer_state top_state={
		.x=0,
		.y=0,
		.z=0,
		.opacity=255,
		.visible=true,
		.opaque=true,
	};
	display_test_state test={
		.modes={{
			.id=0,
			.width=4,
			.height=4,
			.stride=16,
			.buffer_length=64,
			.format=FORMAT_RGBA8888,
			.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	area pixel={{0,0},{1,1}},dirty;
	fallback[0]=255,fallback[3]=255;
	check(
		display_device_init(
			&test.display,&dev,output,sizeof(output),test.modes,1,0
		)==0&&display_layer_create_owned_primary(
			&dev,&primary,UINT32_MAX,fallback,sizeof(fallback),4,4,16,
			FORMAT_RGBA8888,&primary_state,&test,display_test_storage_changed
		)==0&&(primary_screen=display_layer_get_owned_screen(primary,&test))&&
			primary_screen->buffer==output&&output[0]==255&&
			display_console_available(&dev),
		"a sole software primary layer directly aliases scanout storage");
	output[0]=17;
	check(
		screen_mark_dirty(primary_screen,&pixel)==0&&display_layer_refresh_owned(primary,&test)==0&&fallback[0]==255,
		"direct primary refresh avoids copying through fallback storage"
	);
	check(
		display_layer_set_owned_position(primary,1,0,&test)==0&&primary_screen->buffer==fallback&&fallback[0]==17&&
		screen_get_dirty(&test.display.screen,&dirty)&&dirty.s.x==0&&dirty.d.x==4&&
		display_refresh(&dev)==0&&output[0]==0&&output[4]==17,
		"moving a primary layer off origin switches to fallback composition"
	);
	check(
		display_layer_set_owned_position(primary,0,0,&test)==0&&primary_screen->buffer==output&&output[0]==17,
		"restoring a primary layer to full screen returns to direct scanout"
	);
	{
		size_t fallback_length=primary->fallback_length;
		display_layer_info info;
		primary->fallback_length=4;
		check(
			display_layer_set_owned_position(primary,1,0,&test)==ENOSPC&&
			primary_screen->buffer==output&&display_layer_get_info(primary,&info)==0&&
			info.state.x==0&&info.state.y==0&&primary->direct,
			"failed primary storage transitions preserve direct storage and state"
		);
		primary->fallback_length=fallback_length;
	}
	check(
		display_layer_create_with_state(
			&dev,&top,1,top_buffer,sizeof(top_buffer),1,1,4,
			FORMAT_RGBA8888,&top_state
		)==0&&primary_screen->buffer==fallback&&fallback[0]==17&&
			display_refresh(&dev)==0&&output[1]==255&&
			!display_console_available(&dev),
		"adding a software layer preserves the primary in composition storage");
	check(!display_console_available(&dev),"a visible application layer hides the console");
	output[0]=73;
	{
		display_layer_state alias_state={
			.x=1,
			.z=2,
			.opacity=255,
			.visible=true,
			.opaque=true,
		};
		check(
			display_layer_create_with_state(
				&dev,&alias,2,output,sizeof(output),1,1,4,
				FORMAT_RGBA8888,&alias_state
			)==0&&display_refresh(&dev)==0&&output[4]==73,
			"a non-direct layer aliasing scanout storage still participates in composition"
		);
	}
	check(display_layer_destroy(alias)==0,"the scanout-alias layer unregisters cleanly");
	memcpy(fallback+4,alias_pattern,sizeof(alias_pattern));
	{
		display_layer_state offset_alias_state={
			.x=2,
			.z=3,
			.opacity=255,
			.visible=true,
			.opaque=true,
		};
		area full={{0,0},{4,4}};
		check(
			display_layer_create_with_state(
				&dev,&offset_alias,3,output+4,sizeof(output)-4,2,1,8,
				FORMAT_RGBA8888,&offset_alias_state
			)==0&&screen_mark_dirty(&test.display.screen,&full)==0&&
				display_refresh(&dev)==0&&
				!memcmp(output+8,alias_pattern,sizeof(alias_pattern)),
			"an offset scanout alias copies overlapping rows without corrupting its source"
		);
	}
	check(display_layer_destroy(offset_alias)==0,"the offset scanout alias unregisters cleanly");
	test_display_row_alias();
	test_display_blend_alias();
	test_display_primary_alias();
	fallback[0]=42,fallback[1]=0,fallback[2]=0,fallback[3]=255;
	check(screen_mark_dirty(primary_screen,&pixel)==0&&display_refresh(&dev)==0,"software composition reads primary updates from fallback storage");
	check(
		display_layer_destroy(top)==0&&primary_screen->buffer==output&&output[0]==42&&
			display_refresh(&dev)==0&&display_console_available(&dev),
		"removing the final overlay restores direct primary scanout"
	);
	{
		int other=0;
		check(
			display_console_claim(&dev,&test)==0&&
				display_console_claim_owner(&dev)==&test&&
				!display_console_available(&dev)&&
				display_console_claim(&dev,&other)==EBUSY,
			"a console claim keeps every other owner and the console off the output"
		);
		check(
			display_console_release(&dev,&other)==EPERM&&
				display_console_release(&dev,&test)==0&&
				display_console_claim_owner(&dev)==NULL&&
				display_console_available(&dev),
			"only the console claim's owner can release it"
		);
	}
	check(test.storage_changes>=3,"primary storage transitions notify mapped clients");
	display_put_screen(primary_screen);
	primary_screen=NULL;
	check(display_layer_destroy_owned(primary,&test)==0,"the direct primary layer unregisters cleanly");
	display_test_release(&test.display);
}

void test_display_owned_layer(void){
	uint8_t output[4]={0},surface[4]={255,0,0,0};
	display_layer*layer=NULL;
	display_layer_info info;
	display_layer_state state={
		.z=INT32_MIN,
		.opacity=255,
		.visible=true,
		.opaque=true,
	};
	display_test_state test={
		.modes={{
			.id=0,
			.width=1,
			.height=1,
			.stride=4,
			.buffer_length=4,
			.format=FORMAT_RGBA8888,
			.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	int owner=0;
	screen*owned_screen;
	bool owned_screen_valid;
	check(
		display_device_init(
			&test.display,&dev,output,sizeof(output),test.modes,1,0
		)==0&&display_layer_create_owned_with_state(
			&dev,&layer,UINT32_MAX,surface,sizeof(surface),1,1,4,
			FORMAT_RGBA8888,&state,&owner
		)==0&&display_layer_get_info(layer,&info)==0&&
			info.state.z==INT32_MIN&&info.state.opaque&&
			display_console_available(&dev),
		"an owned layer registers at the requested bottom z order");
	check(
		display_layer_get_screen(layer)==NULL&&display_layer_set_state(layer,&state)==EPERM&&
		display_layer_set_position(layer,1,0)==EPERM&&
		display_layer_set_owned_position(layer,1,0,&state)==EPERM&&
		display_layer_refresh(layer)==EPERM&&
		display_layer_destroy(layer)==EPERM,
		"an owned layer rejects mutation without its owner token"
	);
	owned_screen=display_layer_get_owned_screen(layer,&owner);
	owned_screen_valid=owned_screen!=NULL;
	display_put_screen(owned_screen);
	check(
		owned_screen_valid&&display_layer_refresh_owned(layer,&owner)==0&&
		display_layer_set_owned_position(layer,1,0,&owner)==0&&
		display_layer_get_info(layer,&info)==0&&info.state.x==1&&info.state.y==0&&
		display_layer_set_owned_position(layer,0,0,&owner)==0&&output[0]==255&&
		output[1]==0&&output[2]==0,
		"an opaque owned layer ignores its surface alpha while composing"
	);
	check(display_layer_destroy_owned(layer,&owner)==0,"the owner token can release its exclusive layer");
	display_test_release(&test.display);
}

void test_window_compositor(void){
	uint8_t output[64];
	unsigned flush_calls;
	screen*bottom_screen,*top_screen,*resized_screen;
	window_compositor*compositor=NULL,*duplicate=NULL;
	window*bottom=NULL,*top=NULL,*duplicate_window=NULL;
	window_info info;
	display_test_state test={
		.modes={{
			.id=0,
			.width=4,
			.height=4,
			.stride=16,
			.buffer_length=64,
			.format=FORMAT_RGBA8888,
			.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	window_config bottom_config={
		.id=WINDOW_ID_AUTO,
		.x=0,
		.y=0,
		.width=4,
		.height=4,
		.format=FORMAT_RGB888,
		.opacity=255,
		.visible=true,
	};
	window_config top_config={
		.id=42,
		.x=1,
		.y=1,
		.width=2,
		.height=2,
		.format=FORMAT_RGB888,
		.opacity=255,
		.visible=true,
	};
	area first={{0,0},{1,1}},third={{2,0},{3,1}};
	check(
		display_device_init(
			&test.display,&dev,output,sizeof(output),test.modes,1,0
		)==0&&window_compositor_create(&dev,&compositor)==0&&
			window_compositor_create(&dev,&duplicate)==EEXIST&&!duplicate,
		"one kernel window compositor owns each display");
	check(
		window_create(compositor,&bottom_config,&bottom)==0&&window_create(compositor,&top_config,&top)==0&&
			window_compositor_count(compositor)==2&&
			window_compositor_destroy(compositor)==EBUSY,
		"windows register with compositor lifetime protection"
	);
	{
		uintn_t flags=spinlock_lock_irqsave(&compositor->lock);
		compositor->windows=top->next;
		compositor->count--;
		top->desktop->window_count--;
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		check(
			window_destroy(top)==EFAULT&&top->registered&&top->layer&&top->buffer,
			"failed window destruction preserves its owned surface"
		);
		flags=spinlock_lock_irqsave(&compositor->lock);
		top->next=compositor->windows;
		compositor->windows=top;
		compositor->count++;
		top->desktop->window_count++;
		spinlock_unlock_irqrestore(&compositor->lock,flags);
	}
	check(window_create(compositor,&top_config,&duplicate_window)==EEXIST&&!duplicate_window,"window identifiers are unique within a compositor");
	bottom_screen=window_get_screen(bottom),top_screen=window_get_screen(top);
	check(
		bottom_screen&&top_screen&&screen_fill_screen(bottom_screen,color_red)==0&&
			screen_fill_screen(top_screen,color_green)==0&&
			window_compositor_commit(compositor)==0&&
			screen_pixel(&test.display.screen,0,0)[0]==255&&
			screen_pixel(&test.display.screen,1,1)[1]==255,
		"window surfaces compose from bottom to top"
	);
	check(
		window_compositor_hit_test(compositor,1,1,&info)==0&&info.config.id==42&&
		window_compositor_hit_test(compositor,0,0,&info)==0&&info.config.id==1,
		"window hit testing follows visible stacking order"
	);
	check(
		window_lower(top)==0&&window_compositor_commit(compositor)==0&&screen_pixel(&test.display.screen,1,1)[0]==255&&
		window_compositor_hit_test(compositor,1,1,&info)==0&&info.config.id==1,
		"lowering a window updates composition and hit testing"
	);
	check(
		window_raise(top)==0&&window_set_opacity(top,128)==0&&
		screen_pixel(&test.display.screen,1,1)[0]==127&&screen_pixel(&test.display.screen,1,1)[1]==128&&
		window_compositor_commit(compositor)==0&&
		screen_pixel(&test.display.screen,1,1)[0]==127&&screen_pixel(&test.display.screen,1,1)[1]==128,
		"opacity changes refresh the scanout before a later compositor commit"
	);
	check(
		window_set_visible(top,false)==0&&window_compositor_commit(compositor)==0&&screen_pixel(&test.display.screen,1,1)[0]==255&&
		window_compositor_hit_test(compositor,1,1,&info)==0&&info.config.id==1,
		"hidden windows neither render nor receive hit tests"
	);
	flush_calls=test.flush_calls;
	check(
		window_lower(top)==0&&window_raise(top)==0&&test.flush_calls==flush_calls&&
		window_compositor_hit_test(compositor,1,1,&info)==0&&info.config.id==1,
		"hidden restacks preserve ordering without composing the output"
	);
	check(
		window_set_visible(top,true)==0&&window_set_opacity(top,255)==0&&window_move(top,1,1)==0&&window_resize(top,3,1)==0&&
			window_get_info(top,&info)==0&&info.config.width==3&&
			info.config.height==1&&info.config.x==1&&info.config.y==1&&
			window_get_screen(top)==top_screen&&
			screen_pixel(&test.display.screen,3,1)[0]==0&&
			screen_pixel(&test.display.screen,3,1)[1]==0&&
			screen_pixel(&test.display.screen,3,1)[2]==0&&
			screen_pixel(&test.display.screen,1,2)[0]==255,
		"window resize immediately composes new content and restores old bounds"
	);
	resized_screen=window_get_screen(top);
	check(
		window_compositor_commit(compositor)==0&&screen_pixel(&test.display.screen,1,1)[1]==255&&
			screen_pixel(&test.display.screen,2,1)[1]==255&&
			screen_pixel(&test.display.screen,3,1)[0]==0&&
			screen_pixel(&test.display.screen,1,2)[0]==255,
		"window resize preserves overlapping pixels and restores exposed pixels"
	);
	((uint8_t*)resized_screen->buffer)[6]=0;
	((uint8_t*)resized_screen->buffer)[7]=0;
	((uint8_t*)resized_screen->buffer)[8]=255;
	check(window_present(top,&third)==0&&screen_pixel(&test.display.screen,3,1)[2]==255,"window present translates local damage and commits one surface");
	((uint8_t*)resized_screen->buffer)[0]=0;
	((uint8_t*)resized_screen->buffer)[1]=0;
	((uint8_t*)resized_screen->buffer)[2]=255;
	test.fail_flush=true;
	check(window_present(top,&first)==EIO&&screen_get_dirty(resized_screen,NULL),"failed window presentation preserves surface damage");
	test.fail_flush=false;
	check(
		window_compositor_commit(compositor)==0&&!screen_get_dirty(resized_screen,NULL)&&screen_pixel(&test.display.screen,1,1)[2]==255,
		"window compositor retries failed presentation"
	);
	check(
		window_destroy(top)==0&&window_compositor_commit(compositor)==0&&window_compositor_count(compositor)==1&&
		screen_pixel(&test.display.screen,1,1)[0]==255,
		"destroying a window reveals the window below it"
	);
	check(
		window_destroy(bottom)==0&&window_compositor_commit(compositor)==0&&screen_pixel(&test.display.screen,0,0)[0]==0&&
			screen_pixel(&test.display.screen,0,0)[1]==0&&
			screen_pixel(&test.display.screen,0,0)[2]==0&&
			window_compositor_destroy(compositor)==0,
		"destroying the final window clears and releases the compositor"
	);
	display_test_release(&test.display);
}

static __attribute__((noinline)) bool test_window_full_commit(
	window_compositor*compositor,display_test_state*test
){
	return window_compositor_commit_full(compositor)==0&&
		test->flushed.s.x==0&&test->flushed.s.y==0&&
		test->flushed.d.x==10&&test->flushed.d.y==10;
}

void test_window_borders(void){
	static uint8_t output[400];
	static uint8_t upload[24];
	static uint8_t preserved[18];
	static uint8_t rounded_upload[6 * 6 * 4];
	static display_test_state test;

	uint8_t*pixel;
	screen*content=NULL,*layer_screen=NULL;
	void*frame_storage,*content_storage,*layer_storage;
	size_t content_buffer_size,content_stride;
	uint64_t content_generation;
	unsigned flush_calls;
	window_compositor*compositor=NULL;
	window_desktop*first_desktop=NULL,*second_desktop=NULL;
	window*first=NULL,*second=NULL,*rounded=NULL;
	window_info info;
	window_hit_info hit;
	display_layer_info layer_info;
	memzero(&test,sizeof(test));
	test.modes[0]=(display_mode){
		.id=0,
		.width=10,
		.height=10,
		.stride=40,
		.buffer_length=400,
		.format=FORMAT_RGBA8888,
		.flags=DISPLAY_MODE_PREFERRED,
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	window_config first_config={
		.id=301,
		.x=1,
		.y=1,
		.width=3,
		.height=2,
		.border_width=1,
		.format=FORMAT_RGB888,
		.border_color=color_blue,
		.opacity=255,
		.visible=true,
	};
	window_config second_config={
		.id=302,
		.x=2,
		.y=2,
		.width=2,
		.height=2,
		.border_width=1,
		.format=FORMAT_RGB888,
		.border_color=color_blue,
		.opacity=255,
		.visible=true,
	};
	window_config rounded_config={
		.id=303,
		.x=0,
		.y=0,
		.width=6,
		.height=6,
		.border_width=1,
		.format=FORMAT_BGRA8888,
		.border_color=color_gen_argb(255,83,155,209),
		.opacity=255,
		.visible=true,
	};
	area origin={{0,0},{1,1}};
	area upload_pixel={{1,0},{2,1}};
	area last={{2,1},{3,2}};
	area rounded_full={{0,0},{6,6}};
	memset(output, 0, sizeof(output));
	memset(upload, 0, sizeof(upload));
	memset(preserved, 0, sizeof(preserved));
	memset(rounded_upload, 0, sizeof(rounded_upload));
	memset(&test, 0, sizeof(test));
	test.modes[0] = (display_mode) {
		.id = 0,
		.width = 10,
		.height = 10,
		.stride = 40,
		.buffer_length = 400,
		.format = FORMAT_RGBA8888,
		.flags = DISPLAY_MODE_PREFERRED,
	};
	check(
		display_device_init(
			&test.display,&dev,output,sizeof(output),test.modes,1,0
		)==0&&window_compositor_create(&dev,&compositor)==0&&
		window_compositor_active_desktop(compositor,&first_desktop)==0&&
		window_create(compositor,&first_config,&first)==0&&
		(content=window_get_screen(first))!=NULL&&
		screen_fill_screen(content,color_red)==0&&
		window_compositor_commit(compositor)==0,
		"decorated windows initialize a kernel-owned frame around the client"
	);
	test.flushed=(area){{0,0},{0,0}};
	check(test_window_full_commit(compositor,&test),
		"full compositor commit damages and flushes the complete output");
	check(
		window_get_info(first,&info)==0&&info.config.width==3&&
		info.config.height==2&&info.config.border_width==1&&
		info.frame_width==5&&info.frame_height==4&&info.stride==15&&
		screen_pixel(&test.display.screen,1,1)[2]==255&&
		screen_pixel(&test.display.screen,2,2)[0]==255,
		"window information separates client geometry from the outer frame"
	);
	test.flushed=(area){{0,0},{0,0}};
	upload[3]=0,upload[4]=255,upload[5]=0;
	check(
		window_upload(first,upload,sizeof(upload),12,&upload_pixel)==0&&
		window_compositor_commit(compositor)==0&&
		test.flushed.s.x==3&&test.flushed.s.y==2&&
		test.flushed.d.x==4&&test.flushed.d.y==3&&
		screen_pixel(&test.display.screen,1,1)[2]==255&&
		screen_pixel(&test.display.screen,2,2)[0]==255&&
		screen_pixel(&test.display.screen,3,2)[1]==255,
		"partial staging uploads honor source stride without overwriting borders or untouched clients"
	);
	check(
		window_upload(first,upload,23,12,&upload_pixel)==EFAULT,
		"staging uploads reject buffers shorter than their declared geometry"
	);
	check(
		window_compositor_hit_test_detailed(compositor,1,1,&hit)==0&&
		hit.window.config.id==301&&hit.local_x==-1&&hit.local_y==-1&&
		hit.region==(WINDOW_HIT_BORDER_LEFT|WINDOW_HIT_BORDER_TOP)&&
		window_compositor_hit_test_detailed(compositor,2,2,&hit)==0&&
		hit.local_x==0&&hit.local_y==0&&hit.region==WINDOW_HIT_CLIENT&&
		window_compositor_hit_test_detailed(compositor,5,4,&hit)==0&&
		hit.local_x==3&&hit.local_y==2&&
		hit.region==(WINDOW_HIT_BORDER_RIGHT|WINDOW_HIT_BORDER_BOTTOM)&&
		window_compositor_hit_test_detailed(compositor,6,1,&hit)==ENOENT,
		"detailed hit testing distinguishes client, edge, and corner regions"
	);
	pixel=(uint8_t*)content->buffer+content->stride+2*3;
	pixel[0]=0,pixel[1]=255,pixel[2]=0;
	check(
		window_damage(first,&last)==0&&window_compositor_commit(compositor)==0&&
		screen_pixel(&test.display.screen,4,3)[1]==255,
		"scene commits translate client damage through the frame offset"
	);
	pixel=content->buffer;
	pixel[0]=255,pixel[1]=255,pixel[2]=0;
	check(
		window_present(first,&origin)==0&&
		screen_pixel(&test.display.screen,2,2)[0]==255&&
		screen_pixel(&test.display.screen,2,2)[1]==255,
		"single-window presentation translates client damage immediately"
	);
	frame_storage=first->buffer;
	content_storage=content->buffer;
	content_buffer_size=content->buffer_size;
	content_stride=content->stride;
	content_generation=content->generation;
	for(size_t y=0;y<content->height;y++)
		memcpy(preserved+y*9,(uint8_t*)content->buffer+y*content->stride,9);
	layer_screen=display_layer_get_screen(first->layer);
	layer_storage=layer_screen?layer_screen->buffer:NULL;
	display_put_screen(layer_screen);
	layer_screen=NULL;
	check(
		window_set_border(first,1,color_white)==0&&
		window_get_screen(first)==content&&first->buffer==frame_storage&&
		content->buffer==content_storage&&content->buffer_size==content_buffer_size&&
		content->stride==content_stride&&content->generation==content_generation&&
		!memcmp(preserved,content->buffer,9)&&
		!memcmp(preserved+9,(uint8_t*)content->buffer+content->stride,9)&&
		(layer_screen=display_layer_get_screen(first->layer))!=NULL&&
		layer_screen->buffer==layer_storage&&
		window_compositor_commit(compositor)==0&&
		screen_pixel(&test.display.screen,1,1)[0]==255&&
		screen_pixel(&test.display.screen,1,1)[1]==255&&
		screen_pixel(&test.display.screen,1,1)[2]==255&&
		screen_pixel(&test.display.screen,2,2)[0]==255&&
		screen_pixel(&test.display.screen,2,2)[1]==255,
		"same-width border recoloring preserves surface storage and client pixels"
	);
	display_put_screen(layer_screen);
	layer_screen=NULL;
	flush_calls=test.flush_calls;
	check(
		window_set_border(first,1,color_white)==0&&window_resize(first,3,2)==0&&
		test.flush_calls==flush_calls&&
		content->generation==content_generation&&first->buffer==frame_storage,
		"unchanged border and geometry do not compose or flush the display"
	);
	check(
		window_raise(first)==0&&window_lower(first)==0&&
		test.flush_calls==flush_calls,
		"restacking the existing ordering extreme does not flush the display"
	);
	check(
		window_set_border(first,2,color_purple)==0&&
		window_get_screen(first)==content&&window_get_info(first,&info)==0&&
		info.config.width==3&&info.config.height==2&&
		info.config.border_width==2&&info.frame_width==7&&
		info.frame_height==6&&info.stride==21&&
		window_compositor_commit(compositor)==0&&
		screen_pixel(&test.display.screen,1,1)[0]==255&&
		screen_pixel(&test.display.screen,1,1)[2]==255&&
		screen_pixel(&test.display.screen,3,3)[0]==255&&
		screen_pixel(&test.display.screen,3,3)[1]==255,
		"changing a border preserves client pixels and regenerates the frame"
	);
	check(
		window_resize(first,4,3)==0&&window_get_info(first,&info)==0&&
		info.config.width==4&&info.config.height==3&&
		info.frame_width==8&&info.frame_height==7&&
		window_compositor_commit(compositor)==0&&
		screen_pixel(&test.display.screen,3,3)[0]==255&&
		screen_pixel(&test.display.screen,3,3)[1]==255&&
		screen_pixel(&test.display.screen,5,4)[1]==255,
		"resizing a decorated window retains overlapping client contents"
	);
	check(
		window_desktop_create(compositor,9,&second_desktop)==0&&
		window_create_on_desktop(second_desktop,&second_config,&second)==0&&
		screen_fill_screen(window_get_screen(second),color_green)==0&&
		window_desktop_activate(second_desktop)==0&&
		window_compositor_commit(compositor)==0&&
		screen_pixel(&test.display.screen,2,2)[2]==255&&
		screen_pixel(&test.display.screen,3,3)[1]==255&&
		window_compositor_hit_test_detailed(compositor,2,2,&hit)==0&&
		hit.window.config.id==302&&
		hit.region==(WINDOW_HIT_BORDER_LEFT|WINDOW_HIT_BORDER_TOP),
		"desktop activation switches decorated window frames atomically"
	);
	check(
		window_desktop_activate(first_desktop)==0&&
		window_compositor_commit(compositor)==0&&
		screen_pixel(&test.display.screen,1,1)[0]==255&&
		screen_pixel(&test.display.screen,1,1)[2]==255&&
		window_destroy(second)==0&&
		window_desktop_destroy(second_desktop)==0&&
		window_destroy(first)==0,
		"decorated windows and their desktops detach cleanly"
	);
	memset(rounded_upload,0xff,sizeof(rounded_upload));
	/*
	 * A bordered alpha window rounds its bottom corners and stays opaque: the
	 * radius travels on the layer so the compositor blends only that strip.
	 */
	check(
		window_create(compositor,&rounded_config,&rounded)==0&&
		window_upload(
			rounded,rounded_upload,sizeof(rounded_upload),6U*4U,&rounded_full
		)==0&&display_layer_get_info(rounded->layer,&layer_info)==0&&
		layer_info.state.opaque&&layer_info.state.corner_radius==4&&
		((uint8_t*)rounded->buffer)[7U*32U+3U]==0&&
		((uint8_t*)rounded->buffer)[7U*32U+7U*4U+3U]==0&&
		((uint8_t*)rounded->buffer)[7U*32U+3U*4U+3U]==255&&
		((uint8_t*)rounded->buffer)[3U]==255,
		"a bordered alpha window rounds its bottom corners and stays opaque"
	);
	check(
		rounded&&window_set_border(
			rounded,1,color_gen_argb(255,68,192,120)
		)==0&&display_layer_get_info(rounded->layer,&layer_info)==0&&
		layer_info.state.opaque&&layer_info.state.corner_radius==4&&
		window_resize(rounded,7,6)==0&&
		display_layer_get_info(rounded->layer,&layer_info)==0&&
		layer_info.state.opaque&&layer_info.state.corner_radius==4,
		"border recoloring and surface replacement keep the radius and opacity"
	);
	check(
		rounded&&window_set_opacity(rounded,128)==0&&
		window_set_opacity(rounded,255)==0&&
		display_layer_get_info(rounded->layer,&layer_info)==0&&
		layer_info.state.opaque,
		"an opacity round trip leaves the layer opaque"
	);
	check(
		rounded&&window_set_border(
			rounded,0,color_gen_argb(255,68,192,120)
		)==0,
		"dropping the border replaces the surface"
	);
	check(
		rounded&&display_layer_get_info(rounded->layer,&layer_info)==0&&
		layer_info.state.opaque&&!layer_info.state.corner_radius,
		"an unbordered window is square again and still opaque"
	);
	if(rounded){
		check(window_destroy(rounded)==0,"rounded window resources release cleanly");
		rounded=NULL;
	}
	window_desktop_put(first_desktop);
	display_put_screen(layer_screen);
	check(
		window_compositor_commit(compositor)==0&&window_compositor_destroy(compositor)==0,
		"decorated window resources release after caller references"
	);
	display_test_release(&test.display);
}

void test_window_dynamic_layers(void){
#define WINDOW_STRESS_COUNT 64
	uint8_t output[64]={0};
	window**windows=zalloc(WINDOW_STRESS_COUNT*sizeof(*windows));
	window_compositor*compositor=NULL;
	window_info info;
	display_test_state test={
		.modes={{
			.id=0,
			.width=4,
			.height=4,
			.stride=16,
			.buffer_length=64,
			.format=FORMAT_RGBA8888,
			.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	window_config config={
		.x=0,
		.y=0,
		.width=1,
		.height=1,
		.format=FORMAT_RGB888,
		.opacity=255,
		.visible=true,
	};
	size_t created=0;
	uintn_t flags;
	bool destroyed=true;
	if(windows&&display_device_init(&test.display,&dev,output,sizeof(output),test.modes,1,0)==0&&window_compositor_create(&dev,&compositor)==0)
		for(;created<WINDOW_STRESS_COUNT;created++){
			config.id=1000+(uint32_t)created;
			if(window_create(compositor,&config,&windows[created])!=0)break;
			screen_fill_screen(window_get_screen(windows[created]),created+1==WINDOW_STRESS_COUNT?color_green:color_red);
		}
	check(
		created==WINDOW_STRESS_COUNT&&window_compositor_count(compositor)==WINDOW_STRESS_COUNT&&
			display_layer_count(&dev)==WINDOW_STRESS_COUNT&&window_compositor_commit(compositor)==0&&
			window_compositor_hit_test(compositor,0,0,&info)==0&&info.config.id==1000+WINDOW_STRESS_COUNT-1&&
			screen_pixel(&test.display.screen,0,0)[1]==255,
		"window composition is memory bounded rather than limited to sixteen layers"
	);
	if(compositor&&created==WINDOW_STRESS_COUNT){
		flags=spinlock_lock_irqsave(&compositor->lock);
		compositor->next_top_z=(int64_t)INT32_MAX+1;
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		check(
			window_raise(windows[0])==0&&window_compositor_hit_test(compositor,0,0,&info)==0&&
				info.config.id==1000&&screen_pixel(&test.display.screen,0,0)[0]==255,
			"window z-order normalization preserves dynamic layers and raises the requested surface"
		);
	}else check(false,"window z-order normalization fixture is available");
	while(created)if(window_destroy(windows[--created])!=0)destroyed=false;
	check(
		destroyed&&compositor&&window_compositor_commit(compositor)==0&&window_compositor_destroy(compositor)==0,
		"dynamic window layers release cleanly"
	);
	display_test_release(&test.display);
	free(windows);
#undef WINDOW_STRESS_COUNT
}

void test_window_desktops(void){
	uint8_t output[64]={0};
	window_compositor*compositor=NULL;
	window_desktop*first=NULL,*second=NULL,*active=NULL,*held=NULL;
	window*first_window=NULL,*second_window=NULL;
	window_desktop*first_window_desktop=NULL,*second_window_desktop=NULL;
	window_desktop_info desktop_info;
	window_info info;
	display_test_state test={
		.modes={{
			.id=0,
			.width=4,
			.height=4,
			.stride=16,
			.buffer_length=64,
			.format=FORMAT_RGBA8888,
			.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	window_config first_config={
		.id=101,
		.width=4,
		.height=4,
		.format=FORMAT_RGB888,
		.opacity=255,
		.visible=true,
	};
	window_config second_config={
		.id=202,
		.width=4,
		.height=4,
		.format=FORMAT_RGB888,
		.opacity=255,
		.visible=true,
	};
	check(
		display_device_init(&test.display,&dev,output,sizeof(output),test.modes,1,0)==0&&
			window_compositor_create(&dev,&compositor)==0&&
			window_compositor_active_desktop(compositor,&first)==0&&
			window_desktop_get_info(first,&desktop_info)==0&&
			desktop_info.id==WINDOW_DESKTOP_ID_DEFAULT&&desktop_info.active&&
			window_desktop_create(compositor,7,&second)==0&&window_compositor_desktop_count(compositor)==2,
		"a compositor starts with a default desktop and accepts additional desktops"
	);
	check(
		window_create(compositor,&first_config,&first_window)==0&&
			window_create_on_desktop(second,&second_config,&second_window)==0&&
			screen_fill_screen(window_get_screen(first_window),color_red)==0&&
			screen_fill_screen(window_get_screen(second_window),color_green)==0&&
			window_compositor_commit(compositor)==0&&screen_pixel(&test.display.screen,0,0)[0]==255&&
			window_compositor_hit_test(compositor,0,0,&info)==0&&info.config.id==101,
		"inactive desktop windows keep surfaces without appearing in composition or hit testing"
	);
	first_window_desktop=window_get_desktop(first_window);
	second_window_desktop=window_get_desktop(second_window);
	check(
		first_window_desktop==first&&second_window_desktop==second,
		"window desktop lookup returns a caller-owned reference"
	);
	window_desktop_put(first_window_desktop);
	window_desktop_put(second_window_desktop);
	first_window_desktop=NULL;
	second_window_desktop=NULL;
	check(
		window_desktop_activate(second)==0&&window_compositor_active_desktop(compositor,&active)==0&&active==second&&
			window_compositor_commit(compositor)==0&&screen_pixel(&test.display.screen,0,0)[1]==255&&
			window_compositor_hit_test(compositor,0,0,&info)==0&&info.config.id==202&&
			window_get_info(first_window,&info)==0&&info.config.visible,
		"desktop activation atomically changes effective visibility while preserving logical window state"
	);
	window_desktop_put(active);
	active=NULL;
	check(
		window_set_visible(second_window,false)==0&&window_compositor_commit(compositor)==0&&
			screen_pixel(&test.display.screen,0,0)[0]==0&&screen_pixel(&test.display.screen,0,0)[1]==0&&
			window_compositor_hit_test(compositor,0,0,&info)==ENOENT&&window_set_visible(second_window,true)==0,
		"window visibility remains local to its desktop"
	);
	check(
		window_desktop_destroy(second)==EBUSY&&window_desktop_activate(first)==0&&window_compositor_commit(compositor)==0&&
			screen_pixel(&test.display.screen,0,0)[0]==255&&window_destroy(second_window)==0&&
			window_compositor_find_desktop(compositor,7,&held)==0&&held==second&&
			window_desktop_destroy(second)==EBUSY,
		"active, populated, or concurrently referenced desktops cannot be destroyed"
	);
	window_desktop_put(held);
	check(
		window_desktop_destroy(second)==0&&window_compositor_desktop_count(compositor)==1,
		"an inactive empty desktop releases after its transient references"
	);
	window_desktop_put(first);
	check(
		window_destroy(first_window)==0&&window_compositor_commit(compositor)==0&&window_compositor_destroy(compositor)==0,
		"the default desktop follows compositor lifetime"
	);
	display_test_release(&test.display);
}

void test_window_update_retry(void){
	uint8_t output[64]={0};
	uint8_t upload[18]={0};
	window_compositor*compositor=NULL;
	window*win=NULL;
	task*worker=NULL;
	window_info info;
	area full={{0,0},{3,2}};
	display_test_state test={
		.modes={{
			.id=0,
			.width=4,
			.height=4,
			.stride=16,
			.buffer_length=64,
			.format=FORMAT_RGBA8888,
			.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	window_config config={
		.id=401,
		.width=2,
		.height=2,
		.format=FORMAT_RGB888,
		.opacity=255,
		.visible=true,
	};
	uintn_t flags;
	int result;
	check(
		display_device_init(&test.display,&dev,output,sizeof(output),test.modes,1,0)==0&&
		window_compositor_create(&dev,&compositor)==0&&
		window_create(compositor,&config,&win)==0,
		"window update retry fixture initializes"
	);
	if(!win)goto out;
	flags=spinlock_lock_irqsave(&compositor->lock);
	compositor->committing=true;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	worker=task_create_kernel_ex(
		"window-update-release",window_update_release_worker,compositor,
		TASK_PRIORITY_DEFAULT,false
	);
	if(!worker||task_start(worker)!=0){
		if(worker)task_free(worker);
		worker=NULL;
		flags=spinlock_lock_irqsave(&compositor->lock);
		compositor->committing=false;
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		check(false,"window update retry worker starts");
		goto out;
	}
	result=window_set_opacity(win,128);
	check(
		task_join(worker,NULL)==0&&result==0&&window_get_info(win,&info)==0&&
		info.config.opacity==128,
		"opacity updates retry after a transient compositor commit"
	);
	worker=NULL;
	flags=spinlock_lock_irqsave(&compositor->lock);
	compositor->committing=true;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	worker=task_create_kernel_ex(
		"window-resize-release",window_update_release_worker,compositor,
		TASK_PRIORITY_DEFAULT,false
	);
	if(!worker||task_start(worker)!=0){
		if(worker)task_free(worker);
		worker=NULL;
		flags=spinlock_lock_irqsave(&compositor->lock);
		compositor->committing=false;
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		check(false,"window resize retry worker starts");
		goto out;
	}
	result=window_resize(win,3,2);
	check(
		task_join(worker,NULL)==0&&result==0&&window_get_info(win,&info)==0&&
		info.config.width==3&&info.config.height==2,
		"window resizes retry after a transient compositor commit"
	);
	worker=NULL;
	flags=spinlock_lock_irqsave(&win->content.lock);
	win->content.flushing=true;
	spinlock_unlock_irqrestore(&win->content.lock,flags);
	worker=task_create_kernel_ex(
		"window-content-release",window_content_release_worker,&win->content,
		TASK_PRIORITY_DEFAULT,false
	);
	if(!worker||task_start(worker)!=0){
		if(worker)task_free(worker);
		worker=NULL;
		flags=spinlock_lock_irqsave(&win->content.lock);
		win->content.flushing=false;
		spinlock_unlock_irqrestore(&win->content.lock,flags);
		check(false,"window content retry worker starts");
		goto out;
	}
	result=window_upload(win,upload,sizeof(upload),9,&full);
	check(
		task_join(worker,NULL)==0&&result==0,
		"window uploads retry while a concurrent snapshot owns the content"
	);
	worker=NULL;
	flags=spinlock_lock_irqsave(&compositor->lock);
	compositor->committing=true;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	worker=task_create_kernel_ex(
		"window-present-release",window_update_release_worker,compositor,
		TASK_PRIORITY_DEFAULT,false
	);
	if(!worker||task_start(worker)!=0){
		if(worker)task_free(worker);
		worker=NULL;
		flags=spinlock_lock_irqsave(&compositor->lock);
		compositor->committing=false;
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		check(false,"window present retry worker starts");
		goto out;
	}
	result=window_present(win,&full);
	check(
		task_join(worker,NULL)==0&&result==0,
		"window presentation retries after a transient compositor commit"
	);
	worker=NULL;
out:
	if(worker){
		flags=spinlock_lock_irqsave(&compositor->lock);
		compositor->committing=false;
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		(void)task_join(worker,NULL);
	}
	if(win){
		(void)window_destroy(win);
		win=NULL;
	}
	if(compositor){
		(void)window_compositor_commit(compositor);
		(void)window_compositor_destroy(compositor);
	}
	display_test_release(&test.display);
}

void test_window_visible_busy_state(void){
	uint8_t output[64]={0};
	window_compositor*compositor=NULL;
	window*win=NULL;
	task*worker=NULL;
	log_backend*warning_backend=NULL;
	window_warning_capture warnings={0};
	display_test_state test={
		.modes={{
			.id=0,
			.width=4,
			.height=4,
			.stride=16,
			.buffer_length=64,
			.format=FORMAT_RGBA8888,
			.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	window_config config={
		.id=402,
		.width=2,
		.height=2,
		.format=FORMAT_RGB888,
		.opacity=255,
		.visible=true,
	};
	uintn_t flags;
	display_layer_info info;
	check(
		display_device_init(&test.display,&dev,output,sizeof(output),test.modes,1,0)==0&&
		window_compositor_create(&dev,&compositor)==0&&
		window_create(compositor,&config,&win)==0,
		"busy visibility fixture initializes"
	);
	if(!win)goto out;
	flags=spinlock_lock_irqsave(&compositor->lock);
	compositor->updating=true;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	worker=task_create_kernel_ex(
		"window-visibility-release",window_update_release_for_visibility_worker,compositor,
		TASK_PRIORITY_DEFAULT,false
	);
	if(!worker||task_start(worker)!=0){
		if(worker)task_free(worker);
		worker=NULL;
		flags=spinlock_lock_irqsave(&compositor->lock);
		compositor->updating=false;
		spinlock_unlock_irqrestore(&compositor->lock,flags);
		check(false,"busy visibility worker starts");
		goto out;
	}
	{
		uint64_t start=timer_read_milliseconds();
		check(window_set_visible(win,false)==0&&!win->visible&&
			timer_read_milliseconds()-start<250U,
			"visibility returns before a blocked compositor transaction");
	}
	check(task_join(worker,NULL)==0,
		"visibility request queues while the compositor transaction owns the scene");
	worker=NULL;
	check(window_refresh_transition(win,NULL)==0,
		"visibility applies through the production refresh path");
	check(display_layer_get_info(win->layer,&info)==0&&!info.state.visible,
		"visibility ends with the layer's actual state hidden");
	flags=spinlock_lock_irqsave(&compositor->lock);
	compositor->committing=true;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	check(window_set_visible(win,true)==0&&win->visible&&
		display_layer_get_info(win->layer,&info)==0&&!info.state.visible,
		"visibility queued during commit remains pending until commit ends");
	window_end_commit(compositor);
	check(display_layer_get_info(win->layer,&info)==0&&info.state.visible,
		"ending commit replays visibility accepted during composition");

	flags=spinlock_lock_irqsave(&compositor->lock);
	compositor->committing=true;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	check(window_set_visible(win,false)==0&&!win->visible,
		"hard replay failure test queues a visibility request");
	win->layer->primary=true;
	window_end_commit(compositor);
	win->layer->primary=false;
	check(win->visible&&display_layer_get_info(win->layer,&info)==0&&info.state.visible,
		"hard replay failure restores window and layer visibility");
	{
		window_config config={
			.id=403,.width=2,.height=2,.format=FORMAT_RGB888,.opacity=255,.visible=false,
		};
		window_desktop*inactive=NULL;
		window*hidden=NULL;
		check(window_desktop_create(compositor,403,&inactive)==0&&
			window_create_on_desktop(inactive,&config,&hidden)==0,
			"inactive desktop rollback fixture initializes");
		if(hidden){
			flags=spinlock_lock_irqsave(&compositor->lock);
			compositor->committing=true;
			spinlock_unlock_irqrestore(&compositor->lock,flags);
			check(window_set_visible(hidden,true)==0&&hidden->visible,
				"inactive show request queues during commit");
			hidden->layer->primary=true;
			window_end_commit(compositor);
			hidden->layer->primary=false;
			check(hidden->visible&&display_layer_get_info(hidden->layer,&info)==0&&
				!info.state.visible,
				"hard replay failure keeps the inactive show request");
			flags=spinlock_lock_irqsave(&compositor->lock);
			compositor->committing=true;
			spinlock_unlock_irqrestore(&compositor->lock,flags);
			check(window_set_visible(hidden,false)==0&&!hidden->visible,
				"get-info failure queues an inactive hide request");
			hidden->layer->registered=false;
			window_end_commit(compositor);
			hidden->layer->registered=true;
			check(hidden->visible,
				"get-info replay failure restores the logical visibility");
			(void)window_destroy(hidden);
		}
		if(inactive)(void)window_desktop_destroy(inactive);
	}
	warning_backend=log_register_flush_cb_no_replay(
		"window-visible-warning-test",LOG_WARNING,window_warning_capture_log,&warnings
	);
	check(warning_backend!=NULL,"capture window visibility warnings");
	win->layer->registered=false;
	check(window_set_visible(win,false)!=0,
		"visibility reports an update failure from a missing layer");
	win->layer->registered=true;
	log_flush_sync();
	check(warnings.update>0,
		"visibility update failures retain their warning diagnostic");
	test.fail_flush=true;
	check(window_set_visible(win,false)==0,
		"visibility keeps the committed state after a flush failure");
	log_flush_sync();
	check(warnings.flush>0,
		"visibility flush failures retain their warning diagnostic");
	test.fail_flush=false;
out:
	if(warning_backend)(void)log_unregister_flush_cb(warning_backend);
	if(worker)(void)task_join(worker,NULL);
	if(win)(void)window_destroy(win);
	if(compositor)(void)window_compositor_destroy(compositor);
	display_test_release(&test.display);
}

void test_window_present_busy_retry(void){
	uint8_t output[64]={0};
	window_compositor*compositor=NULL;
	window*win=NULL;
	display_test_state test={
		.modes={{
			.id=0,
			.width=4,
			.height=4,
			.stride=16,
			.buffer_length=64,
			.format=FORMAT_RGBA8888,
			.flags=DISPLAY_MODE_PREFERRED,
		}},
	};
	device dev={.driver=&display_test_driver.driver,.data=&test};
	window_config config={
		.id=403,
		.width=2,
		.height=2,
		.format=FORMAT_RGB888,
		.opacity=255,
		.visible=true,
	};
	area full={{0,0},{2,2}};
	display_layer_info info;
	uintn_t flags;
	check(
		display_device_init_private(&test.display,&dev,output,sizeof(output),test.modes,1,0)==0&&
		window_compositor_create(&dev,&compositor)==0&&
		window_create(compositor,&config,&win)==0&&
		window_compositor_commit(compositor)==0,
		"window present busy retry fixture initializes"
	);
	if(!win)goto out;
	test.flush_calls=0;
	test.busy_flushes=1;
	test.busy_after_success=8;
	check(
		window_present(win,&full)==0&&test.flush_calls==2&&test.busy_after_success==7,
		"window_end_commit does not steal busy present slots when no layer state is pending"
	);
	test.flush_calls=0;
	test.busy_flushes=0;
	test.busy_after_success=0;
	flags=spinlock_lock_irqsave(&compositor->lock);
	compositor->committing=true;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	check(window_set_visible(win,false)==0&&!win->visible,
		"window visibility queues while commit is in progress");
	window_end_commit(compositor);
	check(
		display_layer_get_info(win->layer,&info)==0&&!info.state.visible&&test.flush_calls==1,
		"window_end_commit still presents when pending layer visibility is applied"
	);
out:
	if(win)(void)window_destroy(win);
	if(compositor)(void)window_compositor_destroy(compositor);
	display_test_release(&test.display);
}
