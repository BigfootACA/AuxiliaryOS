/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<string.h>
#include<kernel/task/task-api.h>
#include"device-private.h"
#include<kernel/video/window-present.h>

static bool window_display_owned(window_client*client,uint64_t bus){
	task*caller=task_current();
	return client->bus==bus&&window_client_owner_alive(client)&&
		(!client->owner_task||(caller&&caller->tgid==client->owner_tgid&&
			caller->euid==client->owner_uid&&caller->egid==client->owner_gid));
}

bool window_display_manager(device*dev,uint64_t bus){
	uint64_t epoch;
	return window_display_manager_token(dev,bus,&epoch);
}

bool window_display_manager_token(device*dev,uint64_t bus,uint64_t*epoch){
	window_device*output=window_device_acquire_display(dev);
	if(!output)return false;
	uintn_t flags=spinlock_lock_irqsave(&output->clients_lock);
	window_client*manager=output->manager;
	bool allowed=manager&&window_display_owned(manager,bus)&&manager->manager&&manager->listed&&
		!manager->closing&&!manager->closed;
	if(epoch)*epoch=allowed?output->manager_epoch:0;
	spinlock_unlock_irqrestore(&output->clients_lock,flags);
	window_device_release_output(output);
	return allowed;
}

int window_display_bo(device*dev,uint64_t bus,const char*path,uint32_t id,uint32_t bo,gfx_bo**result){
	window_device*output=window_device_acquire_display(dev);
	window_client*client=NULL;
	int r=ENOENT;
	if(!output)return ENODEV;
	if(!strcmp(output->path,path))client=window_client_find(output,id,bus);
	if(client){
		mutex_lock_uninterruptible(&client->control_lock);
		r=EPERM;
		if(window_display_owned(client,bus))r=window_gfx2d_bo_ref(client,bo,result);
		mutex_unlock(&client->control_lock);
		window_client_put(client);
	}
	window_device_release_output(output);
	return r;
}

int window_display_fence(device*dev,uint64_t bus,const char*path,uint32_t id,uint64_t sequence,
	display_fence**result){
	window_device*output=window_device_acquire_display(dev);
	window_client*client=NULL;
	gfx2d_queue*queue=NULL;
	int r=ENOENT;
	if(!output)return ENODEV;
	if(!strcmp(output->path,path))client=window_client_find(output,id,bus);
	if(client){
		mutex_lock_uninterruptible(&client->control_lock);
		queue=window_display_owned(client,bus)?window_gfx2d_queue_ref(client):NULL;
		if(!window_display_owned(client,bus))r=EPERM;
		else r=queue?gfx2d_queue_fence(queue,sequence,result):ENODEV;
#ifdef CONFIG_FULL_SELFTEST
		if(queue)window_gfx2d_queue_fence_test_hook(client,queue);
#endif
		mutex_unlock(&client->control_lock);
		gfx2d_queue_put(queue);
		window_client_put(client);
	}
	window_device_release_output(output);
	return r;
}
