/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/rotation-lock.h>
#include<stdio.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void test_rotation_events(void){
	gui_rotation_lock lock;
	gui_rotation_lock_init(&lock,0,false);
	check(gui_rotation_lock_event(&lock,90),
		"an unlocked orientation event applies");
	check(lock.rotation==90,"the accepted orientation is current");
	check(gui_rotation_lock_set_locked(&lock,true),
		"the lock can be enabled");
	check(!gui_rotation_lock_event(&lock,180)&&lock.rotation==90&&
		lock.pending&&lock.pending_rotation==180,
		"a locked orientation event is ignored and remembered");
	check(!gui_rotation_lock_event(&lock,270)&&lock.rotation==90&&
		lock.pending_rotation==270,
		"the newest ignored orientation replaces the pending one");
	check(!gui_rotation_lock_event(&lock,90)&&!lock.pending&&
		!lock.pending_rotation,
		"an event for the shown orientation discards a stale pending one");
	check(!gui_rotation_lock_event(&lock,180)&&lock.pending_rotation==180,
		"a later orientation is pending again");
	check(!gui_rotation_lock_event(&lock,45)&&lock.pending_rotation==180,
		"an invalid event leaves the pending orientation untouched");
	check(gui_rotation_lock_set_locked(&lock,false)&&lock.rotation==180&&
		!lock.pending,
		"unlocking applies the newest orientation seen while locked");
	check(!gui_rotation_lock_event(&lock,45)&&lock.rotation==180,
		"an unsupported orientation is ignored");
	check(!gui_rotation_lock_event(&lock,180),
		"an unchanged orientation is not a change");
	check(gui_rotation_lock_set_locked(&lock,true)&&
		!gui_rotation_lock_set_locked(&lock,true),
		"a repeated lock request does not change state");
	check(gui_rotation_lock_set_locked(&lock,false)&&lock.rotation==180,
		"unlocking without a pending event keeps the shown orientation");
	gui_rotation_lock_init(&lock,180,true);
	check(lock.rotation==180&&lock.locked&&!lock.pending,
		"initialisation keeps a valid orientation and lock state");
	gui_rotation_lock_init(&lock,45,false);
	check(lock.rotation==0,"invalid initial orientation falls back to zero");
}

int main(void){
	test_rotation_events();
	if(failures){
		printf("rotation selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("rotation selftest: all checks passed\n");
	return 0;
}
