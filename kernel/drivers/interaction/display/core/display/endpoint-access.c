/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"endpoint-private.h"
#include<errno.h>
#include<string.h>

int display_endpoint_access_begin(display_endpoint*endpoint,display_access*access){
	if(!endpoint||!access)return EINVAL;
	memzero(access,sizeof(*access));
	int r=mutex_lock(&endpoint->access_lock);
	if(r)return r;
	device*dev=endpoint->backing;
	screen*scr=NULL;
	if(endpoint->invalidated||endpoint->suspended||!dev)r=ENODEV;
	else{
		scr=display_get_screen(dev);
		if(!scr)r=ENODEV;
		else if(!display_endpoint_ref(endpoint))r=EOVERFLOW;
	}
	if(r){
		display_put_screen(scr);
		mutex_unlock(&endpoint->access_lock);
		return r;
	}
	*access=(display_access){.endpoint=endpoint,.device=dev,.screen=scr};
	return 0;
}

void display_endpoint_access_end(display_access*access){
	if(!access||!access->endpoint)return;
	display_endpoint*endpoint=access->endpoint;
	display_put_screen(access->screen);
	memzero(access,sizeof(*access));
	mutex_unlock(&endpoint->access_lock);
	display_endpoint_put(endpoint);
}

int display_endpoint_suspend(display_endpoint*endpoint){
	if(!endpoint)return 0;
	mutex_lock_uninterruptible(&endpoint->access_lock);
	if(endpoint->handoff_reserved){
		mutex_unlock(&endpoint->access_lock);
		return EBUSY;
	}
	endpoint->suspended=true;
	int r=display_surfaces_detach(endpoint);
	mutex_unlock(&endpoint->access_lock);
	return r;
}

void display_endpoint_resume(display_endpoint*endpoint){
	if(!endpoint)return;
	mutex_lock_uninterruptible(&endpoint->access_lock);
	if(endpoint->backing&&!endpoint->invalidated)endpoint->suspended=false;
	mutex_unlock(&endpoint->access_lock);
}

int display_endpoint_mode_set(display_endpoint*endpoint,size_t index){
	display_access access;
	int r=display_endpoint_access_begin(endpoint,&access);
	if(r)return r;
	if(endpoint->handoff_reserved)r=EBUSY;
	else r=display_mode_set(access.device,index);
	display_endpoint_access_end(&access);
	return r;
}

int display_endpoint_refresh(display_endpoint*endpoint,const area*dirty){
	if(!dirty)return EINVAL;
	display_access access;
	int r=display_endpoint_access_begin(endpoint,&access);
	if(r)return r;
	r=screen_refresh(access.screen,dirty);
	display_endpoint_access_end(&access);
	return r;
}
