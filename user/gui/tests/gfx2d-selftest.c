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
#include<fcntl.h>
#include<sys/mman.h>

#define GFX_FAKE_BUFFERS 96U

typedef struct gfx_fake{
	uint32_t bo;
	uint64_t sequence;
	unsigned imports,submits,waits,creates,masks,borders,operations,shared,converts;
	unsigned interruptions;
	unsigned checks;
	unsigned images;
	uint32_t image_values[GFX_FAKE_BUFFERS];
	uint8_t mask_values[16];
	bool validated,limited,reject_check,revoke_release,real_revoke;
	bool fail_bo_create,fail_bo_import,fail_wait;
	int bo_create_error_fd,bo_import_error_fd,wait_error_fd;
	int revoke_error_fd;
	uint32_t revoked_bo;
	struct{
		int fd;
		uint8_t*data;
		size_t size,stride;
		uint32_t format;
	}buffers[GFX_FAKE_BUFFERS];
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

static void test_task_queue(void){
	lv_layer_t layer={0};
	lv_area_t area={0,0,3,3};
	lv_draw_task_t*a=lv_draw_add_task(&layer,&area),*b=lv_draw_add_task(&layer,&area);
	lv_draw_task_t*c=lv_draw_add_task(&layer,&area);
	a->state=c->state=LV_DRAW_TASK_STATE_READY,b->state=LV_DRAW_TASK_STATE_WAITING;
	lv_draw_dispatch_layer(NULL,&layer);
	check(layer.draw_task_head==b&&layer.draw_task_tail==b&&!b->next,
		"out-of-order task retirement preserves the surviving queue");
	a=lv_draw_add_task(&layer,&area);
	a->state=LV_DRAW_TASK_STATE_WAITING,b->state=LV_DRAW_TASK_STATE_READY;
	lv_draw_dispatch_layer(NULL,&layer);
	check(layer.draw_task_head==a&&layer.draw_task_tail==a&&!a->next,
		"appending after tail retirement retains the new task");
	a->state=LV_DRAW_TASK_STATE_READY;
	lv_draw_dispatch_layer(NULL,&layer);
	check(!layer.draw_task_head&&!layer.draw_task_tail,"retiring the last task clears the queue");
	a=lv_draw_add_task(&layer,&area);
	check(layer.draw_task_head==a&&layer.draw_task_tail==a&&!a->next,
		"a drained layer can record a new frame");
	a->state=LV_DRAW_TASK_STATE_READY;
	lv_draw_dispatch_layer(NULL,&layer);
}

static void reply_int(gui_window_answer*answer,const char*key,int64_t value){
	ipcbus_writer*writer=gui_window_answer_begin(answer);
	ipcbus_write_key(writer,key);
	ipcbus_write_int(writer,value);
	(void)gui_window_answer_finish(answer);
}

static int gfx_error_answer(gui_window_answer*answer,int*fd,const char*name){
	void*data;
	int source=ipcbus_shm_create(name,16,&data);
	if(source<0)return -1;
	(void)munmap(data,16);
	*fd=dup(source);
	close(source);
	if(*fd<0)return -1;
	ipcbus_writer*writer=gui_window_answer_begin(answer);
	if(!writer){close(*fd);*fd=-1;return -1;}
	ipcbus_write_key(writer,"shm");
	ipcbus_write_shm(writer,*fd,0,16,true);
	(void)gui_window_answer_finish(answer);
	errno=EIO;
	return -1;
}

static int gfx_hook(window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer){
	gfx_fake*state=fake->hook_opaque;
	if(!strcmp(method,"Gfx2dInfo")){
		ipcbus_writer*w=gui_window_answer_begin(answer);
		ipcbus_write_key(w,"version");ipcbus_write_int(w,GFX2D_ABI_VERSION);
		ipcbus_write_key(w,"engines");ipcbus_write_array_begin(w);ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"version");ipcbus_write_int(w,GFX2D_ABI_VERSION);
		ipcbus_write_key(w,"validated");ipcbus_write_bool(w,state->validated);
		ipcbus_write_key(w,"caps");ipcbus_write_int(w,state->limited?GFX2D_CAP(GFX2D_FILL):GFX2D_CAP_ALL);
		ipcbus_write_key(w,"formats");ipcbus_write_int(w,(1ULL<<FORMAT_BGRA8888)|(1ULL<<FORMAT_A8));
		ipcbus_write_map_end(w);ipcbus_write_array_end(w);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"Check")){
		state->checks++;
		if(state->reject_check){errno=ENOTSUP;return -1;}
		return 0;
	}
	if(!strcmp(method,"BoImport")){
		int64_t width,height,stride,format;
		if(state->fail_bo_import){
			state->fail_bo_import=false;
			return gfx_error_answer(answer,&state->bo_import_error_fd,"gfx-fail-import");
		}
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
		if(state->fail_bo_create){
			state->fail_bo_create=false;
			return gfx_error_answer(answer,&state->bo_create_error_fd,"gfx-fail-create");
		}
		if(!window_fake_arg_int(args,"width",&width)||!window_fake_arg_int(args,"height",&height)||
			!window_fake_arg_int(args,"format",&format)||state->creates>=94)return -1;
		state->creates++;
		unsigned id=state->creates+1;
		state->buffers[id].stride=width*(format==FORMAT_A8?1:4);
		state->buffers[id].format=format;
		if(format==FORMAT_BGR565)state->buffers[id].stride=(width*2+3)&~3U;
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
	if(!strcmp(method,"BoRelease")){
		int64_t bo;
		if(!window_fake_arg_int(args,"bo",&bo)||bo<=0||bo>=32){errno=EINVAL;return -1;}
		if(state->real_revoke&&state->buffers[bo].data){
			state->real_revoke=false;
			state->revoke_error_fd=dup(state->buffers[bo].fd);
			munmap(state->buffers[bo].data,state->buffers[bo].size);
			close(state->buffers[bo].fd);
			state->buffers[bo].data=NULL,state->buffers[bo].fd=-1;
			state->revoked_bo=(uint32_t)bo;
			return 0;
		}
		if(state->revoke_release){
			state->revoke_release=false;
			ipcbus_writer*writer=gui_window_answer_begin(answer);
			if(!writer||state->revoke_error_fd<0)return -1;
			ipcbus_write_key(writer,"bo");
			ipcbus_write_int(writer,bo);
			ipcbus_write_key(writer,"shm");
			ipcbus_write_shm(writer,state->revoke_error_fd,0,state->buffers[bo].size,true);
			(void)gui_window_answer_finish(answer);
			errno=ENOENT;
			return -1;
		}
		return 0;
	}
	if(!strcmp(method,"Submit")){
		const void*data;
		void*shared=NULL;
		ipcbus_shm_ref ref;
		size_t length;
		const struct gfx2d_cmd*ops;
		int64_t version;
		bool preflight = false;
		if(!window_fake_arg_int(args,"version",&version)||version!=GFX2D_ABI_VERSION){errno=EINVAL;return -1;}
		if (ipcbus_view_bool(ipcbus_view_get(args, "check"), &preflight) && preflight) {
			state->checks++;
			if (state->reject_check) {
				errno = ENOTSUP;
				return -1;
			}
		}
		data=ipcbus_view_blob(ipcbus_view_get(args,"ops"),&length);
		if(!data&&window_fake_arg_shm(args,"ops_shm",&ref,&shared)){
			data=shared,length=ref.size,state->shared++;
		}
		if(!data||length%sizeof(*ops)){errno=EINVAL;return -1;}
		ops=data;
		for(size_t i=0;i<length/sizeof(*ops);i++){
			const struct gfx2d_cmd*op=&ops[i];
			if(op->dst>=96||(!state->buffers[op->dst].data&&op->dst!=state->bo)){errno=EINVAL;return -1;}
			uint8_t*destination=op->dst==state->bo?fake->pixels:state->buffers[op->dst].data;
			size_t stride=op->dst==state->bo?fake->info.stride:state->buffers[op->dst].stride;
			size_t height=op->dst==state->bo?fake->info.height:state->buffers[op->dst].size/stride;
			if(op->to.x+op->to.w>stride/4||op->to.y+op->to.h>height){errno=EINVAL;return -1;}
			if(op->op==GFX2D_FILL||op->op==GFX2D_ROUND_RECT)
				for(uint32_t y=0;y<op->to.h;y++)for(uint32_t x=0;x<op->to.w;x++)
					memcpy(destination+(op->to.y+y)*stride+(op->to.x+x)*4,&op->argb,4);
			if(op->op==GFX2D_COPY||op->op==GFX2D_BLEND){
				if(op->src>=96||!state->buffers[op->src].data){errno=EINVAL;return -1;}
				if(op->from.w!=op->to.w||op->from.h!=op->to.h){errno=EINVAL;return -1;}
				if(state->images<96)memcpy(&state->image_values[state->images],
					state->buffers[op->src].data+op->from.y*state->buffers[op->src].stride+op->from.x*4,4);
				state->images++;
				for(uint32_t y=0;y<op->to.h;y++)
					memcpy(destination+(op->to.y+y)*stride+op->to.x*4,
						state->buffers[op->src].data+(op->from.y+y)*state->buffers[op->src].stride+op->from.x*4,
						op->to.w*4);
			}
			if(op->op==GFX2D_AFFINE){
				if(op->paint.matrix[0]!=65536||op->paint.matrix[4]!=65536||op->paint.matrix[1]||
					op->paint.matrix[3]){errno=EINVAL;return -1;}
				int32_t sx=op->to.x+op->paint.matrix[2]/65536,sy=op->to.y+op->paint.matrix[5]/65536;
				if(sx<0||sy<0||(uint32_t)sx+op->to.w>op->from.w||(uint32_t)sy+op->to.h>op->from.h)return -1;
				if(state->images<96)memcpy(&state->image_values[state->images],
					state->buffers[op->src].data+sy*state->buffers[op->src].stride+sx*4,4);
				state->images++;
				for(uint32_t y=0;y<op->to.h;y++)
					memcpy(destination+(op->to.y+y)*stride+op->to.x*4,
						state->buffers[op->src].data+(sy+y)*state->buffers[op->src].stride+sx*4,op->to.w*4);
			}
			if(op->op==GFX2D_CONVERT){
				if(state->buffers[op->src].format!=FORMAT_BGR565)return -1;
				state->converts++;
				for(uint32_t y=0;y<op->to.h;y++)for(uint32_t x=0;x<op->to.w;x++){
					uint16_t value;
					memcpy(&value,state->buffers[op->src].data+y*state->buffers[op->src].stride+x*2,2);
					uint32_t pixel=0xff000000U|((value>>11)*255/31<<16)|
						(((value>>5)&63)*255/63<<8)|((value&31)*255/31);
					memcpy(destination+y*stride+x*4,&pixel,4);
				}
			}
			if(op->op==GFX2D_MASK){
				if(state->masks<16)state->mask_values[state->masks]=
					state->buffers[op->src].data[op->from.y*state->buffers[op->src].stride+op->from.x];
				state->masks++;
			}
			if(op->op==GFX2D_BORDER)state->borders++;
		}
		state->sequence++,state->submits++,state->operations+=length/sizeof(*ops);
		if(shared)(void)ipcbus_shm_unmap(&ref,shared);
		reply_int(answer,"seq",(int64_t)state->sequence);
		return 0;
	}
	if(!strcmp(method,"Wait")){
		state->waits++;
		if(state->fail_wait){
			state->fail_wait=false;
			return gfx_error_answer(answer,&state->wait_error_fd,"gfx-fail-wait");
		}
		if(state->interruptions){state->interruptions--;errno=EINTR;return -1;}
		ipcbus_writer*writer=gui_window_answer_begin(answer);
		ipcbus_write_key(writer,"hardware");ipcbus_write_int(writer,0);
		ipcbus_write_key(writer,"software");ipcbus_write_int(writer,state->operations);
		return gui_window_answer_finish(answer);
	}
	return WINDOW_FAKE_UNHANDLED;
}

static void test_default_fill(void){
	window_fake*fake;
	static gfx_fake gfx;
	struct aux_lv_window_create options={.width=256,.height=256,.ops=&window_fake_ops};
	aux_lv_window*window;
	lv_display_t*display;
	lv_layer_t*layer;
	lv_draw_task_t*task;
	lv_draw_fill_dsc_t*fill;
	lv_area_t area={0,0,255,255};
	uint32_t expected;

	memset(&gfx, 0, sizeof(gfx));
	gfx.interruptions = 3;
	gfx.revoke_error_fd = gfx.bo_create_error_fd =
		gfx.bo_import_error_fd = gfx.wait_error_fd = -1;
	check(aux_lv_gfx2d_init()!=NULL,"gfx2d draw unit can be explicitly enabled");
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
	check(gfx.waits==4&&gfx.submits==1&&!gfx.interruptions,
		"interrupted fence waits retry the accepted sequence without resubmitting drawing");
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
	check(!aux_lv_gfx2d_get_stats(display,&stats)&&stats.cpu_tasks==3&&!stats.gpu_tasks&&!stats.software_tasks&&
		stats.cpu_by_type[LV_DRAW_TASK_TYPE_FILL]==1&&stats.cpu_by_type[LV_DRAW_TASK_TYPE_IMAGE]==2,
		"CPU queue execution is counted separately from GPU and LVGL software tasks");
	lv_draw_image_dsc_t opaque;
	lv_draw_image_dsc_init(&opaque);
	opaque.src=&image,image.header.cf=LV_COLOR_FORMAT_XRGB8888;
	for(unsigned i=0;i<2;i++){
		data[0]=(i?0x7f000000U:0)|0x345678U;
		lv_draw_image(layer,&opaque,&area);
		finish(layer);
		check(gfx.creates==1&&!memcmp(fake->pixels,(uint32_t[]){0xff345678},4),
			"retained XRGB sources ignore padding alpha and keep opaque output");
	}
	image.header.cf=LV_COLOR_FORMAT_ARGB8888,data[0]=0xff345678;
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
	check(!aux_lv_gfx2d_get_stats(display,&stats)&&stats.software_tasks>0&&!stats.gpu_tasks&&
		stats.software_by_type[LV_DRAW_TASK_TYPE_IMAGE]==1&&!stats.software_by_type[LV_DRAW_TASK_TYPE_FILL],
		"transport fallback counts the actual software task by draw-task type");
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
	gui_gfx_bo failed_bo={.shm.fd=-1};
	gfx.fail_bo_create=true;
	check(gui_gfx2d_bo_create(aux_lv_window_client(window),4,4,0,FORMAT_BGRA8888,
		&failed_bo)<0&&errno==EIO&&gfx.bo_create_error_fd>=0&&
		fcntl(gfx.bo_create_error_fd,F_GETFD)<0,
		"failed BoCreate releases its held answer");
	if(gfx.bo_create_error_fd>=0&&fcntl(gfx.bo_create_error_fd,F_GETFD)<0)
		gfx.bo_create_error_fd=-1;
	void*import_data;
	ipcbus_shm_ref import_shm={.fd=ipcbus_shm_create("gfx-fail-input",64,&import_data),
		.offset=0,.size=64,.writable=true};
	if(import_shm.fd>=0)(void)munmap(import_data,64);
	gfx.fail_bo_import=true;
	check(import_shm.fd>=0&&gui_gfx2d_bo_import(aux_lv_window_client(window),&import_shm,
		4,4,16,FORMAT_BGRA8888,&failed_bo)<0&&errno==EIO&&
		gfx.bo_import_error_fd>=0&&fcntl(gfx.bo_import_error_fd,F_GETFD)<0,
		"failed BoImport releases its held answer");
	if(gfx.bo_import_error_fd>=0&&fcntl(gfx.bo_import_error_fd,F_GETFD)<0)
		gfx.bo_import_error_fd=-1;
	if(import_shm.fd>=0)close(import_shm.fd);
	gfx.fail_wait=true;
	uint64_t failed_hardware=0,failed_software=0;
	check(gui_gfx2d_wait_stats(aux_lv_window_client(window),gfx.sequence,0,
		&failed_hardware,&failed_software)<0&&errno==EIO&&gfx.wait_error_fd>=0&&
		fcntl(gfx.wait_error_fd,F_GETFD)<0,
		"failed Wait releases its held answer");
	if(gfx.wait_error_fd>=0&&fcntl(gfx.wait_error_fd,F_GETFD)<0)
		gfx.wait_error_fd=-1;
	gui_gfx_bo revoked={.shm.fd=-1};
	int revoked_fd=-1;
	if(!gui_gfx2d_bo_create(aux_lv_window_client(window),4,4,0,FORMAT_BGRA8888,&revoked))
		revoked_fd=revoked.shm.fd;
	gfx.real_revoke=true;
	gui_window_answer revoke_answer={0};
	ipcbus_writer revoke_writer;
	ipcbus_writer_init(&revoke_writer,NULL,0);
	ipcbus_write_map_begin(&revoke_writer);
	ipcbus_write_key(&revoke_writer,"client");
	ipcbus_write_int(&revoke_writer,aux_lv_window_client(window)->id);
	ipcbus_write_key(&revoke_writer,"bo");
	ipcbus_write_int(&revoke_writer,revoked.id);
	result=gui_window_client_call_writer(aux_lv_window_client(window),"BoRelease",
		&revoke_writer,&revoke_answer);
	gui_window_answer_release(aux_lv_window_client(window),&revoke_answer);
	check(!result&&gfx.revoked_bo==revoked.id,
		"same-bus BoRelease revokes an existing libgui buffer handle");
	gfx.revoke_release=true;
	result=gui_gfx2d_bo_release(aux_lv_window_client(window),&revoked);
	check(result<0&&errno==ENOENT&&!revoked.id&&revoked.shm.fd<0&&
		(revoked_fd<0||fcntl(revoked_fd,F_GETFD)<0)&&
		(gfx.revoke_error_fd<0||fcntl(gfx.revoke_error_fd,F_GETFD)<0),
		"revoked gfx2d handles release the error answer and local map/file");
	lv_free(data);
destroy:
	lv_refr_set_disp_refreshing(NULL);
	aux_lv_window_destroy(window);
out:
	window_fake_fini(fake);
	free(fake);
	for(unsigned i=0;i<GFX_FAKE_BUFFERS;i++)if(gfx.buffers[i].data){
		munmap(gfx.buffers[i].data,gfx.buffers[i].size);close(gfx.buffers[i].fd);
	}
	if(gfx.bo_create_error_fd>=0)close(gfx.bo_create_error_fd);
	if(gfx.bo_import_error_fd>=0)close(gfx.bo_import_error_fd);
	if(gfx.wait_error_fd>=0)close(gfx.wait_error_fd);
}

static void(*previous_layer_deinit)(lv_display_t*,lv_layer_t*);
static bool empty_layer_tasks;
static unsigned released_layers;

static unsigned open_descriptors(void){
	unsigned count=0;
	for(int fd=0;fd<512;fd++)if(fcntl(fd,F_GETFD)>=0)count++;
	return count;
}

static void nested_layer_deinit(lv_display_t*display,lv_layer_t*layer){
	empty_layer_tasks&=layer->draw_task_head==NULL;
	released_layers++;
	if(previous_layer_deinit)previous_layer_deinit(display,layer);
}

static void test_nested_layers(bool failure,bool software){
	window_fake*fake=calloc(1,sizeof(*fake));
	static gfx_fake gfx;
	aux_lv_window*window;
	struct aux_lv_window_create options={.width=16,.height=16,.ops=&window_fake_ops,.ops_opaque=fake};
	lv_area_t full={0,0,15,15},small={0,0,3,3};
	lv_draw_rect_dsc_t solid;
	lv_draw_image_dsc_t image;
	aux_lv_gfx2d_stats stats;
	memset(&gfx, 0, sizeof(gfx));
	if(!fake){check(false,"allocates nested layer test state");return;}
	window_fake_init(fake,16,16);
	fake->caps.supported_formats|=WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGRA8888);
	fake->hook=gfx_hook,fake->hook_opaque=&gfx;
	if(!(window=aux_lv_window_create(&options))){check(false,"creates a nested layer window");goto out;}
	unsigned descriptors=open_descriptors();
	lv_display_t*display=aux_lv_window_display(window);
	lv_refr_set_disp_refreshing(display);
	lv_layer_t*root=display->layer_head;
	root->draw_buf=display->buf_act;
	root->buf_area=full,root->_clip_area=full,root->phy_clip_area=full;
	previous_layer_deinit=display->layer_deinit,display->layer_deinit=nested_layer_deinit;
	empty_layer_tasks=true,released_layers=0;
	if(failure)fake->fail_method="Submit",fake->fail_errno=EPIPE;
	unsigned rounds=failure?1:4;
	for(unsigned round=0;round<rounds;round++){
		lv_area_t bounds={0,0,round%2?4:3,round%2?4:3};
		if(software)lv_draw_dispatch_suspend(display);
		lv_draw_rect_dsc_init(&solid);
		solid.bg_color=lv_color_hex(0x123456);
		lv_draw_rect(root,&solid,&bounds);
		lv_layer_t*outer=lv_draw_layer_create(root,LV_COLOR_FORMAT_ARGB8888,&bounds);
		solid.bg_color=lv_color_hex(0x654321);
		lv_draw_rect(outer,&solid,&bounds);
		lv_layer_t*inner=lv_draw_layer_create(outer,LV_COLOR_FORMAT_ARGB8888,&bounds);
		solid.bg_color=lv_color_hex(0x26a451+round);
		lv_draw_rect(inner,&solid,&bounds);
		lv_draw_image_dsc_init(&image);
		image.src=inner;
		lv_draw_layer(outer,&image,&bounds);
		image.src=outer;
		lv_draw_layer(root,&image,&bounds);
		if(software){
			lv_draw_task_t*composition=root->draw_task_head;
			while(composition->next)composition=composition->next;
			composition->preferred_draw_unit_id=1;
			lv_draw_dispatch_resume(display);
		}
		finish(root);
		uint32_t pixel=0xff26a451U+round;
		check(!memcmp(fake->pixels,&pixel,4)&&!root->next&&empty_layer_tasks,
			failure?"failed nested submission waits for software children before releasing layers":
			"nested GPU layers preserve painter order and release completed child tasks");
	}
	check(released_layers==rounds*2,"nested layer cleanup retains the existing deinit callback");
	if(!software)check(open_descriptors()==descriptors+(failure?3:5),"mapped child BOs retain no client file descriptors");
	check(!aux_lv_gfx2d_get_stats(display,&stats)&&
		(failure?(stats.software_tasks>=5&&stats.unknown_tasks==5):
			(gfx.submits==rounds&&gfx.operations==rounds*(software?4:5)&&gfx.creates==4&&
			(software?stats.software_tasks>0:!stats.software_tasks))),
		failure?"nested transport failure preserves every task for software replay":
		software?"software composition observes completed GPU child layers":
		"alternating nested layer sizes reuse resident BOs with one submission per frame");
	if(!failure&&!software){
		unsigned submits=gfx.submits,creates=gfx.creates;
		lv_layer_t*outer=lv_draw_layer_create(root,LV_COLOR_FORMAT_ARGB8888,&small);
		lv_layer_t*inner=lv_draw_layer_create(outer,LV_COLOR_FORMAT_ARGB8888,&small);
		lv_draw_image_dsc_init(&image);
		image.opa=127,image.src=inner;
		lv_draw_layer(outer,&image,&small);
		image.src=outer;
		lv_draw_layer(root,&image,&small);
		finish(root);
		check(!aux_lv_gfx2d_get_stats(display,&stats)&&!stats.software_tasks&&
			gfx.submits==submits&&gfx.creates==creates&&!root->next&&empty_layer_tasks&&
			released_layers==rounds*2+2,"empty translucent layers retire without buffers or software dispatch");
	}
	display->layer_deinit=previous_layer_deinit;
	lv_refr_set_disp_refreshing(NULL);
	aux_lv_window_destroy(window);
out:
	window_fake_fini(fake);
	free(fake);
	for(unsigned i=0;i<GFX_FAKE_BUFFERS;i++)if(gfx.buffers[i].data){
		munmap(gfx.buffers[i].data,gfx.buffers[i].size);close(gfx.buffers[i].fd);
	}
}

static void test_refresh_frame(bool partial){
	window_fake*fake=calloc(1,sizeof(*fake));
	static gfx_fake gfx;
	aux_lv_window*window;
	struct aux_lv_window_create options={.width=31,.height=65,.partial_flush=partial,
		.ops=&window_fake_ops,.ops_opaque=fake};
	memset(&gfx, 0, sizeof(gfx));
	if(!fake){check(false,"allocates refresh test state");return;}
	window_fake_init(fake,31,65);
	fake->stride_pad=16;
	fake->caps.supported_formats|=WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGRA8888);
	fake->hook=gfx_hook,fake->hook_opaque=&gfx;
	if(!(window=aux_lv_window_create(&options))){check(false,"creates a refresh test window");goto out;}
	lv_display_t*display=aux_lv_window_display(window);
	check(partial?display->render_mode==LV_DISPLAY_RENDER_MODE_PARTIAL:
		(display->render_mode==LV_DISPLAY_RENDER_MODE_DIRECT&&display->buf_act->header.stride==fake->info.stride),
		"padded windows keep the requested render mode and buffer stride");
	lv_obj_t*screen=lv_display_get_screen_active(display),*rects[2];
	lv_obj_remove_style_all(screen);
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_bg_color(screen,lv_color_black(),0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	for(unsigned i=0;i<2;i++){
		rects[i]=lv_obj_create(screen);
		lv_obj_remove_style_all(rects[i]);
		lv_obj_set_size(rects[i],4,4);
		lv_obj_set_pos(rects[i],i*12,i*12);
		lv_obj_set_style_bg_color(rects[i],lv_color_hex(0x134577+i),0);
		lv_obj_set_style_bg_opa(rects[i],LV_OPA_COVER,0);
	}
	lv_refr_now(display);
	check((partial?gfx.submits>1:gfx.submits==1)&&!memcmp(fake->pixels,(uint32_t[]){0xff134577},4)&&
		!memcmp(fake->pixels+64*fake->info.stride,(uint32_t[]){0xff000000},4),
		"a padded refresh completes every strip or records the direct frame in one submission");
	unsigned submits=gfx.submits;
	/* Exercise a complete profiling interval before the next refresh. */
	if(!partial&&getenv("AUX_LV_GFX2D_PROFILE"))usleep(1100000);
	for(unsigned i=0;i<2;i++)lv_obj_set_style_bg_color(rects[i],lv_color_hex(0x26a451+i),0);
	lv_refr_now(display);
	check((partial?gfx.submits>submits:gfx.submits>=submits+1)&&
		!memcmp(fake->pixels,(uint32_t[]){0xff26a451},4)&&
		!memcmp(fake->pixels+12*fake->info.stride+12*4,(uint32_t[]){0xff26a452},4)&&
		!memcmp(fake->pixels+8*fake->info.stride+8*4,(uint32_t[]){0xff000000},4),
		"disjoint damage preserves pixels with a padded stride and changing partial geometry");
	aux_lv_window_destroy(window);
out:
	window_fake_fini(fake);
	free(fake);
	for(unsigned i=0;i<GFX_FAKE_BUFFERS;i++)if(gfx.buffers[i].data){
		munmap(gfx.buffers[i].data,gfx.buffers[i].size);close(gfx.buffers[i].fd);
	}
}

static void test_suspended_displays(void){
	window_fake*fakes=calloc(2,sizeof(*fakes));
	static gfx_fake gfx[2];
	aux_lv_window*windows[2]={0};
	lv_display_t*displays[2]={0};
	lv_area_t area={0,0,15,15};
	lv_draw_rect_dsc_t solid;
	memset(gfx, 0, sizeof(gfx));
	if(!fakes){check(false,"allocates suspended display state");return;}
	lv_draw_rect_dsc_init(&solid);
	solid.bg_color=lv_color_hex(0x123456);
	for(unsigned i=0;i<2;i++){
		window_fake_init(&fakes[i],16,16);
		fakes[i].caps.supported_formats|=WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGRA8888);
		fakes[i].hook=gfx_hook,fakes[i].hook_opaque=&gfx[i];
	}
	for(unsigned i=0;i<2;i++){
		struct aux_lv_window_create options={.width=16,.height=16,
			.ops=&window_fake_ops,.ops_opaque=&fakes[i]};
		if(!(windows[i]=aux_lv_window_create(&options))){
			check(false,"creates suspended display windows");goto out;
		}
		displays[i]=aux_lv_window_display(windows[i]);
		lv_layer_t*layer=displays[i]->layer_head;
		layer->draw_buf=displays[i]->buf_act;
		layer->buf_area=area,layer->_clip_area=area,layer->phy_clip_area=area;
	}
	lv_refr_set_disp_refreshing(displays[0]);
	test_task_queue();
	lv_draw_dispatch_suspend(displays[0]);
	lv_draw_dispatch_suspend(displays[0]);
	lv_refr_set_disp_refreshing(displays[0]);
	lv_draw_rect(displays[0]->layer_head,&solid,&area);
	lv_draw_task_t*task=displays[0]->layer_head->draw_task_head;
	check(task&&task->state==LV_DRAW_TASK_STATE_QUEUED&&task->preferred_draw_unit_id,
		"suspended generation evaluates tasks without dispatching them");
	lv_refr_set_disp_refreshing(displays[1]);
	lv_draw_rect(displays[1]->layer_head,&solid,&area);
	finish(displays[1]->layer_head);
	check(gfx[1].submits==1&&!gfx[0].submits,
		"another display progresses while frame generation is suspended");
	lv_draw_dispatch_resume(displays[0]);
	lv_draw_dispatch();
	check(!gfx[0].submits&&task->state==LV_DRAW_TASK_STATE_QUEUED,
		"nested suspension keeps tasks queued until the final resume");
	lv_draw_dispatch_resume(displays[0]);
	finish(displays[0]->layer_head);
	check(gfx[0].submits==1&&!memcmp(fakes[0].pixels,(uint32_t[]){0xff123456},4),
		"resuming frame generation submits its retained tasks once");
out:
	lv_refr_set_disp_refreshing(NULL);
	for(unsigned i=0;i<2;i++){
		if(windows[i])aux_lv_window_destroy(windows[i]);
		window_fake_fini(&fakes[i]);
	}
	free(fakes);
}

static void test_tiled_rgb(void){
	window_fake*fake=calloc(1,sizeof(*fake));
	static gfx_fake gfx;
	aux_lv_window*window;
	struct aux_lv_window_create options={.width=16,.height=16,.ops=&window_fake_ops,.ops_opaque=fake};
	uint16_t data[8]={0xf800,0x07e0,0,0,0x001f,0xffff,0,0};
	memset(&gfx, 0, sizeof(gfx));
	lv_image_dsc_t image={.header={.magic=LV_IMAGE_HEADER_MAGIC,.cf=LV_COLOR_FORMAT_RGB565,
		.w=2,.h=2,.stride=8},.data_size=sizeof(data),.data=(const uint8_t*)data};
	lv_area_t full={0,0,15,15},area={-1,-1,5,5};
	if(!fake){check(false,"allocates tiled image test state");return;}
	window_fake_init(fake,16,16);
	fake->caps.supported_formats|=WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGRA8888);
	fake->hook=gfx_hook,fake->hook_opaque=&gfx;
	if(!(window=aux_lv_window_create(&options))){check(false,"creates a tiled image window");goto out;}
	lv_display_t*display=aux_lv_window_display(window);
	lv_refr_set_disp_refreshing(display);
	lv_layer_t*root=display->layer_head;
	root->draw_buf=display->buf_act,root->buf_area=full,root->_clip_area=full,root->phy_clip_area=full;
	for(unsigned round=0;round<3;round++){
		if(round==2)data[5]=0;
		lv_draw_image_dsc_t*draw=lv_malloc(sizeof(*draw));
		lv_draw_image_dsc_init(draw);
		draw->src=&image,draw->tile=true;
		lv_draw_task_t*task=lv_draw_add_task(root,&area);
		task->draw_dsc=draw,task->type=LV_DRAW_TASK_TYPE_IMAGE;
		lv_draw_finalize_task_creation(root,task);
		finish(root);
		check(gfx.submits==round+1&&gfx.converts==(round==2?2:1)&&
			!memcmp(fake->pixels,(uint32_t[]){round==2?0xff000000:0xffffffff},4)&&
			!memcmp(fake->pixels+4,(uint32_t[]){0xff0000ff},4)&&
			!memcmp(fake->pixels+fake->info.stride,(uint32_t[]){0xff00ff00},4),
			"clipped RGB565 tiles convert on change and share one submission with affine painting");
	}
	lv_refr_set_disp_refreshing(NULL);
	aux_lv_window_destroy(window);
out:
	window_fake_fini(fake);
	free(fake);
	for(unsigned i=0;i<GFX_FAKE_BUFFERS;i++)if(gfx.buffers[i].data){
		munmap(gfx.buffers[i].data,gfx.buffers[i].size);close(gfx.buffers[i].fd);
	}
}

static void test_image_cache(void){
	window_fake*fake=calloc(1,sizeof(*fake));
	static gfx_fake gfx;
	aux_lv_window*window;
	struct aux_lv_window_create options={.width=16,.height=16,.ops=&window_fake_ops,.ops_opaque=fake};
	uint32_t(*data)[16]=calloc(65,sizeof(*data));
	lv_image_dsc_t images[65];
	lv_area_t full={0,0,15,15},area={0,0,1,1};
	memset(&gfx, 0, sizeof(gfx));
	if(!fake||!data){check(false,"allocates image cache test state");free(fake);free(data);return;}
	window_fake_init(fake,16,16);
	fake->caps.supported_formats|=WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGRA8888);
	fake->hook=gfx_hook,fake->hook_opaque=&gfx;
	if(!(window=aux_lv_window_create(&options))){check(false,"creates an image cache window");goto out;}
	lv_display_t*display=aux_lv_window_display(window);
	lv_refr_set_disp_refreshing(display);
	lv_layer_t*root=display->layer_head;
	root->draw_buf=display->buf_act,root->buf_area=full,root->_clip_area=full,root->phy_clip_area=full;
	lv_draw_image_dsc_t draw;
	lv_draw_image_dsc_init(&draw);
	for(unsigned i=0;i<65;i++){
		for(unsigned p=0;p<16;p++)data[i][p]=0xff123400+i;
		images[i]=(lv_image_dsc_t){.header={.magic=LV_IMAGE_HEADER_MAGIC,.cf=LV_COLOR_FORMAT_ARGB8888,
			.w=2,.h=2,.stride=16},.data_size=sizeof(data[i]),.data=(const uint8_t*)data[i]};
		draw.src=&images[i];
		lv_draw_image(root,&draw,&area);
		if(!i)data[0][0]=0xffabcdef;
	}
	check(gfx.submits==1&&gfx.images==64&&gfx.image_values[0]==0xff123400,
		"cache eviction completes queued readers before reusing their image BO");
	finish(root);
	check(gfx.creates==64&&gfx.images==65&&gfx.image_values[64]==0xff123440,
		"image eviction bounds BO storage and uploads the replacement source");
	draw.src=&images[0];
	lv_draw_image(root,&draw,&area);finish(root);
	check(!memcmp(fake->pixels,data[0],4),"a reused source pointer uploads changed bytes after eviction");
	data[0][2]^=0xffffffffU;
	lv_draw_image(root,&draw,&area);finish(root);
	check(!memcmp(fake->pixels,data[0],4)&&!memcmp(fake->pixels+fake->info.stride,data[0]+4,4),
		"cached source comparison ignores row padding and preserves active rows");
	images[0].header.stride=8,data[0][2]=0xff8899aa;
	lv_draw_image(root,&draw,&area);finish(root);
	check(!memcmp(fake->pixels+fake->info.stride,data[0]+2,4),
		"a reused pointer with a new stride refreshes the source layout");
	images[0].header.cf=LV_COLOR_FORMAT_XRGB8888,data[0][0]=0x123456;
	lv_draw_image(root,&draw,&area);finish(root);
	check(!memcmp(fake->pixels,(uint32_t[]){0xff123456},4),"XRGB cache upload forces opaque alpha");
	images[0].header.cf=LV_COLOR_FORMAT_ARGB8888;
	lv_draw_image(root,&draw,&area);finish(root);
	check(!memcmp(fake->pixels,data[0],4),"format changes refresh identical bytes at the same pointer");
	images[0].header.cf=LV_COLOR_FORMAT_RGB565;
	memcpy(data[0],(uint16_t[]){0xf800,0x07e0,0,0,0x001f,0xffff},12);
	lv_draw_image_dsc_t*invalid=lv_malloc(sizeof(*invalid));
	lv_draw_image_dsc_init(invalid);
	invalid->src=&images[0],invalid->pivot.x=1048576,invalid->scale_x=1;
	lv_draw_task_t*task=lv_draw_add_task(root,&area);
	task->draw_dsc=invalid,task->type=LV_DRAW_TASK_TYPE_IMAGE;
	lv_draw_finalize_task_creation(root,task);finish(root);
	aux_lv_gfx2d_stats stats={0};
	check(!aux_lv_gfx2d_get_stats(display,&stats)&&stats.software_tasks==1&&!gfx.converts,
		"rejected image recording discards its conversion before software replay");
	for(unsigned i=0;i<2;i++){lv_draw_image(root,&draw,&area);finish(root);}
	check(gfx.converts==1&&!memcmp(fake->pixels,(uint32_t[]){0xffff0000},4),
		"unchanged RGB565 source bytes reuse the converted cache");
	memcpy(data[0],(uint16_t[]){0x001f},2);
	lv_draw_image(root,&draw,&area);finish(root);
	check(gfx.converts==2&&!memcmp(fake->pixels,(uint32_t[]){0xff0000ff},4),
		"mutated RGB565 bytes refresh the existing conversion");
	images[0].header.cf=LV_COLOR_FORMAT_ARGB8888,images[0].header.w=3,images[0].header.h=1;
	images[0].header.stride=12,data[0][0]=0xff102030,data[0][2]=0xff506070;
	area=(lv_area_t){0,0,2,0};
	lv_draw_image(root,&draw,&area);finish(root);
	check(!memcmp(fake->pixels+8,data[0]+2,4),"geometry changes replace the cached BO and source shadow");
	lv_refr_set_disp_refreshing(NULL);
	aux_lv_window_destroy(window);
out:
	window_fake_fini(fake);free(fake);free(data);
	for(unsigned i=0;i<GFX_FAKE_BUFFERS;i++)if(gfx.buffers[i].data){
		munmap(gfx.buffers[i].data,gfx.buffers[i].size);close(gfx.buffers[i].fd);
	}
}

static unsigned glyph_width=4,glyph_height=4,glyph_calls,glyph_advance;
static uint8_t glyph_value=17;
static bool glyph_changes;

static bool cache_glyph_dsc(const lv_font_t*font,lv_font_glyph_dsc_t*dsc,uint32_t letter,uint32_t next){
	(void)font;(void)next;
	if(letter!='A'&&letter!='B')return false;
	dsc->adv_w=glyph_advance?:glyph_width,dsc->box_w=glyph_width,dsc->box_h=glyph_height;
	dsc->ofs_x=dsc->ofs_y=0,dsc->is_placeholder=false;
	dsc->format=LV_FONT_GLYPH_FORMAT_A8,dsc->gid.index=letter;
	return true;
}

static const void*cache_glyph_bitmap(lv_font_glyph_dsc_t*dsc,lv_draw_buf_t*buf){
	(void)dsc;
	for(unsigned y=0;y<glyph_height;y++)memset(buf->data+y*buf->header.stride,glyph_value,glyph_width);
	glyph_calls++;
	if(glyph_changes)glyph_value=119;
	return buf;
}

static void test_glyph_cache(void){
	window_fake*fake=calloc(1,sizeof(*fake));
	static gfx_fake gfx;
	aux_lv_window*window;
	struct aux_lv_window_create options={.width=16,.height=16,.ops=&window_fake_ops,.ops_opaque=fake};
	lv_area_t full={0,0,15,15};
	lv_font_t font={.get_glyph_dsc=cache_glyph_dsc,.get_glyph_bitmap=cache_glyph_bitmap,.line_height=4};
	memset(&gfx, 0, sizeof(gfx));
	if(!fake){check(false,"allocates glyph cache test state");return;}
	window_fake_init(fake,16,16);
	fake->caps.supported_formats|=WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGRA8888);
	fake->hook=gfx_hook,fake->hook_opaque=&gfx;
	if(!(window=aux_lv_window_create(&options))){check(false,"creates a glyph cache window");goto out;}
	lv_display_t*display=aux_lv_window_display(window);
	lv_refr_set_disp_refreshing(display);
	lv_layer_t*root=display->layer_head;
	root->draw_buf=display->buf_act,root->buf_area=full,root->_clip_area=full,root->phy_clip_area=full;
	lv_draw_label_dsc_t label;
	lv_draw_label_dsc_init(&label);
	label.font=&font,label.text="AA";
	glyph_width=glyph_height=4,glyph_value=17,glyph_calls=0,glyph_changes=true;
	lv_draw_label(root,&label,&full);finish(root);
	check(glyph_calls==2&&gfx.masks==2&&gfx.submits==1&&gfx.mask_values[0]==17&&gfx.mask_values[1]==119,
		"changed glyph bytes retain distinct coverage for readers in the same label task");
	glyph_changes=false,label.text="A";
	lv_draw_label(root,&label,&full);finish(root);
	check(gfx.creates==1&&gfx.mask_values[2]==119,
		"unchanged glyphs reuse atlas storage and cached source bytes");
	font.line_height=512,glyph_width=glyph_height=512,glyph_value=37;
	lv_draw_label(root,&label,&full);
	glyph_value=91,label.text="B";
	lv_draw_label(root,&label,&full);finish(root);
	check(gfx.creates==1&&gfx.masks==5&&gfx.mask_values[3]==37&&gfx.mask_values[4]==91,
		"atlas recycling drains queued glyphs before overwriting their old coverage");
	glyph_value=0;
	lv_draw_label(root,&label,&full);finish(root);
	check(gfx.mask_values[5]==0,"a reused glyph identity detects a change to zero coverage");
	unsigned submitted=gfx.submits,masks=gfx.masks;
	glyph_advance=1,glyph_value=63,label.text="AB",label.flag=LV_TEXT_FLAG_EXPAND;
	lv_draw_label(root,&label,&full);finish(root);
	aux_lv_gfx2d_stats stats={0};
	check(!aux_lv_gfx2d_get_stats(display,&stats)&&stats.software_tasks>0&&
		gfx.submits==submitted&&gfx.masks==masks,
		"an atlas pinned by the current label falls back without partially submitting it");
	glyph_advance=0;
	lv_refr_set_disp_refreshing(NULL);
	aux_lv_window_destroy(window);
out:
	window_fake_fini(fake);free(fake);
	for(unsigned i=0;i<GFX_FAKE_BUFFERS;i++)if(gfx.buffers[i].data){
		munmap(gfx.buffers[i].data,gfx.buffers[i].size);close(gfx.buffers[i].fd);
	}
}

static void unsupported_line(lv_event_t*event){
	lv_draw_line_dsc_t line;
	lv_draw_line_dsc_init(&line);
	line.p1=(lv_point_precise_t){0,0},line.p2=(lv_point_precise_t){10,10};
	line.dash_width=1,line.dash_gap=1;
	lv_draw_line(lv_event_get_layer(event),&line);
}

static void test_automatic(void){
	window_fake*fake=calloc(1,sizeof(*fake));
	static gfx_fake gfx;
	aux_lv_window*window;
	struct aux_lv_window_create options={.width=16,.height=16,.ops=&window_fake_ops,.ops_opaque=fake};
	memset(&gfx, 0, sizeof(gfx));
	if(!fake){check(false,"allocates automatic selection fixture");return;}
	unsetenv("AUX_LV_GFX2D");
	window_fake_init(fake,16,16);
	fake->caps.supported_formats|=WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGRA8888);
	fake->hook=gfx_hook,fake->hook_opaque=&gfx;
	if(!(window=aux_lv_window_create(&options))){check(false,"creates automatic selection window");goto out;}
	lv_display_t*display=aux_lv_window_display(window);
	lv_obj_t*screen=lv_display_get_screen_active(display);
	lv_obj_remove_style_all(screen);
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_bg_color(screen,lv_color_hex(0x123456),0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	lv_refr_now(display);
	check(!gfx.submits&&!gfx.checks&&!memcmp(fake->pixels,(uint32_t[]){0xff123456},4),
		"automatic rendering uses software until hardware validation is reported");
	gfx.validated=true,gfx.limited=true;
	lv_obj_invalidate(screen);lv_refr_now(display);
	check(!gfx.submits&&!gfx.checks,"a validated partial engine does not select the paint adapter");
	gfx.limited=false;
	lv_obj_invalidate(screen);lv_refr_now(display);
	check(gfx.submits==1&&gfx.checks==1&&!memcmp(fake->pixels,(uint32_t[]){0xff123456},4),
		"a validated complete engine selects drawing automatically and preflights commands");
	lv_obj_add_event_cb(screen,unsupported_line,LV_EVENT_DRAW_MAIN,NULL);
	lv_obj_invalidate(screen);lv_refr_now(display);
	check(gfx.submits==1&&gfx.checks==1,"one unsupported task keeps the whole generated frame in software");
	lv_obj_remove_event_cb(screen,unsupported_line);
	gfx.reject_check=true;
	lv_obj_invalidate(screen);lv_refr_now(display);
	check(gfx.submits==1&&gfx.checks==2&&!memcmp(fake->pixels,(uint32_t[]){0xff123456},4),
		"a rejected command preflight falls back without submitting drawing");
	aux_lv_window_destroy(window);
out:
	window_fake_fini(fake);free(fake);
	setenv("AUX_LV_GFX2D","1",1);
}

extern int gui_uncached_selftest(void);

int main(int argc,char**argv){
	if(argc==2&&!strcmp(argv[1],"--uncached"))return gui_uncached_selftest();
	unsetenv("AUX_LV_GFX2D");
	if(aux_lv_init()<0)return 1;
	check(aux_lv_gfx2d_init()!=NULL,"automatic draw selection is available without an override");
	setenv("AUX_LV_GFX2D","1",1);
	test_default_fill();
	test_nested_layers(false,false);
	test_nested_layers(true,false);
	test_nested_layers(false,true);
	setenv("AUX_LV_GFX2D_PROFILE","1",1);
	test_refresh_frame(false);
	unsetenv("AUX_LV_GFX2D_PROFILE");
	test_refresh_frame(true);
	test_suspended_displays();
	test_tiled_rgb();
	test_image_cache();
	test_glyph_cache();
	test_automatic();
	aux_lv_deinit();
	printf("gui-gfx2d-selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
