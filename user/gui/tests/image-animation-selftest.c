/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/image-animation.h>
#include<gui/lvgl-window.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>

static unsigned failures;
static uint32_t draw_buffer[32*32];

static void test_display(void){
	lv_display_t*display=lv_display_create(32,32);
	if(!display)return;
	lv_display_set_buffers(
		display,draw_buffer,NULL,sizeof(draw_buffer),LV_DISPLAY_RENDER_MODE_DIRECT
	);
}

static void check(bool ok,const char*what){
	if(ok)return;
	failures++;
	printf("FAIL: %s\n",what);
}

static bool make_view(
	gui_image_animation_view*view,uint32_t count,uint32_t loops,
	const uint32_t*delays
){
	size_t frame=32U,total=frame*count;
	if(!(view->frames=calloc(count,sizeof(*view->frames))))return false;
	view->image.pixels=mmap(NULL,total,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(view->image.pixels==MAP_FAILED){
		free(view->frames);
		memset(view,0,sizeof(*view));
		return false;
	}
	view->image.width=4;
	view->image.height=2;
	view->image.stride=16;
	view->image.bytes=total;
	view->image.map_size=total;
	view->frame_count=count;
	view->loop_count=loops;
	for(uint32_t index=0;index<count;index++){
		view->frames[index]=(image_frame){(uint32_t)(frame*index),delays[index]};
		view->duration_ms+=delays[index];
		((uint32_t*)view->image.pixels)[index*8U]=0xff000000U|index;
	}
	return true;
}

static gui_image_animation_player*create_player(
	lv_obj_t**parent,lv_obj_t**image,gui_image_animation_view*view
){
	gui_image_animation_player*player;
	*parent=lv_obj_create(lv_screen_active());
	if(!*parent)return NULL;
	*image=lv_image_create(*parent);
	if(!*parent||!*image)return NULL;
	player=gui_image_animation_player_create_at(*image,view,0);
	if(!player)return NULL;
	return player;
}

static void test_finite(void){
	gui_image_animation_view view={0};
	gui_image_animation_player*player;
	lv_obj_t*parent,*image;
	const uint32_t delays[]={20,20,1000};
	check(make_view(&view,3,2,delays),"make a finite animation view");
	player=create_player(&parent,&image,&view);
	check(player!=NULL&&!view.frames&&!view.image.pixels&&
		gui_image_animation_player_playing(player)&&
		gui_image_animation_player_frame(player)==0,
		"a player takes the view and shows its first frame");
	if(!player){
		gui_image_client_detach_animation(&view);
		if(parent)lv_obj_delete(parent);
		return;
	}
	gui_image_animation_player_advance(player,19);
	check(gui_image_animation_player_frame(player)==0,"a frame lasts its full delay");
	gui_image_animation_player_advance(player,20);
	check(gui_image_animation_player_frame(player)==1,"the next frame starts on time");
	gui_image_animation_player_advance(player,39);
	check(gui_image_animation_player_frame(player)==1,"a long frame keeps showing");
	gui_image_animation_player_advance(player,40);
	check(gui_image_animation_player_frame(player)==2,"the long frame is reached");
	gui_image_animation_player_advance(player,1040);
	check(gui_image_animation_player_frame(player)==0&&
		gui_image_animation_player_playing(player),
		"the second pass restarts at the first frame");
	gui_image_animation_player_advance(player,2079);
	check(gui_image_animation_player_frame(player)==2,"time does not drift across a pass");
	gui_image_animation_player_advance(player,2080);
	check(!gui_image_animation_player_playing(player)&&
		gui_image_animation_player_frame(player)==2,
		"a finite animation stops after its loop count");
	gui_image_animation_player_destroy(player);
	check(lv_image_get_src(image)==NULL,"destroying a player clears its image source");
	lv_obj_delete(parent);
}

static void test_pause(void){
	gui_image_animation_view view={0};
	gui_image_animation_player*player;
	lv_obj_t*parent,*image;
	const uint32_t delays[]={20,1000};
	check(make_view(&view,2,1,delays),"make a pausable animation view");
	player=create_player(&parent,&image,&view);
	check(player!=NULL,"a pausable player is created");
	if(!player){
		gui_image_client_detach_animation(&view);
		if(parent)lv_obj_delete(parent);
		return;
	}
	gui_image_animation_pause_all();
	check(!gui_image_animation_player_playing(player),
		"ambient pauses running animation players");
	gui_image_animation_player_advance(player,500);
	check(gui_image_animation_player_frame(player)==0,
		"ambient pause prevents timer advancement");
	gui_image_animation_resume_all();
	check(gui_image_animation_player_playing(player),
		"ambient exit resumes players that were running before entry");
	gui_image_animation_player_pause(player);
	gui_image_animation_pause_all();
	gui_image_animation_resume_all();
	check(!gui_image_animation_player_playing(player),
		"ambient exit preserves players already paused by their owner");
	gui_image_animation_player_resume_at(player,0);
	gui_image_animation_player_advance(player,10);
	gui_image_animation_player_pause(player);
	check(!gui_image_animation_player_playing(player)&&
		gui_image_animation_player_frame(player)==0,
		"pause stops the player on its current frame");
	gui_image_animation_player_advance(player,1010);
	check(gui_image_animation_player_frame(player)==0,"paused time does not advance frames");
	gui_image_animation_player_resume_at(player,2000);
	check(gui_image_animation_player_playing(player),"resume restarts the clock");
	gui_image_animation_player_advance(player,2009);
	check(gui_image_animation_player_frame(player)==0,"resume keeps the remaining frame time");
	gui_image_animation_player_advance(player,2010);
	check(gui_image_animation_player_frame(player)==1,"the resumed frame completes on time");
	gui_image_animation_player_destroy(player);
	lv_obj_delete(parent);
}

static void test_infinite_and_static(void){
	gui_image_animation_view view={0};
	gui_image_animation_player*player;
	lv_obj_t*parent,*image;
	const uint32_t delays[]={20,20};
	check(make_view(&view,2,0,delays),"make an infinite animation view");
	player=create_player(&parent,&image,&view);
	check(player!=NULL&&gui_image_animation_player_playing(player),
		"an infinite animation starts playing");
	if(player){
		gui_image_animation_player_advance(player,1000);
		check(gui_image_animation_player_playing(player)&&
			gui_image_animation_player_frame(player)==0,
			"an infinite animation wraps without drift");
		gui_image_animation_player_destroy(player);
		lv_obj_delete(parent);
	}else{
		gui_image_client_detach_animation(&view);
		if(parent)lv_obj_delete(parent);
	}
	gui_image_animation_view still={0};
	const uint32_t zero=0;
	check(make_view(&still,1,0,&zero),"make a still image view");
	player=create_player(&parent,&image,&still);
	check(player!=NULL&&!gui_image_animation_player_playing(player)&&
		gui_image_animation_player_frame(player)==0,
		"a one-frame view stays on its frame without a busy timer");
	if(player){
		gui_image_animation_player_destroy(player);
		lv_obj_delete(parent);
	}else{
		gui_image_client_detach_animation(&still);
		if(parent)lv_obj_delete(parent);
	}
}

static void test_clock(void){
	gui_image_animation_view view={0};
	gui_image_animation_player*player;
	lv_obj_t*parent,*image;
	const uint32_t delays[]={20,30,50};
	check(make_view(&view,3,1,delays),"make a one-pass clock view");
	player=create_player(&parent,&image,&view);
	check(player!=NULL&&gui_image_animation_player_playing(player),
		"a one-pass clock player starts playing");
	if(!player){
		gui_image_client_detach_animation(&view);
		if(parent)lv_obj_delete(parent);
		return;
	}
	gui_image_animation_player_advance(player,0);
	check(gui_image_animation_player_frame(player)==0,"zero elapsed time keeps the frame");
	gui_image_animation_player_advance(player,1);
	check(gui_image_animation_player_frame(player)==0,"one millisecond keeps a twenty millisecond frame");
	gui_image_animation_player_advance(player,19);
	check(gui_image_animation_player_frame(player)==0,"the first frame ends exactly on its delay");
	gui_image_animation_player_advance(player,99);
	check(gui_image_animation_player_frame(player)==2,"a large jump reaches the last frame without drift");
	gui_image_animation_player_advance(player,100);
	check(!gui_image_animation_player_playing(player)&&
		gui_image_animation_player_frame(player)==2,
		"loop_count one stops on the last frame after one pass");
	gui_image_animation_player_destroy(player);
	lv_obj_delete(parent);

	gui_image_animation_view rollback={0};
	const uint32_t rollback_delays[]={20,100};
	check(make_view(&rollback,2,1,rollback_delays),"make a rollback clock view");
	player=create_player(&parent,&image,&rollback);
	if(player){
		gui_image_animation_player_advance(player,10);
		gui_image_animation_player_advance(player,5);
		gui_image_animation_player_advance(player,19);
		check(gui_image_animation_player_frame(player)==0,
			"a backward clock never moves or double-counts the animation");
		gui_image_animation_player_advance(player,20);
		check(gui_image_animation_player_frame(player)==1,
			"the clock resumes from the last forward time");
	}else check(false,"create the rollback clock player");
	if(player){
		gui_image_animation_player_destroy(player);
		lv_obj_delete(parent);
	}else{
		gui_image_client_detach_animation(&rollback);
		if(parent)lv_obj_delete(parent);
	}

	gui_image_animation_view twice={0};
	const uint32_t twice_delays[]={20,30,50};
	check(make_view(&twice,3,2,twice_delays),"make a two-pass clock view");
	player=create_player(&parent,&image,&twice);
	if(player){
		gui_image_animation_player_advance(player,100);
		check(gui_image_animation_player_frame(player)==0&&
			gui_image_animation_player_playing(player),
			"the second pass starts exactly on time");
		gui_image_animation_player_advance(player,100+99);
		check(gui_image_animation_player_frame(player)==2,
			"a large jump crosses the second pass without drift");
		gui_image_animation_player_advance(player,200);
		check(!gui_image_animation_player_playing(player)&&
			gui_image_animation_player_frame(player)==2,
			"a large jump stops at the end of the last requested pass");
	}else check(false,"create the two-pass clock player");
	if(player){
		gui_image_animation_player_destroy(player);
		lv_obj_delete(parent);
	}else{
		gui_image_client_detach_animation(&twice);
		if(parent)lv_obj_delete(parent);
	}
}

static void test_existing_source(void){
	static uint32_t previous_pixels[32];
	static const lv_image_dsc_t previous={
		.header={
			.magic=LV_IMAGE_HEADER_MAGIC,
			.cf=LV_COLOR_FORMAT_ARGB8888,
			.w=4,
			.h=2,
			.stride=16,
		},
		.data_size=sizeof(previous_pixels),
		.data=(const uint8_t*)previous_pixels,
	};
	gui_image_animation_view view={0};
	gui_image_animation_player*player;
	lv_obj_t*parent,*image;
	const uint32_t delays[]={20,20};
	check(make_view(&view,2,1,delays),"make a view for an image with a source");
	parent=lv_obj_create(lv_screen_active());
	image=parent?lv_image_create(parent):NULL;
	if(image)lv_image_set_src(image,&previous);
	player=image?gui_image_animation_player_create(image,&view):NULL;
	check(player&&gui_image_animation_player_frame(player)==0&&
		lv_image_get_src(image)!=&previous,
		"a player replaces an image's existing source with its first frame");
	if(player)gui_image_animation_player_destroy(player);
	else gui_image_client_detach_animation(&view);
	if(parent)lv_obj_delete(parent);
}

int main(void){
	if(aux_lv_init()<0)return 1;
	test_display();
	test_finite();
	test_pause();
	test_infinite_and_static();
	test_clock();
	test_existing_source();
	aux_lv_deinit();
	printf("gui-image-animation-selftest: %u failure(s)\n",failures);
	return failures?1:0;
}
