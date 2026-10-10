/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"endpoint-private.h"
#include<errno.h>
#include<stdlib.h>

#define DISPLAY_SURFACE_LIMIT 256U

struct display_surface{
	display_surface*next;
	display_endpoint*endpoint;
	display_layer*layer;
};

int display_surface_create(
	display_endpoint*endpoint,void*buffer,size_t length,size_t width,size_t height,size_t stride,
	color_format format,display_surface**out
){
	if(!endpoint||!out)return EINVAL;
	*out=NULL;
	display_surface*surface=zalloc(sizeof(*surface));
	if(!surface)return ENOMEM;
	display_access access;
	int r=display_endpoint_access_begin(endpoint,&access);
	if(r){
		free(surface);
		return r;
	}
	surface->endpoint=display_endpoint_ref(endpoint);
	if(!surface->endpoint)r=EOVERFLOW;
	else if(endpoint->surface_count>=DISPLAY_SURFACE_LIMIT)r=ENOSPC;
	else{
		display_layer_state state={.z=INT32_MAX-1,.opacity=255,.opaque=true};
		r=display_layer_create_owned_with_state(
			access.device,&surface->layer,DISPLAY_LAYER_ID_AUTO,buffer,length,width,height,stride,format,&state,endpoint
		);
	}
	if(!r){
		surface->next=endpoint->surfaces;
		endpoint->surfaces=surface;
		endpoint->surface_count++;
		*out=surface;
	}
	display_endpoint_access_end(&access);
	if(r){
		display_endpoint_put(surface->endpoint);
		free(surface);
	}
	return r;
}

int display_surface_destroy(display_surface*surface){
	if(!surface)return EINVAL;
	display_endpoint*endpoint=surface->endpoint;
	mutex_lock_uninterruptible(&endpoint->access_lock);
	int r=surface->layer?display_layer_destroy_owned(surface->layer,endpoint):0;
	if(!r){
		display_surface**at;
		for(at=&endpoint->surfaces;*at&&*at!=surface;at=&(*at)->next);
		if(*at)*at=surface->next;
		if(endpoint->active_surface==surface)endpoint->active_surface=NULL;
		endpoint->surface_count--;
	}
	mutex_unlock(&endpoint->access_lock);
	if(!r){
		display_endpoint_put(endpoint);
		free(surface);
	}
	return r;
}

int display_surfaces_detach(display_endpoint*endpoint){
	for(display_surface*surface=endpoint->surfaces;surface;surface=surface->next){
		if(!surface->layer)continue;
		int r=display_layer_destroy_owned(surface->layer,endpoint);
		if(r)return r;
		surface->layer=NULL;
	}
	endpoint->active_surface=NULL;
	return 0;
}

int display_surface_activate(display_surface*surface){
	if(!surface)return EINVAL;
	display_endpoint*endpoint=surface->endpoint;
	mutex_lock_uninterruptible(&endpoint->access_lock);
	int r=ENODEV;
	if(!endpoint->suspended&&endpoint->backing&&surface->layer){
		display_layer_visibility*updates=calloc(endpoint->surface_count,sizeof(*updates));
		if(!updates)r=ENOMEM;
		else{
			size_t count=0;
			for(display_surface*item=endpoint->surfaces;item;item=item->next)if(item->layer)
				updates[count++]=(display_layer_visibility){item->layer,item==surface};
			r=display_layers_set_owned_visibility(updates,count,endpoint);
			if(!r)endpoint->active_surface=surface;
			free(updates);
		}
	}
	mutex_unlock(&endpoint->access_lock);
	return r;
}

int display_surface_refresh(display_surface*surface,const area*dirty){
	if(!surface||!dirty)return EINVAL;
	display_endpoint*endpoint=surface->endpoint;
	mutex_lock_uninterruptible(&endpoint->access_lock);
	int r=ENODEV;
	if(!endpoint->suspended&&endpoint->backing&&surface->layer){
		if(endpoint->active_surface!=surface)r=0;
		else r=display_layer_refresh_owned_area(surface->layer,dirty,endpoint);
	}
	mutex_unlock(&endpoint->access_lock);
	return r;
}

bool display_surface_active(display_surface*surface){
	if(!surface)return false;
	display_endpoint*endpoint=surface->endpoint;
	mutex_lock_uninterruptible(&endpoint->access_lock);
	bool active=!endpoint->suspended&&surface->layer&&endpoint->active_surface==surface;
	mutex_unlock(&endpoint->access_lock);
	return active;
}
