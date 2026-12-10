/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "mobile-navigation.h"
#include <errno.h>
#include <limits.h>
#include <string.h>

int desktop_shell_mobile_navigation_recents_tap(
	desktop_shell_mobile_navigation *navigation, bool recents_open,
	uint64_t now_ms, desktop_shell_mobile_recents_action *action
){
	bool quick;
	if(!navigation||!action){
		errno=EINVAL;
		return -1;
	}
	quick=navigation->recents_tap_valid&&now_ms>=navigation->last_recents_tap_ms&&
		now_ms-navigation->last_recents_tap_ms<=
		DESKTOP_SHELL_MOBILE_RECENTS_DOUBLE_TAP_MS;
	if(!recents_open){
		*action=DESKTOP_SHELL_MOBILE_RECENTS_OPEN;
		navigation->last_recents_tap_ms=now_ms;
		navigation->recents_tap_valid=true;
		return 0;
	}
	*action=quick?DESKTOP_SHELL_MOBILE_RECENTS_PREVIOUS:
		DESKTOP_SHELL_MOBILE_RECENTS_CLOSE;
	navigation->last_recents_tap_ms=0;
	navigation->recents_tap_valid=false;
	return 0;
}

bool desktop_shell_mobile_navigation_empty_tap(
	bool recents_open, desktop_shell_mobile_tap_target target
){
	return recents_open&&(
		target==DESKTOP_SHELL_MOBILE_TAP_WORKSPACE||
		target==DESKTOP_SHELL_MOBILE_TAP_TASK_GRID||
		target==DESKTOP_SHELL_MOBILE_TAP_EMPTY_LABEL
	);
}

int desktop_shell_mobile_mru_note(
	desktop_shell_mobile_mru *mru, uint32_t id, uint64_t birth
){
	desktop_shell_mobile_mru_entry entry;
	size_t index;
	if(!mru||!id||!birth){errno=EINVAL;return -1;}
	entry=(desktop_shell_mobile_mru_entry){.id=id,.birth=birth};
	for(index=0;index<mru->count;index++)
		if(mru->items[index].id==id&&mru->items[index].birth==birth)break;
	if(index==mru->count){
		if(mru->count<DESKTOP_SHELL_MOBILE_MRU_MAX)mru->count++;
		else index=mru->count-1U;
	}else if(index+1U<mru->count)
		memmove(&mru->items[index],&mru->items[index+1],
			(mru->count-index-1U)*sizeof(mru->items[0]));
	memmove(&mru->items[1],&mru->items[0],
			(index?index:mru->count-1U)*sizeof(mru->items[0]));
	mru->items[0]=entry;
	return 0;
}

static bool desktop_shell_mobile_mru_live(
	const desktop_shell_mobile_mru_entry *entry,
	const struct wm_window_info *windows,size_t count
){
	if(!entry||!windows)return false;
	for(size_t index=0;index<count;index++)
		if(windows[index].id==entry->id&&windows[index].birth==entry->birth&&
			(windows[index].flags&WINDOW_STATE_VISIBLE))return true;
	return false;
}

int desktop_shell_mobile_mru_previous(
	const desktop_shell_mobile_mru *mru, uint32_t current_id,
	uint64_t current_birth, const struct wm_window_info *windows,
	size_t count, uint32_t *id, uint64_t *birth
){
	size_t current=SIZE_MAX;
	if(!mru||!windows||!id||!birth){errno=EINVAL;return -1;}
	for(size_t index=0;index<mru->count;index++)
		if(mru->items[index].id==current_id&&
			mru->items[index].birth==current_birth){current=index;break;}
	if(current==SIZE_MAX)current=SIZE_MAX-1U;
	for(size_t index=current+1U;index<mru->count;index++)
		if(desktop_shell_mobile_mru_live(&mru->items[index],windows,count)){
			*id=mru->items[index].id,*birth=mru->items[index].birth;
			return 1;
		}
	return 0;
}

void desktop_shell_mobile_mru_clear(desktop_shell_mobile_mru *mru){
	if(mru)*mru=(desktop_shell_mobile_mru){0};
}

int desktop_shell_mobile_navigation_previous_task(
	const desktop_shell_mobile_mru *mru, uint32_t current_id,
	uint64_t current_birth, const struct wm_window_info *windows,
	size_t count, uint32_t *id, uint64_t *birth
){
	return desktop_shell_mobile_mru_previous(
		mru,current_id,current_birth,windows,count,id,birth
	);
}

bool desktop_shell_mobile_navigation_reveal_bars(
	uint32_t edge, bool *status_bar, bool *navigation_bar
){
	if(!status_bar||!navigation_bar){errno=EINVAL;return false;}
	*status_bar=*navigation_bar=false;
	if(edge==WINDOW_GESTURE_EDGE_TOP)*status_bar=true;
	else if(edge==WINDOW_GESTURE_EDGE_BOTTOM)*navigation_bar=true;
	else return false;
	return true;
}

bool desktop_shell_mobile_navigation_scroll_update(
	desktop_shell_mobile_scroll_state *state,
	desktop_shell_mobile_scroll_phase phase, int32_t offset_x
){
	if(!state)return false;
	state->offset_x=offset_x;
	if(phase==DESKTOP_SHELL_MOBILE_SCROLL_BEGIN){
		state->active=true;
		state->accessibility_suspended=true;
		return false;
	}
	if(phase==DESKTOP_SHELL_MOBILE_SCROLL_MOTION)return false;
	if(phase!=DESKTOP_SHELL_MOBILE_SCROLL_END||!state->active)return false;
	state->active=false;
	state->accessibility_suspended=false;
	return true;
}

bool desktop_shell_mobile_navigation_app_gone(
	bool app_view, bool shade_open, bool app_gone, bool *pending
){
	if(!pending||!app_view)return false;
	if(shade_open){
		if(app_gone)*pending=true;
		return false;
	}
	if(!*pending&&!app_gone)return false;
	*pending=false;
	return true;
}
