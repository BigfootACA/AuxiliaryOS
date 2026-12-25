/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * The window manager's role on an output, held by one client at a time:
 *
 *   ManagerClaim, ManagerStatus
 *                              {claimed, locked, generation, windows, focused,
 *                              pointerX, pointerY, pointerPlaced,
 *                              pointerVisible, inputModes}
 *   ManagerRelease
 *   ManagerWindow {index? | id?, generation?}
 *                              {index, id, desktop, pid, x, y, z, width,
 *                              height, border, format, opacity, generation,
 *                              frame, title, ownerTgid, ownerSid, ownerUid, ownerGid,
 *                              ownerBus, birth, visible, focused, manager}
 *   ManagerAction {action, id, cookie?, ...}: activate {desktop?}, move {x,
 *                              y, defer?}, resize {width, height}, setDesktop
 *                              {desktop}, focus {desktop}, raise, lower, setVisible {visible},
 *                              close, injectKey {code, pressed}, injectInput
 *                              {source, Linux type/code/value, timestamp, sequence}, setBorder
 *                              {width, argb}, setLocked {locked}: the output is
 *                              locked behind the window, or no longer; ESTALE to
 *                              unlock from another window
 *   ManagerSnapshot {id, width, height, format, generation?, pixels}
 *                              {stride, copied, frame, generation}: the window
 *                              scaled into pixels, a writable SHM value
 *   ManagerCapture {format, pixels?}
 *                              {width, height, stride, copied}: the output as
 *                              shown; without pixels only its size
 *
 * A generation that is not the scene's any more is EAGAIN. The manager hears
 * windows come, go and change, and every input event, as global events.
 */

#define TAG "window-manager"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/window.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/input/input.h>
#include<kernel/video/color.h>
#include<kernel/video/seat.h>
#include<kernel/video/kiosk-guard.h>
#include<kernel/video/window.h>
#include"device-private.h"
#include"window-private.h"

#define WINDOW_INPUT_SYN_MAX 0x0fU
/* An owner that takes longer than this over a close request is closed when asked again. */
#define WINDOW_CLOSE_ANSWER_NS UINT64_C(3000000000)

bool window_manager_is_owner_locked(window_client*client){
	window_device*windowdev=client?client->device:NULL;
	return windowdev&&windowdev->manager==client&&client->manager&&
		client->listed&&!client->closing&&!client->closed&&window_client_owner_alive(client);
}

/* A client without a window has a birth of another count, which says nothing here. */
bool window_client_behind_lock_locked(const window_client*client){
	uint64_t lock=client->device->lock_birth;
	return lock&&!(client->has_window&&client->birth==lock);
}

static bool window_client_behind_lock(window_client*client){
	uintn_t flags=spinlock_lock_irqsave(&client->device->clients_lock);
	bool behind=window_client_behind_lock_locked(client);
	spinlock_unlock_irqrestore(&client->device->clients_lock,flags);
	return behind;
}

/*
 * Locks the output behind the client's window, or unlocks it from there: a
 * window that has taken the place of the one it is locked behind is ESTALE.
 * What is held down does not cross either way; the focus is given back before
 * the unlock, and stays.
 */
int window_client_set_locked(window_client*client,bool locked){
	window_device*windowdev=client->device;
	uint64_t birth=locked?client->birth:0;
	uintn_t flags;
	bool changed=false;
	int r=0;
	window_device_clipboard_lock_begin(windowdev);
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	if(!locked&&windowdev->lock_birth&&windowdev->lock_birth!=client->birth)r=ESTALE;
	else if(windowdev->lock_birth!=birth){
		windowdev->lock_birth=birth;
		window_device_accessibility_locked(windowdev);
		changed=true;
	}
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(changed&&windowdev->seat)window_seat_revoke_input(windowdev->seat,locked?client->win:NULL,locked);
	window_device_clipboard_lock_end(windowdev);
	return r;
}

static int window_manager_get(
	window_client*manager,bool by_id,uint32_t key,uint64_t generation,
	window_client**result,uint64_t*scene_generation,uint32_t*actual_index
);

void window_device_gesture_owner_changed(
	window_device*windowdev,const window_seat_gesture_owner*owner
){
	uintn_t flags;
	bool valid;
	if(!windowdev||!windowdev->seat)return;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	valid=owner&&((owner->identity&&windowdev->manager==owner->identity&&
		windowdev->gesture_generation==owner->generation)||
		(!owner->identity&&!windowdev->manager&&
		windowdev->gesture_generation==owner->generation));
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(!valid)return;
	(void)window_seat_set_gesture_owner(windowdev->seat,owner);
}

static int window_manager_require(window_client*client){
	window_device*windowdev=client?client->device:NULL;
	uintn_t flags;
	bool manager;
	if(unlikely(!windowdev))RET(EBADF);
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	manager=window_manager_is_owner_locked(client);
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	return manager?0:EPERM;
}

/* A read-only name whose lifetime is tied to the window owner's bus. */
static int window_owner_lease_call(ipcbus_kcall*call,void*priv){
	(void)call;(void)priv;
	return -ENOTSUP;
}

/* Validate an opaque window handle without claiming the compositor manager.
 * The session service uses the kernel-reported owner pid to bind registration. */
int window_method_validate_window(window_request*request){
	uint32_t id;
	window_client*target=NULL;
	pid_t owner;
	uintn_t flags;
	int result=0;
	if(window_arg_u32(request,"id",&id))return EINVAL;
	flags=spinlock_lock_irqsave(&request->device->clients_lock);
	for(window_client*entry=request->device->clients;entry;entry=entry->next)
		if(entry->has_window&&!entry->closing&&entry->window_id==id){
			target=entry;
			break;
		}
	if(!target){
		spinlock_unlock_irqrestore(&request->device->clients_lock,flags);
		return ENOENT;
	}
	id=target->window_id;
	owner=target->owner_pid;
	if(!window_client_get_locked(target)){
		spinlock_unlock_irqrestore(&request->device->clients_lock,flags);
		return ECONNRESET;
	}
	spinlock_unlock_irqrestore(&request->device->clients_lock,flags);
	if(!target->owner_lease){
		if(snprintf(target->owner_lease_name,sizeof(target->owner_lease_name),
			"OwnerLease-%u",target->id)<0||
			(result=ipcbus_kmethod_create_group_bus(
				request->device->path,target->owner_lease_name,0,0,0444,
				target->bus,window_owner_lease_call,NULL,&target->owner_lease
			))!=0){
			window_client_put(target);
			return result?:EIO;
		}
	}
	window_reply_uint(request,"id",id);
	window_reply_int(request,"pid",owner);
	window_reply_string(request,"lease",target->owner_lease_name);
	window_client_put(target);
	return 0;
}

static void window_manager_reply_status(window_request*request){
	window_client*client=request->client;
	window_device*windowdev=client->device;
	window_seat_state seat={.keyboard_focus_id=WINDOW_UAPI_ID_AUTO};
	uint64_t generation;
	uint32_t windows=0;
	uintn_t flags;
	bool claimed,locked;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	claimed=window_manager_is_owner_locked(client);
	locked=windowdev->lock_birth!=0;
	generation=windowdev->manager_generation;
	for(window_client*entry=windowdev->clients;entry;entry=entry->next)
		if(entry->has_window&&!entry->closing)windows++;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(!windowdev->seat||window_seat_get_state(windowdev->seat,&seat)!=0)
		seat=(window_seat_state){.keyboard_focus_id=WINDOW_UAPI_ID_AUTO};
	window_reply_bool(request,"claimed",claimed);
	window_reply_bool(request,"locked",locked);
	window_reply_uint(request,"generation",generation);
	window_reply_uint(request,"windows",windows);
	window_reply_uint(request,"focused",seat.keyboard_focus_id);
	window_reply_uint(request,"focusSerial",seat.focus_serial);
	window_reply_int(request,"pointerX",seat.pointer_x);
	window_reply_int(request,"pointerY",seat.pointer_y);
	window_reply_bool(request,"pointerPlaced",seat.pointer_placed);
	window_reply_bool(request,"pointerVisible",seat.pointer_visible);
	window_reply_uint(request,"keyboards",input_count_typing_keyboards());
	(void)window_reply_input_modes(request);
}

int window_device_manager_snapshot_event(
	window_client*client,uint32_t type,struct window_event*event
){
	window_seat_state seat={.keyboard_focus_id=WINDOW_UAPI_ID_AUTO};
	window_info info;
	uint32_t desktop_id=0;
	if(unlikely(!client||!event))RET(EINVAL);
	if((type!=WINDOW_EVENT_MANAGER_ADDED&&type!=WINDOW_EVENT_MANAGER_REMOVED&&
		type!=WINDOW_EVENT_MANAGER_CHANGED)||window_client_fill_info(client,&info,&desktop_id)!=0)RET(ENODEV);
	memzero(event,sizeof(*event));
	event->version=WINDOW_ABI_VERSION;
	event->type=type;
	event->flags=WINDOW_EVENT_HAS_TARGET;
	event->window_id=info.config.id;
	event->manager=(struct window_event_manager){
		.x=info.config.x,
		.y=info.config.y,
		.desktop_id=desktop_id,
		.owner_pid=client->owner_pid,
		.width=(uint32_t)info.config.width,
		.height=(uint32_t)info.config.height,
		.z=info.z,
	};
	if(info.config.visible)event->manager.window_flags|=WINDOW_STATE_VISIBLE;
	if(info.config.input_ignore)event->manager.window_flags|=WINDOW_STATE_NO_INPUT;
	if(info.config.opacity==255)event->manager.window_flags|=WINDOW_STATE_OPAQUE;
	if(client->manager)event->manager.window_flags|=WINDOW_STATE_MANAGER;
	if(client->device->seat&&window_seat_get_state(client->device->seat,&seat)==0&&
		seat.keyboard_focus_id==info.config.id)event->manager.window_flags|=WINDOW_STATE_FOCUSED;
	strlcpy(event->manager.title,client->title,sizeof(event->manager.title));
	return 0;
}

void window_device_manager_emit(window_device*windowdev,struct window_event*event){
	window_client*manager=NULL;
	uintn_t flags;
	if(unlikely(!windowdev||!event))return;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	if(event->type!=WINDOW_EVENT_MANAGER_UI_PROGRESS){
		windowdev->manager_generation++;
		if(unlikely(!windowdev->manager_generation))windowdev->manager_generation++;
		event->manager.generation=windowdev->manager_generation;
	}
	if(window_manager_is_owner_locked(windowdev->manager)&&
		window_client_get_locked(windowdev->manager))manager=windowdev->manager;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(manager){
		window_client_queue_event_data(manager,event);
		window_client_put(manager);
	}
}

void window_device_manager_activity_ack(window_client*client,uint64_t revision,bool reset){
	window_device*windowdev=client->device;
	window_client*manager=NULL;
	struct window_event event={
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_MANAGER_ACTIVITY_ACK,
		.flags=WINDOW_EVENT_HAS_TARGET|(reset?WINDOW_EVENT_OVERFLOW:0),.window_id=client->window_id,
		.activity={.client=client->id,.revision=revision},
	};
	uintn_t flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	if(window_manager_is_owner_locked(windowdev->manager)&&
		window_client_get_locked(windowdev->manager))manager=windowdev->manager;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(manager){
		window_client_queue_event_data(manager,&event);
		window_client_put(manager);
	}
}

void window_device_publish_event_data(window_device*windowdev,const struct window_event*source){
	struct window_event event;
	ipcbus_writer writer;
	const void*data;
	uintn_t flags;
	size_t length;
	if(unlikely(!windowdev||!windowdev->events||!source))return;
	event=*source;
	event.version=WINDOW_ABI_VERSION;
	event.flags|=WINDOW_EVENT_GLOBAL;
	event.window_id=WINDOW_UAPI_ID_AUTO;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	if(event.type!=WINDOW_EVENT_COMMIT_DONE)
		event.manager.generation=windowdev->manager_generation;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(!ipcbus_kchannel_listening(windowdev->events))return;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"event");
	ipcbus_write_blob(&writer,&event,sizeof(event));
	ipcbus_write_map_end(&writer);
	if(!ipcbus_writer_finish(&writer,&data,&length))
		(void)ipcbus_kchannel_send(windowdev->events,data,length);
	ipcbus_writer_fini(&writer);
}

void window_device_publish_event(window_device*windowdev,uint32_t type){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=type,
		.flags=WINDOW_EVENT_GLOBAL,
		.window_id=WINDOW_UAPI_ID_AUTO,
	};
	window_device_publish_event_data(windowdev,&event);
}

void window_device_manager_notify(window_client*client,uint32_t type){
	struct window_event event;
	if(window_device_manager_snapshot_event(client,type,&event)==0)
		window_device_manager_emit(client->device,&event);
	else if(client&&client->device)window_device_manager_scene_changed(client->device);
}

void window_device_manager_scene_changed(window_device*windowdev){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_MANAGER_CHANGED,
		.window_id=WINDOW_UAPI_ID_AUTO,
	};
	window_device_manager_emit(windowdev,&event);
}

/*
 * A window can be composed long after its Present: once it is shown, or once a
 * busy output has room. The manager reads the frame count only when told of a
 * change, so it hears of the first one, whichever call composed it.
 */
void window_device_manager_first_frame(window_device*windowdev){
	if(window_compositor_take_first_frames(windowdev->compositor))
		window_device_manager_scene_changed(windowdev);
}

void window_device_manager_keyboards_changed(void){
	unsigned count=input_count_typing_keyboards();
	window_device*windowdev;
	size_t cursor=0;
	while((windowdev=window_device_acquire_next_output(&cursor))){
		struct window_event event={
			.version=WINDOW_ABI_VERSION,
			.type=WINDOW_EVENT_KEYBOARDS_CHANGED,
			.flags=WINDOW_EVENT_GLOBAL,
			.window_id=WINDOW_UAPI_ID_AUTO,
			.keyboards={.count=count},
		};
		window_device_manager_emit(windowdev,&event);
		window_device_release_output(windowdev);
	}
}

void window_device_manager_input_capabilities_changed(void){
	window_device*windowdev;
	size_t cursor=0;
	while((windowdev=window_device_acquire_next_output(&cursor))){
		struct window_event event={
			.version=WINDOW_ABI_VERSION,
			.type=WINDOW_EVENT_INPUT_CAPABILITIES_CHANGED,
			.flags=WINDOW_EVENT_GLOBAL,
			.window_id=WINDOW_UAPI_ID_AUTO,
		};
		window_device_manager_emit(windowdev,&event);
		window_device_release_output(windowdev);
	}
	window_bus_outputs_changed();
}

int window_method_manager_claim(window_request*request){
	window_client*client=request->client;
	window_device*windowdev=client->device;
	window_seat_gesture_owner owner;
	window_seat_gesture_owner revoke={0};
	uintn_t flags;
	int r=0;
	bool revoke_owner=false;
	r=kiosk_guard_display_check(client);
	if(r)return r;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	if(client->closing||client->closed||!client->listed)r=EBADF;
	else if(windowdev->manager&&windowdev->manager!=client)r=EBUSY;
	else{
		windowdev->manager=client,client->manager=true;
		windowdev->gesture_generation++;
		if(!windowdev->gesture_generation)windowdev->gesture_generation++;
		if(++windowdev->manager_epoch==0)windowdev->manager_epoch=1;
	}
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(r)return r;
	r=display_scanout_claim(windowdev->display,client,"compositor");
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	if(!r&&(windowdev->manager!=client||client->closing))r=EBADF;
	else if(!r)owner=(window_seat_gesture_owner){
		.identity=client,.generation=windowdev->gesture_generation,
	};
	if(r&&windowdev->manager==client){
		windowdev->manager=NULL,client->manager=false;
		windowdev->gesture_generation++;
		if(!windowdev->gesture_generation)windowdev->gesture_generation++;
		revoke=(window_seat_gesture_owner){
			.identity=NULL,.generation=windowdev->gesture_generation,
		};
		revoke_owner=true;
		if(++windowdev->manager_epoch==0)windowdev->manager_epoch=1;
	}
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(r){
		if(revoke_owner)window_device_gesture_owner_changed(windowdev,&revoke);
		display_scanout_release(windowdev->display,client);
		return r;
	}
	window_device_gesture_owner_changed(windowdev,&owner);
	window_manager_reply_status(request);
	return 0;
}

int window_method_manager_release(window_request*request){
	window_client*client=request->client;
	window_device*windowdev=client->device;
	window_seat_gesture_owner revoke={0};
	uintn_t flags;
	int r;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	if(!window_manager_is_owner_locked(client))r=EPERM;
	else{
		windowdev->manager=NULL;
		client->manager=false;
		windowdev->gesture_generation++;
		if(!windowdev->gesture_generation)windowdev->gesture_generation++;
		revoke=(window_seat_gesture_owner){
			.identity=NULL,.generation=windowdev->gesture_generation,
		};
		if(++windowdev->manager_epoch==0)windowdev->manager_epoch=1;
		r=0;
	}
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(!r)window_device_gesture_owner_changed(windowdev,&revoke);
	if(!r)display_scanout_release(windowdev->display,client);
	if(!r)window_device_ime_revoke_client(client);
	if(!r)window_input_release_touchpads(client);
	/* A manager that leaves mid-drag must not strand a deferred rectangle. */
	if(!r)window_discard_deferred(windowdev->compositor);
	if(!r)window_device_publish_event(windowdev,WINDOW_EVENT_MANAGER_CLAIM_RELEASED);
	return r;
}

int window_method_manager_status(window_request*request){
	CHKRET(window_manager_require(request->client));
	window_manager_reply_status(request);
	return 0;
}

int window_method_manager_gesture_regions(window_request*request){
	window_client*client=request->client;
	window_device*windowdev=client->device;
	const void*blob=NULL;
	size_t length=0;
	window_seat_gesture_owner owner;
	uint64_t generation;
	bool provisional=false;
	int r;
	if((r=window_arg_blob(request,"regions",&blob,&length))&&r!=ENOENT)return r;
	if((r=window_arg_bool(request,"provisional",&provisional))&&r!=ENOENT)return r;
	if(length%sizeof(window_seat_gesture_region)||
		length/sizeof(window_seat_gesture_region)>WINDOW_SEAT_GESTURE_MAX_REGIONS)
		return EINVAL;
	if(!windowdev->seat)return ENODEV;
	{
		uintn_t flags=spinlock_lock_irqsave(&windowdev->clients_lock);
		if(!window_manager_is_owner_locked(client))r=EPERM;
		else{
			generation=windowdev->gesture_generation;
			owner=(window_seat_gesture_owner){.identity=client,.generation=generation};
		}
		spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	}
	if(r)return r;
	return window_seat_set_gesture_regions(
		windowdev->seat,blob,length/sizeof(window_seat_gesture_region),provisional,&owner
	);
}

int window_method_manager_resolve_gesture(window_request*request){
	window_client*client=request->client;
	window_device*windowdev=client->device;
	window_seat_gesture_owner owner;
	uint64_t gesture,generation;
	bool claim;
	int r;
	if((r=window_arg_require(window_arg_uint(request,"gesture",UINT64_MAX,&gesture)))||
		(r=window_arg_require(window_arg_bool(request,"claim",&claim))))return r;
	{
		uintn_t flags=spinlock_lock_irqsave(&windowdev->clients_lock);
		if(!window_manager_is_owner_locked(client))r=EPERM;
		else{
			generation=windowdev->gesture_generation;
			owner=(window_seat_gesture_owner){.identity=client,.generation=generation};
		}
		spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	}
	if(r)return r;
	return window_seat_resolve_gesture(windowdev->seat,gesture,claim,&owner);
}

int window_method_manager_back(window_request*request){
	window_client*manager=request->client,*target=NULL;
	window_seat_state seat={.keyboard_focus_id=WINDOW_UAPI_ID_AUTO};
	uint64_t gesture,revision,progress=0,generation;
	uint32_t action,edge,target_id=WINDOW_UAPI_ID_AUTO;
	uint32_t index;
	struct window_event event={0};
	int r;
	if((r=window_manager_require(manager))!=0)return r;
	if((r=window_arg_require(window_arg_uint(request,"gesture",UINT64_MAX,&gesture)))||
		(r=window_arg_require(window_arg_uint(request,"revision",UINT64_MAX,&revision)))||
		(r=window_arg_require(window_arg_u32(request,"action",&action)))||
		(r=window_arg_require(window_arg_u32(request,"edge",&edge)))||
		(r=window_arg_uint(request,"progress",1000,&progress)))return r;
	r=window_arg_u32(request,"window",&target_id);
	if(r!=0&&r!=ENOENT)return r;
	if(action<WINDOW_GESTURE_ACTION_BACK_BEGIN||action>WINDOW_GESTURE_ACTION_BACK_COMMIT)
		return EINVAL;
	if(edge<WINDOW_GESTURE_EDGE_LEFT||edge>WINDOW_GESTURE_EDGE_RIGHT)return EINVAL;
	if(target_id==WINDOW_UAPI_ID_AUTO){
		if(!manager->device->seat||window_seat_get_state(manager->device->seat,&seat)!=0||
			seat.keyboard_focus_id==WINDOW_UAPI_ID_AUTO)return ENOENT;
		target_id=seat.keyboard_focus_id;
	}
	if((r=window_manager_get(manager,true,target_id,0,&target,&generation,&index))!=0)
		return r;
	if(!target->navigation_back_handler){window_client_put(target);return ENOTSUP;}
	if(revision!=target->navigation_revision){window_client_put(target);return ESTALE;}
	if(action==WINDOW_GESTURE_ACTION_BACK_BEGIN){
		target->back_gesture=gesture;
		target->back_revision=revision;
		target->back_edge=edge;
		target->back_pending=true;
	}
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_GESTURE,
		.flags=WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET,
		.window_id=target->window_id,
		.gesture={.gesture=gesture,.schema=1,.edge=edge,.revision=revision,.action=action,
			.progress_milli=(uint32_t)progress,.target_frame=0},
	};
	if(action==WINDOW_GESTURE_ACTION_BACK_CANCEL)
		target->back_pending=false;
	r=window_client_queue_input_event(target,&event);
	if(r==EBUSY&&action==WINDOW_GESTURE_ACTION_BACK_BEGIN)target->back_pending=false;
	window_client_put(target);
	return r;
}

/*
 * A window of the scene, held, by its id or by its place among the windows:
 * what the manager names, while the scene is the generation it says.
 */
static int window_manager_get(
	window_client*manager,bool by_id,uint32_t key,uint64_t generation,
	window_client**result,uint64_t*scene_generation,uint32_t*actual_index
){
	window_device*windowdev=manager->device;
	window_client*target=NULL;
	uint32_t current=0;
	uintn_t flags;
	int r=0;
	*result=NULL;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	if(!window_manager_is_owner_locked(manager))r=EPERM;
	else if(generation&&generation!=windowdev->manager_generation)r=EAGAIN;
	else for(window_client*entry=windowdev->clients;entry;entry=entry->next){
		if(!entry->has_window||entry->closing)continue;
		if(by_id?entry->window_id==key:current==key){target=entry;break;}
		current++;
	}
	if(!r&&!target)r=ENOENT;
	if(!r&&!window_client_get_locked(target))r=ENOENT,target=NULL;
	if(scene_generation)*scene_generation=windowdev->manager_generation;
	if(actual_index)*actual_index=current;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	if(r)return r;
	*result=target;
	return 0;
}

/* The window a request names by id, or by index when it has none. */
static int window_manager_get_named(
	window_request*request,uint64_t generation,
	window_client**result,uint64_t*scene_generation,uint32_t*actual_index
){
	uint32_t key;
	int r;
	if((r=window_arg_u32(request,"id",&key))==0)
		return window_manager_get(request->client,true,key,generation,result,scene_generation,actual_index);
	if(r!=ENOENT)return r;
	if((r=window_arg_require(window_arg_u32(request,"index",&key))))return r;
	return window_manager_get(request->client,false,key,generation,result,scene_generation,actual_index);
}

static int window_manager_revalidate(window_request*request,window_client*target,uint64_t generation,uint64_t birth){
	window_client*manager=request->client;
	window_device*windowdev=manager->device;
	uintn_t flags;
	int r=0;
	flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	if(!window_manager_is_owner_locked(manager)||!window_client_called_by(manager,request->call))r=EPERM;
	else if(target->closing||!target->has_window||!target->win||!window_client_owner_alive(target))r=birth?ESTALE:ENOENT;
	else if(birth&&target->birth!=birth)r=ESTALE;
	else if(generation&&generation!=windowdev->manager_generation)r=EAGAIN;
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	return r;
}

/* Lock a window another client owns; the manager's own is locked already. */
static int window_manager_lock(window_request*request,window_client*target,bool*locked){
	int r;
	*locked=false;
	if(target==request->client)return 0;
	/* Manager snapshots must not stop the manager's bus behind a client call. */
	if((r=mutex_trylock(&target->control_lock))!=0)
		return r==EBUSY?EAGAIN:r;
	*locked=true;
	return 0;
}

int window_method_manager_window(window_request*request){
	window_seat_state seat={.keyboard_focus_id=WINDOW_UAPI_ID_AUTO};
	window_client*target=NULL;
	window_info info;
	uint64_t generation=0,requested=0,birth=0;
	uint32_t index=0,desktop_id=0;
	bool locked=false;
	int r;
	if((r=window_arg_uint(request,"generation",UINT64_MAX,&requested))&&r!=ENOENT)return r;
	if((r=window_arg_uint(request,"birth",INT64_MAX,&birth))&&r!=ENOENT)return r;
	if(!requested&&!birth)return EINVAL;
	if((r=window_manager_get_named(request,requested,&target,&generation,&index))!=0)return r==ENOENT&&birth?ESTALE:r;
	if((r=window_manager_lock(request,target,&locked))!=0)goto out;
	if(!(r=window_manager_revalidate(request,target,generation,birth))&&
		!(r=window_client_fill_info(target,&info,&desktop_id))){
		bool focused=request->device->seat&&window_seat_get_state(request->device->seat,&seat)==0&&
			seat.keyboard_focus_id==info.config.id;
		window_reply_uint(request,"index",index);
		window_reply_uint(request,"id",info.config.id);
		window_reply_uint(request,"client",target->id);
		window_reply_uint(request,"desktop",desktop_id);
		window_reply_int(request,"pid",target->owner_pid);
		window_reply_int(request,"ownerTgid",target->owner_tgid);
		window_reply_int(request,"ownerSid",target->owner_sid);
		window_reply_uint(request,"ownerUid",target->owner_uid);
		window_reply_uint(request,"ownerGid",target->owner_gid);
		window_reply_uint(request,"ownerBus",target->bus);
		window_reply_bool(request,"noKeyboardFocus",info.config.keyboard_focus_ignore);
		window_reply_uint(request,"birth",target->birth);
		window_reply_string(request,"application",target->application);
		window_reply_uint(request,"role",target->role);
		window_reply_int(request,"x",info.config.x);
		window_reply_int(request,"y",info.config.y);
		window_reply_int(request,"z",info.z);
		window_reply_uint(request,"width",info.config.width);
		window_reply_uint(request,"height",info.config.height);
		window_reply_uint(request,"border",info.config.border_width);
		window_reply_uint(request,"format",window_format_value(info.config.format));
		window_reply_uint(request,"opacity",info.config.opacity);
		window_reply_uint(request,"generation",generation);
		window_reply_uint(request,"capabilities",target->capabilities);
		window_reply_uint(request,"frame",info.frame);
		window_reply_key(request,"GestureExclusion");
		ipcbus_write_map_begin(&request->reply);
		window_reply_uint(request,"schema",1);
		window_reply_uint(request,"epoch",target->gesture_exclusion_epoch);
		window_reply_uint(request,"revision",target->gesture_exclusion_revision);
		window_reply_blob(request,"requestedRects",target->gesture_exclusions,
			target->gesture_exclusion_count*sizeof(target->gesture_exclusions[0]));
			window_client_update_effective(target,&info);
			window_reply_blob(request,"effectiveRects",target->gesture_exclusion_effective,
				target->gesture_exclusion_effective_count*sizeof(target->gesture_exclusion_effective[0]));
		ipcbus_write_map_end(&request->reply);
		window_reply_key(request,"Navigation");
		ipcbus_write_map_begin(&request->reply);
		window_reply_uint(request,"schema",1);
		window_reply_uint(request,"epoch",target->navigation_epoch);
		window_reply_uint(request,"revision",target->navigation_revision);
		window_reply_string(request,"mode",target->navigation_immersive?"gestures":"buttons");
		window_reply_bool(request,"immersive",target->navigation_immersive);
		window_reply_bool(request,"handleVisible",target->navigation_handle_visible);
		window_reply_bool(request,"backHandler",target->navigation_back_handler);
		ipcbus_write_map_end(&request->reply);
		window_reply_string(request,"title",target->title);
		window_reply_bool(request,"visible",info.config.visible);
		window_reply_bool(request,"focused",focused);
		window_reply_bool(request,"manager",target->manager);
		window_reply_ui_probe(request,target);
		window_reply_bool(request,"opaque",info.config.opacity==255);
		window_reply_bool(request,"noInput",info.config.input_ignore);
		window_reply_uint(request,"activity",target->activity);
		window_reply_uint(request,"activityClient",target->activity?target->id:0);
		window_reply_uint(request,"activityRevision",target->activity_revision);
		window_reply_uint(request,"activityAck",target->activity_ack);
	}
	if(locked)mutex_unlock(&target->control_lock);
out:
	window_client_put(target);
	return r;
}

static int window_manager_activate(window_client*target,bool desktop_too,bool raise){
	window_desktop*desktop;
	int r=0;
	if(desktop_too){
		if(unlikely(!(desktop=window_get_desktop(target->win))))RET(ENODEV);
		r=window_desktop_activate(desktop);
		window_desktop_put(desktop);
	}
	if(!r&&raise)r=window_raise(target->win);
	if(!r)r=window_seat_set_keyboard_focus(target->device->seat,target->win);
	return r;
}

static int window_manager_set_desktop(window_client*target,uint32_t id){
	window_desktop*desktop=NULL;
	int r;
	if(id==WINDOW_UAPI_DESKTOP_ACTIVE)
		r=window_compositor_active_desktop(target->device->compositor,&desktop);
	else r=window_compositor_find_desktop(target->device->compositor,id,&desktop);
	if(!r)r=window_set_desktop(target->win,desktop);
	if(desktop)window_desktop_put(desktop);
	return r;
}

/* An optional flag of the request, false when left out. */
static int window_manager_flag(window_request*request,const char*key,bool*value){
	int r=window_arg_bool(request,key,value);
	if(r==ENOENT){*value=false;return 0;}
	return r;
}

static int window_manager_perform(window_request*request,window_client*target,const char*action,uint64_t cookie){
	uint32_t width,height,value;
	int64_t x,y;
	int64_t input_value;
	uint64_t timestamp,sequence;
	bool flag;
	int r;
	if(!strcmp(action,"activate")||!strcmp(action,"focus")){
		if((r=window_manager_flag(request,"desktop",&flag)))return r;
		return window_manager_activate(target,flag,!strcmp(action,"activate"));
	}
	if(!strcmp(action,"setModal")){
		if((r=window_arg_require(window_arg_bool(request,"modal",&flag))))return r;
		if((r=window_set_modal(target->win,flag)))return r;
		if(flag&&(r=window_seat_set_keyboard_focus(target->device->seat,target->win))){
			(void)window_set_modal(target->win,false);
			return r;
		}
		return 0;
	}
	if(!strcmp(action,"setLocked")){
		if((r=window_arg_require(window_arg_bool(request,"locked",&flag))))return r;
		return window_client_set_locked(target,flag);
	}
	if(!strcmp(action,"setCursor")){
		if(!window_client_called_by(target,request->call))return EPERM;
		if((r=window_arg_require(window_arg_bool(request,"cursor",&flag))))return r;
		return window_set_cursor(target->win,flag);
	}
	if(!strcmp(action,"move")){
		uint32_t opacity=UINT8_MAX;
		uint32_t dst_w=0,dst_h=0,radius=0;
		bool have_opacity=false,have_scale=false,have_radius=false;
		if((r=window_arg_require(window_arg_int(request,"x",&x)))||
			(r=window_arg_require(window_arg_int(request,"y",&y)))||
			(r=window_manager_flag(request,"defer",&flag)))return r;
		r=window_arg_u32(request,"opacity",&opacity);
		if(!r){
			if(opacity>UINT8_MAX)return EINVAL;
			have_opacity=true;
		}else if(r!=ENOENT)return r;
		r=window_arg_u32(request,"width",&dst_w);
		if(!r){
			if((r=window_arg_require(window_arg_u32(request,"height",&dst_h))))return r;
			have_scale=true;
		}else if(r!=ENOENT)return r;
		r=window_arg_u32(request,"radius",&radius);
		if(!r)have_radius=true;
		else if(r!=ENOENT)return r;
		if(have_opacity||have_scale||have_radius)
			return window_transform(target->win,x,y,dst_w,dst_h,(uint8_t)opacity,radius,flag);
		/*
		 * Hold this move's damage back so the paired move of a framed
		 * window composes both rectangles at once.
		 */
		r=window_move_deferred(target->win,x,y,flag);
		if(!r&&!window_ignores_input(target->win))r=window_client_queue_configure(target,cookie,0);
		return r;
	}
	if(!strcmp(action,"resize")){
		if((r=window_arg_require(window_arg_u32(request,"width",&width)))||
			(r=window_arg_require(window_arg_u32(request,"height",&height))))return r;
		return window_client_resize(target,width,height,cookie);
	}
	if(!strcmp(action,"setDesktop")){
		if((r=window_arg_require(window_arg_u32(request,"desktop",&value))))return r;
		return window_manager_set_desktop(target,value);
	}
	if(!strcmp(action,"raise"))return window_raise(target->win);
	if(!strcmp(action,"lower"))return window_lower(target->win);
	if(!strcmp(action,"setVisible")){
		if((r=window_arg_require(window_arg_bool(request,"visible",&flag))))return r;
		if((r=window_set_visible(target->win,flag))!=0)return r;
		if(!flag)window_client_ui_cancel(target);
		return flag?0:window_client_activity_update(target,false,false);
	}
	if(!strcmp(action,"requestClose")){
		uint64_t now=window_ui_now_ns(),asked=__atomic_load_n(&target->close_requested,__ATOMIC_ACQUIRE);
		if(!(target->capabilities&WINDOW_WINDOW_CAPABILITY_CLOSE_REQUEST)||
			(asked&&now-asked>=WINDOW_CLOSE_ANSWER_NS))return window_client_destroy_surface(target,true);
		if(asked)return 0;
		__atomic_store_n(&target->close_requested,now?now:1,__ATOMIC_RELEASE);
		window_client_queue_event(target,WINDOW_EVENT_CLOSE_REQUEST,0,cookie,0);
		return 0;
	}
	if(!strcmp(action,"close"))return window_client_destroy_surface(target,true);
	if(!strcmp(action,"injectKey")){
		r=kiosk_guard_input_check(true);
		if(r)return r;
		if((r=window_arg_require(window_arg_u32(request,"code",&value)))||
			(r=window_arg_require(window_arg_bool(request,"pressed",&flag))))return r;
		if(!target->device||!target->device->seat)RET(ENODEV);
		return window_seat_inject_key_to_window(
			target->device->seat,target->win,value,flag
		);
	}
	if(!strcmp(action,"injectInput")){
		uint32_t source_kind,bustype,vendor,product,version,type,code;
		input_id source_id;
		input_event_data input;
		if((r=kiosk_guard_input_check(true)))return r;
		if((r=window_arg_require(window_arg_u32(request,"sourceKind",&source_kind)))||
			(r=window_arg_require(window_arg_u32(request,"sourceBustype",&bustype)))||
			(r=window_arg_require(window_arg_u32(request,"sourceVendor",&vendor)))||
			(r=window_arg_require(window_arg_u32(request,"sourceProduct",&product)))||
			(r=window_arg_require(window_arg_u32(request,"sourceVersion",&version)))||
			(r=window_arg_require(window_arg_u32(request,"inputType",&type)))||
			(r=window_arg_require(window_arg_u32(request,"inputCode",&code)))||
			(r=window_arg_require(window_arg_int(request,"inputValue",&input_value)))||
			(r=window_arg_uint(request,"timestampMs",INT64_MAX,&timestamp))||
			(r=window_arg_uint(request,"sequence",INT64_MAX,&sequence)))return r;
		if((source_kind!=WINDOW_INPUT_SOURCE_GAMEPAD&&
			source_kind!=WINDOW_INPUT_SOURCE_TOUCHSCREEN&&
			source_kind!=WINDOW_INPUT_SOURCE_TOUCHPAD)||
			bustype>UINT16_MAX||vendor>UINT16_MAX||product>UINT16_MAX||
			version>UINT16_MAX||input_value<INT32_MIN||input_value>INT32_MAX||
			!sequence)RET(EINVAL);
		if((type==EV_SYN&&(code>WINDOW_INPUT_SYN_MAX||input_value))||
			(type==EV_KEY&&(code>KEY_MAX||input_value<0||input_value>2))||
			(type==EV_ABS&&code>ABS_MAX)||
			(type==EV_REL&&(code>REL_MAX||source_kind!=WINDOW_INPUT_SOURCE_TOUCHPAD))||
			(type!=EV_SYN&&type!=EV_KEY&&type!=EV_ABS&&type!=EV_REL))RET(EINVAL);
		if(!target->device||!target->device->seat)RET(ENODEV);
		if(window_client_behind_lock(target))return EBUSY;
		source_id=(input_id){
			.bustype=(uint16_t)bustype,.vendor=(uint16_t)vendor,
			.product=(uint16_t)product,.version=(uint16_t)version,
		};
		input=(input_event_data){
			.timestamp_ms=timestamp,.sequence=sequence,.type=(uint16_t)type,
			.code=(uint16_t)code,.value=(int32_t)input_value,.synthetic=true,
		};
		if(source_kind==WINDOW_INPUT_SOURCE_TOUCHPAD)
			return window_seat_inject_pointer_input(
				target->device->seat,target->win,&input
			);
		{
			window_seat_state seat = {
				.keyboard_focus_id = WINDOW_UAPI_ID_AUTO,
			};
			bool allow_unfocused = target->role == WINDOW_ROLE_SHELL &&
				!strcmp(target->title, "Desktop Shell") && target->win->visible &&
				window_seat_get_state(target->device->seat, &seat) == 0 &&
				seat.keyboard_focus_id == WINDOW_SEAT_TARGET_NONE;
			return window_seat_inject_device_input(
				target->device->seat, target->win, &input, source_kind,
				&source_id,
				allow_unfocused
			);
		}
	}
	if(!strcmp(action,"cancelTouches")){
		if(!target->device||!target->device->seat)RET(ENODEV);
		return window_seat_cancel_touches(target->device->seat,target->win);
	}
	if(!strcmp(action,"setBorder")){
		if((r=window_arg_require(window_arg_u32(request,"width",&width)))||
			(r=window_arg_require(window_arg_u32(request,"argb",&value))))return r;
		r=window_set_border(target->win,width,window_color_from_argb(value));
		if(!r)r=window_client_queue_configure(target,cookie,0);
		return r;
	}
	if(!strcmp(action,"setOpacity")){
		if((r=window_arg_require(window_arg_u32(request,"opacity",&value))))return r;
		if(value>UINT8_MAX)return EINVAL;
		r=window_set_opacity(target->win,(uint8_t)value);
		if(!r)r=window_client_queue_configure(target,cookie,0);
		return r;
	}
	RET(EINVAL);
}

static int window_manager_activity(window_request*request,window_client*target){
	uint64_t generation;
	bool visible,focused;
	int r;
	if((r=window_arg_require(window_arg_uint(request,"generation",UINT64_MAX,&generation)))||
		(r=window_arg_require(window_arg_bool(request,"visible",&visible)))||
		(r=window_arg_require(window_arg_bool(request,"focused",&focused))))return r;
	if(!target->activity||(focused&&!visible))return EINVAL;
	if((r=window_manager_revalidate(request,target,generation,0))!=0)return r;
	if(visible){
		window_info info;
		window_desktop_info placement;
		window_desktop*desktop;
		if((r=window_get_info(target->win,&info))!=0)return r;
		if(!info.config.visible||!info.config.opacity)return EAGAIN;
		if(!(desktop=window_get_desktop(target->win)))return ENODEV;
		r=window_desktop_get_info(desktop,&placement);
		window_desktop_put(desktop);
		if(r)return r;
		if(!placement.active)return EAGAIN;
		if(focused){
			window_seat_state seat;
			if(!target->device->seat||window_seat_get_state(target->device->seat,&seat)!=0||
				seat.keyboard_focus_id!=info.config.id)return EAGAIN;
		}
	}
	if((r=window_manager_revalidate(request,target,generation,0))!=0)return r;
	return window_client_activity_update(target,visible,focused);
}

int window_method_manager_action(window_request*request){
	char action[16];
	struct window_event event;
	window_client*target=NULL;
	uint64_t cookie=0,birth=0;
	uint32_t id;
	bool locked=false;
	int r;
	r=kiosk_guard_display_check(request->client);
	if(r)return r;
	if((r=window_arg_require(window_arg_string(request,"action",action,sizeof(action))))||
		(r=window_arg_require(window_arg_u32(request,"id",&id))))return r;
	if(!strcmp(action,"injectKey")||!strcmp(action,"imeArm")||
		!strcmp(action,"imeDisarm")||!strcmp(action,"imeKey"))
		return window_manager_input_action(request,action,id);
	if((r=window_arg_uint(request,"cookie",UINT64_MAX,&cookie))&&r!=ENOENT)return r;
	if((r=window_arg_require(window_arg_uint(request,"birth",INT64_MAX,&birth))))return r;
	if(!birth)return EINVAL;
	if((r=window_manager_get(request->client,true,id,0,&target,NULL,NULL))!=0)return r==ENOENT?ESTALE:r;
	if((r=window_manager_lock(request,target,&locked))!=0)goto out;
	if(!(r=window_manager_revalidate(request,target,0,birth))){
		if(!strcmp(action,"activity"))r=window_manager_activity(request,target);
		else{
		window_info before,after;
		bool have_before=window_get_info(target->win,&before)==0;
		r=window_manager_perform(request,target,action,cookie);
		if(!r&&strcmp(action,"close")&&strcmp(action,"injectKey")&&strcmp(action,"injectInput")){
			bool changed=true,passive=window_ignores_input(target->win);
			bool have_after=window_get_info(target->win,&after)==0;
			if(have_before&&have_after)
				changed=before.config.x!=after.config.x||before.config.y!=after.config.y||
					before.config.width!=after.config.width||
					before.config.height!=after.config.height||
					before.config.border_width!=after.config.border_width||
					before.config.border_color.value!=after.config.border_color.value||
					before.config.visible!=after.config.visible||
					before.config.opacity!=after.config.opacity||
					before.z!=after.z||!strcmp(action,"setDesktop");
			if(changed&&(!passive||!have_before||!have_after||before.config.opacity==255||after.config.opacity==255)&&
				window_device_manager_snapshot_event(
				target,WINDOW_EVENT_MANAGER_CHANGED,&event
			)==0){
				event.cookie=cookie;
				window_device_manager_emit(target->device,&event);
			}
		}
		}
	}
	if(locked)mutex_unlock(&target->control_lock);
out:
	window_client_put(target);
	return r;
}

int window_method_manager_touchpad(window_request*request){
	input_id source_id;
	uint32_t bustype,vendor,product,version;
	bool grabbed;
	int r;
	if((r=window_arg_require(window_arg_u32(request,"sourceBustype",&bustype)))||
		(r=window_arg_require(window_arg_u32(request,"sourceVendor",&vendor)))||
		(r=window_arg_require(window_arg_u32(request,"sourceProduct",&product)))||
		(r=window_arg_require(window_arg_u32(request,"sourceVersion",&version)))||
		(r=window_arg_require(window_arg_bool(request,"grabbed",&grabbed))))return r;
	source_id=(input_id){
		.bustype=(uint16_t)bustype,.vendor=(uint16_t)vendor,
		.product=(uint16_t)product,.version=(uint16_t)version,
	};
	return window_input_set_touchpad_grab_owned(&source_id,grabbed,request->client);
}

int window_method_manager_snapshot(window_request*request){
	window_client*target=NULL;
	shmem_kmapping*mapping=NULL;
	color_format format;
	void*pixels;
	uint64_t generation=0,frame=0,requested=0,birth=0;
	uint32_t id,width,height,format_value;
	size_t bytes,stride,size,capacity;
	bool locked=false;
	int r;
	r=kiosk_guard_display_check(request->client);
	if(r)return r;
	if((r=window_arg_require(window_arg_u32(request,"id",&id)))||
		(r=window_arg_require(window_arg_u32(request,"width",&width)))||
		(r=window_arg_require(window_arg_u32(request,"height",&height)))||
		(r=window_arg_require(window_arg_u32(request,"format",&format_value))))return r;
	if((r=window_arg_uint(request,"generation",UINT64_MAX,&requested))&&r!=ENOENT)return r;
	if((r=window_arg_require(window_arg_uint(request,"birth",INT64_MAX,&birth))))return r;
	if(!id||id==WINDOW_UAPI_ID_AUTO||!birth||!width||!height)RET(EINVAL);
	if(width>WINDOW_MANAGER_SNAPSHOT_MAX_WIDTH||height>WINDOW_MANAGER_SNAPSHOT_MAX_HEIGHT||
		(uint64_t)width*height>WINDOW_MANAGER_SNAPSHOT_MAX_PIXELS)RET(E2BIG);
	CHKRET(window_manager_require(request->client));
	CHKRET(window_format_from_value(format_value,&format));
	bytes=color_format_bytes(format);
	if(!bytes||width>SIZE_MAX/bytes)RET(EOVERFLOW);
	stride=(size_t)width*bytes;
	size=(size_t)height*stride;
	if((r=window_arg_require(window_arg_shm(request,"pixels",true,&mapping,&pixels,&capacity))))return r;
	if(capacity<size){r=ENOSPC;goto out;}
	if((r=window_manager_get(request->client,true,id,requested,&target,&generation,NULL))!=0){
		if(r==ENOENT)r=ESTALE;
		goto out;
	}
	if((r=window_manager_lock(request,target,&locked))!=0)goto out_target;
	if(!(r=window_manager_revalidate(request,target,requested,birth)))
		r=window_surface_snapshot(target->win,pixels,size,width,height,stride,format,&frame);
	if(locked)mutex_unlock(&target->control_lock);
	if(!r){
		window_reply_uint(request,"stride",stride);
		window_reply_uint(request,"copied",size);
		window_reply_uint(request,"frame",frame);
		window_reply_uint(request,"generation",generation);
	}
out_target:
	window_client_put(target);
out:
	window_arg_shm_release(mapping);
	return r;
}

int window_method_manager_capture(window_request*request){
	shmem_kmapping*mapping=NULL;
	color_format format;
	screen*output;
	void*pixels;
	uint32_t format_value;
	size_t bytes,width,height,stride,size,capacity;
	int r;
	r=kiosk_guard_display_check(request->client);
	if(r)return r;
	if((r=window_arg_require(window_arg_u32(request,"format",&format_value))))return r;
	CHKRET(window_manager_require(request->client));
	CHKRET(window_format_from_value(format_value,&format));
	if(!(output=display_get_screen(request->device->display)))RET(ENODEV);
	display_put_screen(output);
	CHKRET(display_get_logical_size(request->device->display,&width,&height));
	bytes=color_format_bytes(format);
	if(!bytes||!width||!height||width>UINT32_MAX/bytes||height>UINT32_MAX)RET(EOVERFLOW);
	stride=width*bytes;
	if(height>SIZE_MAX/stride)RET(EOVERFLOW);
	size=height*stride;
	window_reply_uint(request,"width",width);
	window_reply_uint(request,"height",height);
	window_reply_uint(request,"stride",stride);
	if((r=window_arg_shm(request,"pixels",true,&mapping,&pixels,&capacity))==ENOENT)return 0;
	if(r)return r;
	/* The mode may change before the copy: the caller asks for the size again. */
	if(capacity<size)r=ENOSPC;
	else r=display_capture(request->device->display,pixels,size,width,height,stride,format);
	window_arg_shm_release(mapping);
	if(!r)window_reply_uint(request,"copied",size);
	return r;
}
