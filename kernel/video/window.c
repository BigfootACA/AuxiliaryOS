/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel window scene built on display layers.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/driver.h>
#include<kernel/spinlock.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/driver/display.h>
#include<kernel/video/window.h>

struct window{
	window_compositor*compositor;
	window*next;
	display_layer*layer;
	void*buffer;
	size_t buffer_size;
	uint64_t sequence;
	uint32_t id;
	bool registered;
};

struct window_compositor{
	spinlock lock;
	device*display;
	window*windows;
	window_compositor*registry_next;
	size_t count;
	uint64_t next_sequence;
	uint32_t next_id,next_layer_id;
	int64_t next_top_z,next_bottom_z;
	bool registered;
	bool updating;
	bool committing;
};

static spinlock window_registry_lock=spinlock_initiator;
static window_compositor*window_registry;

static bool window_compositor_valid(window_compositor*compositor){
	return compositor&&compositor->registered&&compositor->display&&
	       display_get_screen(compositor->display);
}

static bool window_valid_locked(window*win,window_compositor*compositor){
	return win&&win->registered&&win->compositor==compositor&&win->layer;
}

static int window_begin_update(window*win,window_compositor**result){
	int r=0;
	uintn_t flags;
	window_compositor*compositor=win?win->compositor:NULL;
	if(result)*result=NULL;
	if(unlikely(!compositor||!result))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered||
	   !window_valid_locked(win,compositor)))r=ENODEV;
	else if(unlikely(compositor->updating||compositor->committing))r=EBUSY;
	else compositor->updating=true,*result=compositor;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

static void window_end_update(window_compositor*compositor){
	uintn_t flags=spinlock_lock_irqsave(&compositor->lock);
	compositor->updating=false;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
}

static bool window_id_exists_locked(window_compositor*compositor,uint32_t id){
	for(window*win=compositor->windows;win;win=win->next)
		if(win->registered&&win->id==id)return true;
	return false;
}

static int window_allocate_id_locked(
	window_compositor*compositor,uint32_t requested,uint32_t*id
){
	if(requested!=WINDOW_ID_AUTO){
		if(window_id_exists_locked(compositor,requested))RET(EEXIST);
		*id=requested;
		RET(0);
	}
	for(size_t i=0;i<=compositor->count;i++){
		uint32_t candidate=compositor->next_id++;
		if(candidate==WINDOW_ID_AUTO)candidate=compositor->next_id++;
		if(!window_id_exists_locked(compositor,candidate)){
			*id=candidate;
			RET(0);
		}
	}
	RET(ENOSPC);
}

static int window_info_from_layer(
	window*win,const display_layer_info*layer,window_info*info
){
	if(unlikely(!win||!layer||!info))RET(EINVAL);
	*info=(window_info){
		.config={
			.id=win->id,.x=layer->state.x,.y=layer->state.y,
			.width=layer->width,.height=layer->height,
			.format=layer->format,.opacity=layer->state.opacity,
			.visible=layer->state.visible,
		},
		.z=layer->state.z,.stride=layer->stride,
		.buffer_size=layer->buffer_size,
		.generation=layer->generation,.frame=layer->frame,
	};
	RET(0);
}

int window_compositor_create(device*display,window_compositor**result){
	int r=0;
	uintn_t flags;
	window_compositor*current,*compositor;
	if(result)*result=NULL;
	if(unlikely(!display||!result||!display_get_screen(display)))RET(ENODEV);
	if(unlikely(!(compositor=zalloc(sizeof(*compositor)))))RET(ENOMEM);
	spinlock_init(&compositor->lock);
	compositor->display=display;
	compositor->next_id=1,compositor->next_layer_id=UINT32_C(0x80000000);
	compositor->next_top_z=0,compositor->next_bottom_z=-1;
	flags=spinlock_lock_irqsave(&window_registry_lock);
	for(current=window_registry;current;current=current->registry_next)
		if(current->registered&&current->display==display){r=EEXIST;break;}
	if(!r){
		compositor->registry_next=window_registry;
		window_registry=compositor,compositor->registered=true;
		*result=compositor;
	}
	spinlock_unlock_irqrestore(&window_registry_lock,flags);
	if(r)free(compositor);
	return r;
}

int window_compositor_destroy(window_compositor*compositor){
	int r=0;
	uintn_t flags;
	window_compositor**entry;
	if(unlikely(!compositor))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered))r=ENODEV;
	else if(unlikely(compositor->count||compositor->updating||
	        compositor->committing))r=EBUSY;
	else compositor->registered=false;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(r)return r;
	flags=spinlock_lock_irqsave(&window_registry_lock);
	for(entry=&window_registry;*entry&&*entry!=compositor;
	    entry=&(*entry)->registry_next);
	if(*entry)*entry=compositor->registry_next;
	else r=ENOENT;
	spinlock_unlock_irqrestore(&window_registry_lock,flags);
	if(!r)free(compositor);
	return r;
}

size_t window_compositor_count(window_compositor*compositor){
	size_t count=0;
	uintn_t flags;
	if(unlikely(!compositor))return 0;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(compositor->registered)count=compositor->count;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return count;
}

int window_create(
	window_compositor*compositor,const window_config*config,window**result
){
	int r=0;
	size_t bytes,stride,buffer_size;
	uint32_t id,layer_seed,layer_id=0;
	uint64_t sequence;
	int32_t z;
	uintn_t flags;
	window*win;
	display_layer_state state;
	if(result)*result=NULL;
	if(unlikely(!config||!result||!window_compositor_valid(compositor)||
	   !config->width||!config->height||config->width>INT64_MAX||
	   config->height>INT64_MAX))RET(EINVAL);
	bytes=color_format_bytes(config->format);
	if(unlikely(!bytes||config->width>SIZE_MAX/bytes))RET(EINVAL);
	stride=config->width*bytes;
	CHKRET(screen_required_size(
		config->width,config->height,stride,config->format,&buffer_size
	));
	if(unlikely(!(win=zalloc(sizeof(*win)))))RET(ENOMEM);
	if(unlikely(!(win->buffer=zalloc(buffer_size)))){free(win);RET(ENOMEM);}
	win->buffer_size=buffer_size,win->compositor=compositor;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered))r=ENODEV;
	else if(unlikely(compositor->updating||compositor->committing))r=EBUSY;
	else if(unlikely(compositor->count>=DISPLAY_MAX_LAYERS))r=ENOSPC;
	else if(unlikely(compositor->next_top_z>INT32_MAX))r=EOVERFLOW;
	else r=window_allocate_id_locked(compositor,config->id,&id);
	if(!r){
		z=(int32_t)compositor->next_top_z++;
		sequence=compositor->next_sequence++;
		layer_seed=compositor->next_layer_id;
		compositor->next_layer_id+=DISPLAY_MAX_LAYERS+1;
		compositor->updating=true;
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(r)goto fail;
	state=(display_layer_state){
		.x=config->x,.y=config->y,.z=z,
		.opacity=config->opacity,.visible=config->visible,
	};
	for(size_t attempt=0;attempt<=DISPLAY_MAX_LAYERS;attempt++){
		layer_id=layer_seed+(uint32_t)attempt;
		r=display_layer_create_with_state(
			compositor->display,&win->layer,layer_id,
			win->buffer,buffer_size,config->width,config->height,
			stride,config->format,&state
		);
		if(r!=EEXIST)break;
	}
	if(r){window_end_update(compositor);goto fail;}
	flags=spinlock_lock_irqsave(&compositor->lock);
	win->id=id,win->sequence=sequence,win->registered=true;
	win->next=compositor->windows,compositor->windows=win;
	compositor->count++,compositor->updating=false;
	*result=win;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	RET(0);
fail:
	free(win->buffer),free(win);
	return r;
}

int window_destroy(window*win){
	int r;
	uintn_t flags;
	void*buffer;
	window**entry;
	window_compositor*compositor;
	if((r=window_begin_update(win,&compositor))!=0)return r;
	r=display_layer_destroy(win->layer);
	if(r){window_end_update(compositor);return r;}
	flags=spinlock_lock_irqsave(&compositor->lock);
	for(entry=&compositor->windows;*entry&&*entry!=win;entry=&(*entry)->next);
	if(unlikely(!*entry))r=EFAULT;
	else *entry=win->next,compositor->count--;
	win->registered=false,win->layer=NULL,win->next=NULL;
	buffer=win->buffer,win->buffer=NULL,compositor->updating=false;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	free(buffer),free(win);
	return r;
}

screen*window_get_screen(window*win){
	screen*scr=NULL;
	uintn_t flags;
	window_compositor*compositor=win?win->compositor:NULL;
	if(unlikely(!compositor))return NULL;
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(window_valid_locked(win,compositor))scr=display_layer_get_screen(win->layer);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return scr;
}

int window_get_info(window*win,window_info*info){
	int r;
	uintn_t flags;
	display_layer_info layer;
	window_compositor*compositor=win?win->compositor:NULL;
	if(unlikely(!compositor||!info))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered||
	   !window_valid_locked(win,compositor)))r=ENODEV;
	else if(unlikely(compositor->updating))r=EBUSY;
	else if((r=display_layer_get_info(win->layer,&layer))==0)
		r=window_info_from_layer(win,&layer,info);
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

static int window_read_layer_state(window*win,display_layer_state*state){
	int r;
	display_layer_info info;
	if(unlikely(!state))RET(EINVAL);
	if((r=display_layer_get_info(win->layer,&info))!=0)return r;
	*state=info.state;
	RET(0);
}

int window_move(window*win,int64_t x,int64_t y){
	int r;
	display_layer_state state;
	window_compositor*compositor;
	if((r=window_begin_update(win,&compositor))!=0)return r;
	r=window_read_layer_state(win,&state);
	if(!r)state.x=x,state.y=y,r=display_layer_set_state(win->layer,&state);
	window_end_update(compositor);
	return r;
}

int window_resize(window*win,size_t width,size_t height){
	int r;
	void*buffer,*old_buffer;
	size_t bytes,stride,buffer_size;
	display_layer_info info;
	window_compositor*compositor;
	if(unlikely(!width||!height||width>INT64_MAX||height>INT64_MAX))RET(EINVAL);
	if((r=window_begin_update(win,&compositor))!=0)return r;
	if((r=display_layer_get_info(win->layer,&info))!=0)goto done;
	bytes=color_format_bytes(info.format);
	if(unlikely(!bytes||width>SIZE_MAX/bytes)){r=EOVERFLOW;goto done;}
	stride=width*bytes;
	if((r=screen_required_size(
	   width,height,stride,info.format,&buffer_size
	))!=0)goto done;
	if(unlikely(!(buffer=zalloc(buffer_size)))){r=ENOMEM;goto done;}
	r=display_layer_set_surface(
		win->layer,buffer,buffer_size,width,height,stride,info.format,true
	);
	if(r)free(buffer);
	else{
		old_buffer=win->buffer;
		win->buffer=buffer,win->buffer_size=buffer_size;
		free(old_buffer);
	}
done:
	window_end_update(compositor);
	return r;
}

int window_set_visible(window*win,bool visible){
	int r;
	display_layer_state state;
	window_compositor*compositor;
	if((r=window_begin_update(win,&compositor))!=0)return r;
	r=window_read_layer_state(win,&state);
	if(!r)state.visible=visible,r=display_layer_set_state(win->layer,&state);
	window_end_update(compositor);
	return r;
}

int window_set_opacity(window*win,uint8_t opacity){
	int r;
	display_layer_state state;
	window_compositor*compositor;
	if((r=window_begin_update(win,&compositor))!=0)return r;
	r=window_read_layer_state(win,&state);
	if(!r)state.opacity=opacity,r=display_layer_set_state(win->layer,&state);
	window_end_update(compositor);
	return r;
}

static int window_restack(window*win,bool raise){
	int r=0;
	int64_t z;
	uintn_t flags;
	display_layer_state state;
	window_compositor*compositor;
	if((r=window_begin_update(win,&compositor))!=0)return r;
	flags=spinlock_lock_irqsave(&compositor->lock);
	z=raise?compositor->next_top_z:compositor->next_bottom_z;
	if(z>INT32_MAX||z<INT32_MIN)r=EOVERFLOW;
	else if(raise)compositor->next_top_z++;
	else compositor->next_bottom_z--;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(!r)r=window_read_layer_state(win,&state);
	if(!r)state.z=(int32_t)z,r=display_layer_set_state(win->layer,&state);
	window_end_update(compositor);
	return r;
}

int window_raise(window*win){return window_restack(win,true);}
int window_lower(window*win){return window_restack(win,false);}

int window_damage(window*win,const area*dirty){
	screen*scr=window_get_screen(win);
	if(unlikely(!scr||!dirty))RET(EINVAL);
	return screen_mark_dirty(scr,dirty);
}

static int window_begin_commit(
	window_compositor*compositor,window*win,display_layer**layer
){
	int r=0;
	uintn_t flags;
	if(layer)*layer=NULL;
	if(unlikely(!compositor))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered))r=ENODEV;
	else if(win&&!window_valid_locked(win,compositor))r=ENODEV;
	else if(unlikely(compositor->updating||compositor->committing))r=EBUSY;
	else{
		compositor->committing=true;
		if(layer&&win)*layer=win->layer;
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}

static void window_end_commit(window_compositor*compositor){
	uintn_t flags=spinlock_lock_irqsave(&compositor->lock);
	compositor->committing=false;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
}

int window_compositor_commit(window_compositor*compositor){
	int r;
	if((r=window_begin_commit(compositor,NULL,NULL))!=0)return r;
	r=display_refresh(compositor->display);
	window_end_commit(compositor);
	return r;
}

int window_present(window*win,const area*dirty){
	int r;
	display_layer*layer;
	window_compositor*compositor=win?win->compositor:NULL;
	if((r=window_begin_commit(compositor,win,&layer))!=0)return r;
	r=dirty?display_layer_refresh_area(layer,dirty):display_layer_refresh(layer);
	window_end_commit(compositor);
	return r;
}

static bool window_contains(const window_info*info,int64_t x,int64_t y){
	uint64_t offset_x,offset_y;
	if(!info->config.visible||!info->config.opacity||
	   x<info->config.x||y<info->config.y)return false;
	offset_x=(uint64_t)x-(uint64_t)info->config.x;
	offset_y=(uint64_t)y-(uint64_t)info->config.y;
	return offset_x<info->config.width&&offset_y<info->config.height;
}

int window_compositor_hit_test(
	window_compositor*compositor,int64_t x,int64_t y,window_info*info
){
	int r=ENOENT;
	int32_t best_z=INT32_MIN;
	uint64_t best_sequence=0;
	uintn_t flags;
	display_layer_info layer;
	window_info current;
	if(unlikely(!compositor||!info))RET(EINVAL);
	flags=spinlock_lock_irqsave(&compositor->lock);
	if(unlikely(!compositor->registered))r=ENODEV;
	else if(unlikely(compositor->updating))r=EBUSY;
	else for(window*win=compositor->windows;win;win=win->next){
		if(!win->registered||display_layer_get_info(win->layer,&layer)!=0)continue;
		window_info_from_layer(win,&layer,&current);
		if(!window_contains(&current,x,y))continue;
		if(r==ENOENT||current.z>best_z||
		   (current.z==best_z&&win->sequence>best_sequence)){
			*info=current,r=0,best_z=current.z,best_sequence=win->sequence;
		}
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	return r;
}
