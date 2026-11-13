/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/rotation-lock.h>

bool gui_rotation_lock_valid(uint32_t rotation){
	return rotation==0||rotation==90||rotation==180||rotation==270;
}

void gui_rotation_lock_init(
	gui_rotation_lock*lock,uint32_t rotation,bool locked
){
	if(!lock)return;
	*lock=(gui_rotation_lock){
		.rotation=gui_rotation_lock_valid(rotation)?rotation:0,
		.locked=locked,
	};
}

bool gui_rotation_lock_set_locked(gui_rotation_lock*lock,bool locked){
	if(!lock||lock->locked==locked)return false;
	lock->locked=locked;
	if(!locked&&lock->pending){
		lock->rotation=lock->pending_rotation;
		lock->pending=false;
		lock->pending_rotation=0;
	}
	return true;
}

bool gui_rotation_lock_event(gui_rotation_lock*lock,uint32_t rotation){
	if(!lock||!gui_rotation_lock_valid(rotation))return false;
	if(lock->locked){
		if(rotation==lock->rotation)lock->pending=false,lock->pending_rotation=0;
		else lock->pending=true,lock->pending_rotation=rotation;
		return false;
	}
	if(lock->rotation==rotation)return false;
	lock->rotation=rotation;
	return true;
}
