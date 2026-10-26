/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../lvgl-gfx2d.h"
#include"window-fake.h"
#include<draw/lv_draw_private.h>
#include<display/lv_display_private.h>
#include<core/lv_refr_private.h>
#include<gui/lvgl-window.h>
#include<gui/gfx2d-client.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/gfx2d.h>
#include<unistd.h>
#include<sys/mman.h>

typedef struct gfx_fake{
	uint32_t bo;
	uint64_t sequence;
	unsigned imports,submits,waits,creates,masks,borders,operations,shared;
	struct{
		int fd;
		uint8_t*data;
		size_t size,stride;
	}buffers[32];
}gfx_fake;

static unsigned passed,failed;

static bool missing_glyph(const lv_font_t*font,lv_font_glyph_dsc_t*dsc,uint32_t letter,uint32_t next){
	(void)font;(void)dsc;(void)letter;(void)next;
	return false;
}

static void check(bool ok,const char*name){
	if(ok)passed++;
	else{failed++;printf("FAIL: %s\n",name);}
}

static void finish(lv_layer_t*layer){
	while(layer->draw_task_head){
		lv_draw_wait_for_finish();
		lv_draw_dispatch();
		if(layer->draw_task_head)lv_draw_dispatch_wait_for_request();
	}
}

static void reply_int(gui_window_answer*answer,const char*key,int64_t value){
	ipcbus_writer*writer=gui_window_answer_begin(answer);
	ipcbus_write_key(writer,key);
	ipcbus_write_int(writer,value);
	(void)gui_window_answer_finish(answer);
}

static int gfx_hook(window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer){
	gfx_fake*state=fake->hook_opaque;
	if(!strcmp(method,"BoImport")){
		int64_t width,height,stride,format;
		if(!ipcbus_view_get(args,"shm").at||
			!window_fake_arg_int(args,"width",&width)||!window_fake_arg_int(args,"height",&height)||
			!window_fake_arg_int(args,"stride",&stride)||!window_fake_arg_int(args,"format",&format)||
			width!=(int64_t)fake->info.width||height!=(int64_t)fake->info.height||
			stride!=(int64_t)fake->info.stride||format!=FORMAT_BGRA8888){errno=EINVAL;return -1;}
		state->bo=1,state->imports++;
		ipcbus_writer*writer=gui_window_answer_begin(answer);
		ipcbus_write_key(writer,"bo");
		ipcbus_write_int(writer,state->bo);
		ipcbus_write_key(writer,"stride");
		ipcbus_write_int(writer,stride);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"BoCreate")){
		int64_t width,height,format;
		if(!window_fake_arg_int(args,"width",&width)||!window_fake_arg_int(args,"height",&height)||
			!window_fake_arg_int(args,"format",&format)||state->creates>=30)return -1;
		state->creates++;
		unsigned id=state->creates+1;
		state->buffers[id].stride=width*(format==FORMAT_A8?1:4);
		state->buffers[id].size=state->buffers[id].stride*height;
		state->buffers[id].fd=ipcbus_shm_create("gfx-fake",state->buffers[id].size,(void**)&state->buffers[id].data);
		if(state->buffers[id].fd<0)return -1;
		ipcbus_writer*writer=gui_window_answer_begin(answer);
		ipcbus_write_key(writer,"bo");
		ipcbus_write_int(writer,id);
		ipcbus_write_key(writer,"stride");
		ipcbus_write_int(writer,state->buffers[id].stride);
		ipcbus_write_key(writer,"shm");
		ipcbus_write_shm(writer,dup(state->buffers[id].fd),0,state->buffers[id].size,true);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"BoRelease"))return 0;
	if(!strcmp(method,"Submit")){
		const void*data;
		void*shared=NULL;
		ipcbus_shm_ref ref;
		size_t length;
		const struct gfx2d_cmd*ops;
		int64_t version;
		if(!window_fake_arg_int(args,"version",&version)||version!=GFX2D_ABI_VERSION){errno=EINVAL;return -1;}
		data=ipcbus_view_blob(ipcbus_view_get(args,"ops"),&length);
		if(!data&&window_fake_arg_shm(args,"ops_shm",&ref,&shared)){
			data=shared,length=ref.size,state->shared++;
		}
		if(!data||length%sizeof(*ops)){errno=EINVAL;return -1;}
		ops=data;
		for(size_t i=0;i<length/sizeof(*ops);i++){
			const struct gfx2d_cmd*op=&ops[i];
			if(op->dst!=state->bo||op->to.x+op->to.w>fake->info.width||op->to.y+op->to.h>fake->info.height){errno=EINVAL;return -1;}
			if(op->op==GFX2D_ROUND_RECT)for(uint32_t y=0;y<op->to.h;y++)for(uint32_t x=0;x<op->to.w;x++)
				memcpy(fake->pixels+(op->to.y+y)*fake->info.stride+(op->to.x+x)*4,&op->argb,4);
			if(op->op==GFX2D_AFFINE){
				if(op->paint.matrix[0]!=65536||op->paint.matrix[4]!=65536||op->paint.matrix[1]||
					op->paint.matrix[3]||op->paint.matrix[2]||op->paint.matrix[5]){errno=EINVAL;return -1;}
				for(uint32_t y=0;y<op->to.h;y++)
					memcpy(fake->pixels+(op->to.y+y)*fake->info.stride+op->to.x*4,
						state->buffers[op->src].data+(op->from.y+y)*state->buffers[op->src].stride+op->from.x*4,op->to.w*4);
			}
			if(op->op==GFX2D_MASK)state->masks++;
			if(op->op==GFX2D_BORDER)state->borders++;
		}
		state->sequence++,state->submits++,state->operations+=length/sizeof(*ops);
		if(shared)(void)ipcbus_shm_unmap(&ref,shared);
		reply_int(answer,"seq",(int64_t)state->sequence);
		return 0;
	}
	if(!strcmp(method,"Wait")){
		state->waits++;
		ipcbus_writer*writer=gui_window_answer_begin(answer);
		ipcbus_write_key(writer,"hardware");ipcbus_write_int(writer,0);
		ipcbus_write_key(writer,"software");ipcbus_write_int(writer,state->operations);
		return gui_window_answer_finish(answer);
	}
	return WINDOW_FAKE_UNHANDLED;
}

static void test_default_fill(void){
	window_fake*fake;
	gfx_fake gfx={0};
	struct aux_lv_window_create options={.width=256,.height=256,.ops=&window_fake_ops};
	aux_lv_window*window;
	lv_display_t*display;
	lv_layer_t*layer;
	lv_draw_task_t*task;
	lv_draw_fill_dsc_t*fill;
	lv_area_t area={0,0,255,255};
	uint32_t expected;

	check(aux_lv_gfx2d_init()!=NULL,"gfx2d draw unit is enabled by default");
	if(!(fake=calloc(1,sizeof(*fake)))){check(false,"allocates the test window");return;}
	window_fake_init(fake,256,256);
	fake->caps.supported_formats|=WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGRA8888);
	fake->hook=gfx_hook,fake->hook_opaque=&gfx;
	options.ops_opaque=fake;
	window=aux_lv_window_create(&options);
	check(window!=NULL,"default gfx2d creates a direct LVGL window");
	if(!window)goto out;
	display=aux_lv_window_display(window);
	lv_refr_set_disp_refreshing(display);
	layer=display->layer_head;
	layer->draw_buf=display->buf_act;
	layer->buf_area=area,layer->_clip_area=area,layer->phy_clip_area=area;
	task=lv_draw_add_task(layer,&area);
	fill=lv_malloc(sizeof(*fill));
	if(!task||!fill){check(false,"allocates an LVGL fill task");goto destroy;}
	lv_draw_fill_dsc_init(fill);
	fill->color=lv_color_hex(0x638ac4);
	task->draw_dsc=fill,task->type=LV_DRAW_TASK_TYPE_FILL;
	lv_draw_finalize_task_creation(layer,task);
	finish(layer);
	expected=0xff000000U|lv_color_to_u32(lv_color_hex(0x638ac4));
	check(gfx.imports==1&&gfx.submits==1,"fill tasks use the versioned gfx2d path without a size threshold");
	uint32_t first_pixel=0;
	memcpy(&first_pixel,fake->pixels,4);
	if(first_pixel!=expected)printf("gfx2d fill: first=%#x expected=%#x cf=%u stride=%u\n",
		first_pixel,expected,layer->color_format,layer->draw_buf->header.stride);
	check(
		!memcmp(fake->pixels,&expected,sizeof(expected))&&
		!memcmp(fake->pixels+(fake->info.height-1)*fake->info.stride+(fake->info.width-1)*4,&expected,sizeof(expected)),
		"gfx2d fill writes the direct LVGL window buffer");
	lv_draw_dispatch();
	lv_draw_image_dsc_t*draw=lv_malloc(sizeof(*draw));
	uint32_t*data=lv_malloc(256U*256U*4U);
	if(!draw||!data){check(false,"allocates the image task");lv_free(draw);lv_free(data);goto destroy;}
	for(unsigned i=0;i<256U*256U;i++)data[i]=0xff3871a9;
	lv_image_dsc_t image={.header={.magic=LV_IMAGE_HEADER_MAGIC,.cf=LV_COLOR_FORMAT_ARGB8888,
		.w=256,.h=256,.stride=1024},.data_size=256U*256U*4U,.data=(uint8_t*)data};
	lv_draw_image_dsc_init(draw);
	draw->src=&image;
	task=lv_draw_add_task(layer,&area);
	task->draw_dsc=draw,task->type=LV_DRAW_TASK_TYPE_IMAGE;
	lv_draw_finalize_task_creation(layer,task);
	finish(layer);
	check(gfx.imports==1&&gfx.submits==2,
		"default image task imports its window and submits through the client transport");
	check(!memcmp(fake->pixels,data,4)&&!memcmp(fake->pixels+fake->info.stride*255+255*4,data,4),
		"default gfx2d image writes the shared root buffer");
	data[0]=0xffa96237;
	draw=lv_malloc(sizeof(*draw));
	lv_draw_image_dsc_init(draw);
	draw->src=&image;
	task=lv_draw_add_task(layer,&area);
	task->draw_dsc=draw,task->type=LV_DRAW_TASK_TYPE_IMAGE;
	lv_draw_finalize_task_creation(layer,task);
	finish(layer);
	check(gfx.creates==1&&gfx.imports==1&&gfx.submits==3&&
		!memcmp(fake->pixels,data,4),"retained source BO detects mutable image bytes and reuses both imports");
	aux_lv_gfx2d_stats stats={0};
	check(!aux_lv_gfx2d_get_stats(display,&stats)&&stats.cpu_tasks==3&&!stats.gpu_tasks&&!stats.software_tasks,
		"CPU queue execution is counted separately from GPU and LVGL software tasks");
	lv_draw_label_dsc_t label;
	lv_draw_label_dsc_init(&label);
	label.text="GPU glyphs",label.font=LV_FONT_DEFAULT;
	lv_draw_label(layer,&label,&area);
	finish(layer);
	check(gfx.masks>0,"label glyphs are batched as A8 atlas coverage commands");
	lv_font_t missing={.get_glyph_dsc=missing_glyph,.line_height=12,.base_line=2};
	label.font=&missing,label.text="X";
	lv_draw_label(layer,&label,&area);
	finish(layer);
	check(gfx.borders>0,"missing glyphs retain their placeholder border through gfx2d");
	unsigned before=gfx.submits;
	lv_draw_rect_dsc_t solid;
	lv_area_t small={0,0,3,3};
	lv_draw_rect_dsc_init(&solid);
	solid.bg_color=lv_color_hex(0x123456);
	lv_draw_rect(layer,&solid,&small);
	solid.bg_color=lv_color_hex(0x345678);
	lv_draw_rect(layer,&solid,&small);
	check(gfx.submits==before,"overlapping tasks remain queued until the draw unit waits");
	finish(layer);
	expected=0xff345678;
	check(gfx.submits==before+1&&!memcmp(fake->pixels,&expected,4),
		"one gfx2d submission preserves ordered overlapping tasks");
	before=gfx.submits;
	lv_draw_image_dsc_t versioned;
	lv_draw_image_dsc_init(&versioned);
	versioned.src=&image;
	lv_draw_image(layer,&versioned,&area);
	uint32_t previous=data[0];
	data[0]=0xff192837;
	lv_draw_image(layer,&versioned,&area);
	check(gfx.submits==before+1&&!memcmp(fake->pixels,&previous,4),
		"changing a queued image executes its previous cached contents first");
	finish(layer);
	check(gfx.submits==before+2&&!memcmp(fake->pixels,data,4),
		"the next image draw observes the new cached contents");
	unsigned alias_submits=gfx.submits;
	solid.bg_color=lv_color_hex(0x7a3412);
	lv_draw_rect(layer,&solid,&small);
	lv_image_dsc_t alias={.header={.magic=LV_IMAGE_HEADER_MAGIC,.cf=LV_COLOR_FORMAT_ARGB8888,
		.w=4,.h=4,.stride=fake->info.stride},.data_size=fake->info.map_size,.data=fake->pixels};
	draw=lv_malloc(sizeof(*draw));
	lv_draw_image_dsc_init(draw);
	draw->src=&alias;
	task=lv_draw_add_task(layer,&small);
	task->draw_dsc=draw,task->type=LV_DRAW_TASK_TYPE_IMAGE;
	lv_draw_finalize_task_creation(layer,task);
	finish(layer);
	check(gfx.submits==alias_submits+2&&!memcmp(fake->pixels,(uint32_t[]){0xff7a3412},4),
		"an image reading the root buffer observes queued destination writes before caching");
	unsigned submitted=gfx.submits;
	fake->fail_method="Submit",fake->fail_errno=EPIPE;
	data[0]=0xff6a21b4;
	draw=lv_malloc(sizeof(*draw));
	lv_draw_image_dsc_init(draw);
	draw->src=&image;
	task=lv_draw_add_task(layer,&area);
	task->draw_dsc=draw,task->type=LV_DRAW_TASK_TYPE_IMAGE;
	lv_draw_finalize_task_creation(layer,task);
	finish(layer);
	check(gfx.submits==submitted&&!memcmp(fake->pixels,data,4),
		"transport loss falls back to software while preserving the image task");
	check(!aux_lv_gfx2d_get_stats(display,&stats)&&stats.software_tasks>0&&!stats.gpu_tasks,
		"transport fallback increments the actual software task counter");
	fake->fail_method=NULL;
	gui_gfx2d_list large={0};
	struct gfx2d_cmd command={.op=GFX2D_FILL,.dst=gfx.bo,.to={0,0,1,1}};
	uint64_t release=0;
	int result=0;
	for(unsigned i=0;i<GFX2D_MAX_OPS&&!result;i++)result=gui_gfx2d_record(&large,&command);
	if(!result)result=gui_gfx2d_submit(aux_lv_window_client(window),&large,NULL,0,&release);
	check(!result&&gfx.shared==1&&release==gfx.sequence,
		"a full command list uses shared memory beyond the IPC payload limit");
	check(gui_gfx2d_record(&large,&command)<0&&errno==E2BIG,
		"recording rejects commands beyond the list limit");
	gui_gfx2d_fini(&large);
	lv_free(data);
destroy:
	lv_refr_set_disp_refreshing(NULL);
	aux_lv_window_destroy(window);
out:
	window_fake_fini(fake);
	free(fake);
	for(unsigned i=0;i<sizeof(gfx.buffers)/sizeof(gfx.buffers[0]);i++)if(gfx.buffers[i].data){
		munmap(gfx.buffers[i].data,gfx.buffers[i].size);close(gfx.buffers[i].fd);
	}
}

int main(void){
	unsetenv("AUX_LV_GFX2D");
	if(aux_lv_init()<0)return 1;
	test_default_fill();
	aux_lv_deinit();
	printf("gui-gfx2d-selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
