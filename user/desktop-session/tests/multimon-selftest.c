/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../multimon.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;

typedef struct migration_mock{
	unsigned freeze,cancel,move,create,retire,focus,route,placeholder;
}migration_mock;

static int migration_freeze(void*opaque,const desktop_multimon_window*window){
	migration_mock*mock=opaque;(void)window;mock->freeze++;return 0;
}
static int migration_cancel(void*opaque,const desktop_multimon_window*window){
	migration_mock*mock=opaque;(void)window;mock->cancel++;return 0;
}
static int migration_move(void*opaque,const desktop_multimon_window*window,
	uint32_t display,uint32_t workspace,const desktop_multimon_rect*rect){
	migration_mock*mock=opaque;(void)window;(void)display;(void)workspace;(void)rect;mock->move++;return 0;
}
static int migration_create(void*opaque,const desktop_multimon_window*window,
	uint32_t display,uint32_t workspace,const desktop_multimon_rect*rect,uint32_t*replacement){
	migration_mock*mock=opaque;(void)window;(void)display;(void)workspace;(void)rect;mock->create++;*replacement=77;return 0;
}
static int migration_retire(void*opaque,const desktop_multimon_window*window){
	migration_mock*mock=opaque;(void)window;mock->retire++;return 0;
}
static int migration_focus(void*opaque,uint32_t seat,uint32_t window){
	migration_mock*mock=opaque;(void)seat;(void)window;mock->focus++;return 0;
}
static int migration_route(void*opaque,uint32_t seat,uint32_t window,uint64_t generation){
	migration_mock*mock=opaque;(void)seat;(void)window;(void)generation;mock->route++;return 0;
}
static int migration_placeholder(void*opaque,const desktop_multimon_window*window,bool visible){
	migration_mock*mock=opaque;(void)window;(void)visible;mock->placeholder++;return 0;
}

static const desktop_multimon_migration_ops migration_ops={
	.freeze_input=migration_freeze,.cancel_input=migration_cancel,
	.move_window=migration_move,.create_destination=migration_create,
	.retire_window=migration_retire,.restore_focus=migration_focus,
	.route_input=migration_route,.show_placeholder=migration_placeholder,
};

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
	{
		desktop_multimon_output outputs[2]={0};
			desktop_multimon_window migrated={0};
		desktop_multimon_move private_move={0};
		migration_mock mock={0};
			uint32_t a=0,b=0,replaced_id=0;
			int64_t logical_x=0,logical_y=0;
		uint64_t cap=0;
		outputs[0]=(desktop_multimon_output){
			.key="connector:alpha/edid:one",.transport_index=3,.generation=4,
			.geometry=(desktop_multimon_rect){.width=1920,.height=1080},
			.workarea=(desktop_multimon_rect){.width=1920,.height=1040},
			.logical_dpi=160,.physical_dpi=160,.ui_scale_milli=1000,
			.font_scale_milli=1000,.workspace_count=4,.present=true,
		};
		outputs[1]=(desktop_multimon_output){
			.key="connector:beta/edid:two",.transport_index=9,.generation=8,
			.geometry=(desktop_multimon_rect){.x=1920,.width=2560,.height=1440},
			.workarea=(desktop_multimon_rect){.x=1920,.width=2560,.height=1400},
			.logical_dpi=320,.physical_dpi=320,.ui_scale_milli=1250,
			.font_scale_milli=1100,.workspace_count=3,.present=true,
		};
		desktop_multimon_init(&model);
			{
				struct{desktop_multimon_output output;uint32_t canary;} oversized={0};
				memset(oversized.output.key,'/',sizeof(oversized.output.key));
				oversized.canary=UINT32_C(0xaaaaaaaa);
				errno=0;
				check(desktop_multimon_add_output(&model,&oversized.output)<0&&
					errno==EINVAL&&oversized.canary==UINT32_C(0xaaaaaaaa)&&
					model.display_count==0,
					"oversized slash-containing connector keys are rejected without corruption");
			}
		check(desktop_multimon_sync_outputs(&model,outputs,2)==0&&
			desktop_multimon_display_id(&model,outputs[0].key,&a)==0&&
			desktop_multimon_display_id(&model,outputs[1].key,&b)==0&&
			a!=outputs[0].transport_index&&b!=outputs[1].transport_index&&a!=b,
			"connector and EDID keys identify displays independently of transport indexes");
		check(desktop_multimon_pixels_to_logical(&model,b,125,250,&logical_x,&logical_y)==0&&
			logical_x==50&&logical_y==100,
			"per-display DPI and UI scale convert pixels to logical coordinates");
		{
			desktop_multimon_output replaced=outputs[0];
			replaced.transport_index=11,replaced.generation=9;
			check(desktop_multimon_add_output(&model,&replaced)==0&&
				desktop_multimon_display_id(&model,replaced.key,&replaced_id)==0&&
				replaced_id==a&&model.displays[0].generation==9,
				"re-enumeration keeps connector identity while advancing attach generation");
		}
		desktop_multimon_set_migration_ops(&model,&migration_ops,&mock);
		check(desktop_multimon_register_window_connection(
			&model,90,90,a,1,500,11,0)==0&&
			desktop_multimon_window_capability(&model,90,11,&cap)==0&&cap!=0&&
			desktop_multimon_get_window(&model,90,&migrated)==0,
			"window registration binds a validated handle and IPCBUS owner");
			check(desktop_multimon_register_window_connection(
				&model,91,90,a,1,500,12,0)<0&&errno==EEXIST,
				"a second registration cannot claim an already owned window handle");
		migrated.logical_rect=(desktop_multimon_rect){.x=100,.y=80,.width=600,.height=400};
		migrated.focused_seats=(1U<<2)|(1U<<3);
		migrated.input_seats=(1U<<2)|(1U<<3);
		model.windows[0]=migrated;
		check(desktop_multimon_remove_display(&model,a,b)==0&&
			desktop_multimon_get_window(&model,90,&migrated)==0&&
			migrated.display==b&&!migrated.parked&&mock.freeze==1&&mock.cancel==1&&
			mock.move==1&&mock.focus==2&&mock.route==1,
			"hotplug freezes and cancels input, moves a real window, then restores focus and routing");
		check(desktop_multimon_prepare_move_connection(
			&model,90,a,0,NULL,model.revision,500,11,cap,10,&private_move
		)<0&&errno==ENODEV,
			"a move cannot target a detached connector");
		check(desktop_multimon_prepare_move_connection(
			&model,90,b,0,NULL,model.revision,500,11,cap,10,&private_move
		)==0&&desktop_multimon_commit_move_connection(&model,&private_move,12,cap)<0&&
			errno==EPERM&&desktop_multimon_abort_move_connection(&model,&private_move,12,cap)<0&&
			errno==EPERM&&desktop_multimon_abort_move_connection(&model,&private_move,11,cap)==0,
			"a different IPCBUS client cannot commit or abort another owner's operation");
		check(desktop_multimon_prepare_move_connection(
			&model,90,b,0,NULL,model.revision,500,11,cap,100,&private_move
		)==0&&desktop_multimon_expire_moves(&model,100+DESKTOP_MULTIMON_MOVE_TTL_MS+1U)==1&&
			desktop_multimon_commit_move_connection(&model,&private_move,11,cap)<0&&
			errno==ECANCELED,
			"an expired operation reference cannot be committed");
		check(desktop_multimon_release_owner(&model,11)==1&&
			desktop_multimon_get_window(&model,90,&migrated)<0&&errno==ENOENT,
			"disconnect cleanup releases registrations and pending operations");
	}
	return failures;
}
