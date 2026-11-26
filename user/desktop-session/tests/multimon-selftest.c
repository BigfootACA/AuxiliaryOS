/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../multimon.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

unsigned desktop_session_multimon_selftest(void){
	static desktop_multimon model;
	static desktop_multimon_window window;
	static desktop_multimon_move move;
	static desktop_multimon_move other;
	static desktop_multimon owned;
	static uint32_t topology_ids[2];
	static bool topology_present[2];
	uint64_t revision,stale;
	failures=0;
	desktop_multimon_init(&model);
	topology_ids[0]=1,topology_ids[1]=1;
	topology_present[0]=true,topology_present[1]=true;
	check(desktop_multimon_sync(
		&model,topology_ids,topology_present,2,4
	)<0&&errno==EEXIST,
		"topology snapshots reject duplicate display identities");
	topology_ids[1]=DESKTOP_MULTIMON_DISPLAY_NONE;
	check(desktop_multimon_sync(
		&model,topology_ids,topology_present,2,4
	)<0&&errno==EINVAL,
		"topology snapshots reject the reserved display identity");
	check(desktop_multimon_add_display(&model,1,4,10)==0&&
		desktop_multimon_add_display(&model,2,3,20)==0,
		"multi-monitor fixture adds two displays with independent workspace sets");
	check(desktop_multimon_register_window(&model,42,1,2)==0,
		"window registration records its source display and workspace");
	desktop_multimon_init(&owned);
	check(desktop_multimon_add_display(&owned,1,2,1)==0&&
		desktop_multimon_add_display(&owned,2,2,1)==0&&
		desktop_multimon_register_window_owned(&owned,9,1,0,101)==0&&
		desktop_multimon_prepare_move_owned(
		&owned,9,2,1,owned.revision,202,&other
	)<0&&errno==EPERM&&
		desktop_multimon_prepare_move_owned(
		&owned,9,2,1,owned.revision,101,&other
	)==0&&desktop_multimon_commit_move_owned(&owned,&other,202)<0&&
		errno==EPERM&&desktop_multimon_abort_move_owned(&owned,&other,101)==0&&
		desktop_multimon_unregister_window_owned(&owned,9,202)<0&&errno==EPERM&&
		desktop_multimon_unregister_window_owned(&owned,9,101)==0&&
		desktop_multimon_register_window_owned(&owned,10,1,0,101)==0&&
		desktop_multimon_prepare_move_owned(
		&owned,10,2,1,owned.revision,101,&other
	)==0&&desktop_multimon_unregister_window_owned(&owned,10,101)==0&&
		desktop_multimon_commit_move_owned(&owned,&other,101)<0&&errno==ECANCELED,
		"window and move tokens remain bound to their registering session");
	check(desktop_multimon_set_workspace(&model,1,3,0,&revision)==0&&
		desktop_multimon_display_workspace(&model,1)==3&&
		desktop_multimon_display_workspace(&model,2)==0,
		"switching one display workspace leaves the other display unchanged");
	stale=revision;
	check(desktop_multimon_prepare_move(&model,42,2,1,revision,&move)==0&&
		move.source_display==1&&move.target_display==2&&
		desktop_multimon_get_window(&model,42,&window)==0&&window.display==1,
		"cross-display move prepares without exposing a partial destination");
	check(desktop_multimon_commit_move(&model,&move)==0&&
		desktop_multimon_get_window(&model,42,&window)==0&&window.display==2&&
		window.workspace==1&&window.generation>0,
		"committing a move preserves window identity and changes its workspace");
	check(desktop_multimon_prepare_move(&model,42,1,0,stale,&move)<0&&errno==ESTALE,
		"a stale revision cannot move a window after another commit");
	check(desktop_multimon_set_workspace(&model,2,2,stale,&revision)<0&&errno==ESTALE,
		"a stale revision cannot change an independent display workspace");
	check(desktop_multimon_prepare_move(&model,42,9,0,model.revision,&move)<0&&errno==ENODEV,
		"an absent destination display is rejected");
	check(desktop_multimon_prepare_move(&model,42,1,99,model.revision,&move)<0&&errno==EINVAL,
		"a workspace outside the destination display is rejected");
	check(desktop_multimon_prepare_move(&model,42,1,0,model.revision,&move)==0&&
		desktop_multimon_prepare_move(&model,42,2,0,model.revision,&other)<0&&errno==EBUSY&&
		desktop_multimon_abort_move(&model,&move)==0&&
		desktop_multimon_get_window(&model,42,&window)==0&&window.display==2,
		"a pending move serializes requests and abort restores the source");
	check(desktop_multimon_prepare_move(&model,42,1,0,model.revision,&move)==0&&
		desktop_multimon_remove_display(&model,1,2)==0&&
		desktop_multimon_commit_move(&model,&move)<0&&errno==ECANCELED&&
		desktop_multimon_get_window(&model,42,&window)==0&&window.display==2,
		"topology removal cancels a stale move without parking a live window");
	check(desktop_multimon_register_window(&model,7,1,1)<0&&errno==ENODEV,
		"new windows cannot target a removed display");
	check(desktop_multimon_register_window(&model,7,2,2)==0&&
		desktop_multimon_set_workspace(&model,2,2,0,&revision)==0&&
		desktop_multimon_remove_display(&model,2,0)==0&&
		desktop_multimon_get_window(&model,7,&window)==0&&window.parked,
		"removing the final display parks windows instead of losing their identity");
	check(desktop_multimon_add_display(&model,2,3,30)==0&&
		desktop_multimon_get_window(&model,7,&window)==0&&!window.parked&&
		window.display==2&&window.workspace==2&&
		desktop_multimon_display_workspace(&model,2)==2,
		"reattaching a display restores parked windows and its workspace");
	check(desktop_multimon_add_display(&model,3,2,30)==0&&
		desktop_multimon_prepare_move(&model,7,3,1,model.revision,&move)==0&&
		desktop_multimon_commit_move(&model,&move)==0&&
		desktop_multimon_get_window(&model,7,&window)==0&&!window.parked&&window.display==3,
		"a restored window can move to another attached display");
	desktop_multimon_init(&model);
	topology_ids[0]=11,topology_ids[1]=12;
	topology_present[0]=false,topology_present[1]=true;
	check(desktop_multimon_add_display(&model,11,2,1)==0&&
		desktop_multimon_register_window(&model,88,11,1)==0&&
		desktop_multimon_sync(&model,topology_ids,topology_present,2,2)==0&&
		desktop_multimon_get_window(&model,88,&window)==0&&
		!window.parked&&window.display==12&&window.workspace==0,
		"topology sync adds live outputs before removing one and falls back safely");
	check(desktop_multimon_remove_display(&model,12,DESKTOP_MULTIMON_DISPLAY_NONE)==0&&
		desktop_multimon_sync(&model,topology_ids,topology_present,2,2)==0&&
		desktop_multimon_get_window(&model,88,&window)==0&&
		!window.parked&&window.display==12,
		"topology sync reattaches a parked window when an output returns");
	return failures;
}
