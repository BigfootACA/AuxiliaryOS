/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../wm-private.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define WM_TEST_ACTION_CAPACITY 32U

typedef struct wm_action_mock wm_action_mock;

struct wm_action_mock{
	struct window_ioctl_manager_action actions[WM_TEST_ACTION_CAPACITY];
	size_t count;
	size_t fail_at;
};

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int wm_mock_ioctl(
	void*opaque,int fd,unsigned long action,void*value
){
	wm_action_mock*mock=opaque;
	if(fd!=7||action!=WINDOW_IOC_MANAGER_ACTION||!value){errno=EINVAL;return -1;}
	if(mock->count>=WM_TEST_ACTION_CAPACITY){errno=ENOSPC;return -1;}
	mock->actions[mock->count++]=*(struct window_ioctl_manager_action*)value;
	if(mock->fail_at&&mock->count==mock->fail_at){errno=EIO;return -1;}
	return 0;
}

static const gui_window_client_ops wm_mock_ops={.ioctl=wm_mock_ioctl};

static void wm_mock_state_init(wm_state*state,wm_action_mock*mock){
	memset(state,0,sizeof(*state));
	memset(mock,0,sizeof(*mock));
	gui_window_client_init(&state->manager);
	state->manager.ops=&wm_mock_ops;
	state->manager.opaque=mock;
	state->manager.fd=7;
}

static bool wm_mock_action(
	const wm_action_mock*mock,size_t index,uint32_t action,uint32_t id,
	uint32_t value
){
	return index<mock->count&&mock->actions[index].action==action&&
		mock->actions[index].id==id&&mock->actions[index].value==value;
}

static bool wm_mock_move(
	const wm_action_mock*mock,size_t index,uint32_t id,int64_t x,int64_t y
){
	return index<mock->count&&
		mock->actions[index].action==WINDOW_MANAGER_MOVE&&
		mock->actions[index].id==id&&mock->actions[index].x==x&&
		mock->actions[index].y==y;
}

static bool wm_mock_resize(
	const wm_action_mock*mock,size_t index,uint32_t id,
	uint32_t width,uint32_t height
){
	return index<mock->count&&
		mock->actions[index].action==WINDOW_MANAGER_RESIZE&&
		mock->actions[index].id==id&&mock->actions[index].width==width&&
		mock->actions[index].height==height;
}

static void test_ipc_capacity(void){
	wm_state state={0};
	for(size_t index=0;index<64U;index++){
		check(wm_ipc_client_reserve(&state,index+1U)==0,
			"IPC client table grows for every admitted connection");
		state.ipc_clients[index].fd=(int)index+3;
		state.ipc_count++;
	}
	check(state.ipc_count==64U&&state.ipc_capacity>=state.ipc_count&&
		state.ipc_clients[0].fd==3&&state.ipc_clients[63].fd==66,
		"IPC client growth preserves existing connection records");
	errno=0;
	check(wm_ipc_client_reserve(&state,SIZE_MAX)<0&&errno==EOVERFLOW&&
		state.ipc_count==64U,
		"IPC client growth rejects an overflowing allocation");
	free(state.ipc_clients);
}

static void test_frame_state(void){
	wm_state state={.output_width=1280,.output_height=720};
	wm_frame frame={.client_x=120,.client_y=140,.client_width=640,.client_height=400};
	wm_frame_geometry workspace;
	struct window_ioctl_window client={
		.flags=WINDOW_STATE_VISIBLE,
		.x=0,
		.y=WM_DESKTOP_PANEL_HEIGHT+WM_TITLEBAR_HEIGHT,
		.width=1280,
		.height=720-WM_DESKTOP_PANEL_HEIGHT-WM_TITLEBAR_HEIGHT,
	};
	check(wm_frame_workspace_geometry(&state,&workspace)==0&&
		workspace.x==0&&workspace.y==68&&workspace.width==1280&&workspace.height==652,
		"maximized geometry fills the desktop workspace below the panel");
	state.mobile_layout=true;
	errno=0;
	check(wm_frame_workspace_geometry(&state,&workspace)<0&&errno==ENOSPC,
		"mobile layouts reject desktop maximization");
	state.mobile_layout=false;
	wm_frame_capture_normal(&frame);
	frame.client_x=client.x;
	frame.client_y=client.y;
	frame.client_width=client.width;
	frame.client_height=client.height;
	frame.maximized=true;
	wm_frame_observe_client(&state,&frame,&client);
	check(frame.maximized&&frame.normal.x==120&&frame.normal.y==140,
		"matching configure events preserve maximized state and restore geometry");
	client.x=16;
	wm_frame_observe_client(&state,&frame,&client);
	check(!frame.maximized&&frame.normal.x==16&&frame.normal.width==1280,
		"external geometry changes leave maximized state and become restore geometry");
	check(!wm_frame_title_click(&frame,1000)&&wm_frame_title_click(&frame,1400)&&
		!wm_frame_title_click(&frame,1401)&&!wm_frame_title_click(&frame,2000)&&
		!wm_frame_title_click(&frame,2401),
		"titlebar double-click detection accepts only consecutive clicks within its threshold");
}

static void test_visibility_rollback(void){
	wm_state state;
	wm_action_mock mock;
	wm_frame frame={.client_id=11,.frame_id=22,.visible=true};
	wm_mock_state_init(&state,&mock);
	mock.fail_at=2;
	errno=0;
	check(wm_frame_minimize(&state,&frame)<0&&errno==EIO&&mock.count==3&&
		wm_mock_action(&mock,0,WINDOW_MANAGER_SET_VISIBLE,22,0)&&
		wm_mock_action(&mock,1,WINDOW_MANAGER_SET_VISIBLE,11,0)&&
		wm_mock_action(&mock,2,WINDOW_MANAGER_SET_VISIBLE,22,1)&&
		frame.visible&&!frame.minimized,
		"failed client minimization restores the titlebar visibility transaction");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_minimize(&state,&frame)==0&&mock.count==2&&
		wm_mock_action(&mock,0,WINDOW_MANAGER_SET_VISIBLE,22,0)&&
		wm_mock_action(&mock,1,WINDOW_MANAGER_SET_VISIBLE,11,0)&&
		!frame.visible&&frame.minimized,
		"minimization hides the titlebar before its client and records state");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_restore(&state,&frame)==0&&mock.count==2&&
		wm_mock_action(&mock,0,WINDOW_MANAGER_SET_VISIBLE,11,1)&&
		wm_mock_action(&mock,1,WINDOW_MANAGER_SET_VISIBLE,22,1)&&
		frame.visible&&!frame.minimized,
		"restoration shows the client before its titlebar and clears minimized state");
}

static void test_frame_request_dispatch(void){
	wm_state state;
	wm_action_mock mock;
	wm_frame frame={
		.client_id=11,
		.frame_id=22,
		.client_x=100,
		.client_y=120,
		.client_width=400,
		.client_height=300,
		.visible=true,
		.alive=true,
	};
	wm_frame*frames[]={&frame};
	wm_mock_state_init(&state,&mock);
	state.frames=frames;
	state.frame_count=1;
	state.output_width=800;
	state.output_height=600;
	errno=0;
	check(wm_dispatch_frame_request(&state,WM_MSG_CLOSE,11)<0&&errno==EINVAL&&
		!mock.count,"frame request dispatch rejects unrelated IPC operations");
	errno=0;
	check(wm_dispatch_frame_request(&state,WM_MSG_MINIMIZE,99)<0&&errno==ENOENT&&
		!mock.count,"frame request dispatch rejects unknown window identifiers");
	check(wm_dispatch_frame_request(&state,WM_MSG_MINIMIZE,11)==0&&
		mock.count==2&&frame.minimized&&!frame.visible,
		"client identifiers dispatch IPC minimization to the frame state machine");
	memset(&mock,0,sizeof(mock));
	frame.minimized=false;
	frame.visible=true;
	check(wm_dispatch_frame_request(&state,WM_MSG_TOGGLE_MAXIMIZE,22)==0&&
		mock.count==4&&frame.maximized,
		"titlebar identifiers dispatch IPC maximization to the paired client frame");
}

static void test_maximize_rollback(void){
	wm_state state;
	wm_action_mock mock;
	wm_frame frame={
		.client_id=11,
		.frame_id=22,
		.client_x=100,
		.client_y=120,
		.client_width=400,
		.client_height=300,
		.visible=true,
	};
	wm_mock_state_init(&state,&mock);
	state.output_width=800;
	state.output_height=600;
	mock.fail_at=4;
	errno=0;
	check(wm_frame_toggle_maximize(&state,&frame)<0&&errno==EIO&&mock.count==7&&
		wm_mock_move(&mock,0,22,0,40)&&wm_mock_move(&mock,1,11,0,68)&&
		wm_mock_resize(&mock,2,22,800,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,3,11,800,532)&&
		wm_mock_resize(&mock,4,22,400,WM_TITLEBAR_HEIGHT)&&
		wm_mock_move(&mock,5,22,100,92)&&wm_mock_move(&mock,6,11,100,120)&&
		frame.client_x==100&&frame.client_y==120&&frame.client_width==400&&
		frame.client_height==300&&!frame.maximized&&!frame.normal_valid,
		"failed client maximization rolls back frame size and paired positions");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_toggle_maximize(&state,&frame)==0&&mock.count==4&&
		wm_mock_move(&mock,0,22,0,40)&&wm_mock_move(&mock,1,11,0,68)&&
		wm_mock_resize(&mock,2,22,800,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,3,11,800,532)&&
		frame.client_x==0&&frame.client_y==68&&frame.client_width==800&&
		frame.client_height==532&&frame.maximized&&frame.normal_valid&&
		frame.normal.x==100&&frame.normal.y==120&&frame.normal.width==400&&
		frame.normal.height==300,
		"maximization saves normal geometry and applies the desktop workspace atomically");
	memset(&mock,0,sizeof(mock));
	check(wm_frame_toggle_maximize(&state,&frame)==0&&mock.count==4&&
		wm_mock_move(&mock,0,22,100,92)&&wm_mock_move(&mock,1,11,100,120)&&
		wm_mock_resize(&mock,2,22,400,WM_TITLEBAR_HEIGHT)&&
		wm_mock_resize(&mock,3,11,400,300)&&
		frame.client_x==100&&frame.client_y==120&&frame.client_width==400&&
		frame.client_height==300&&!frame.maximized,
		"restore reapplies the exact saved client geometry");
}

int main(void){
	test_ipc_capacity();
	test_frame_state();
	test_visibility_rollback();
	test_frame_request_dispatch();
	test_maximize_rollback();
	if(failures){
		printf("window-manager selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("window-manager selftest: all checks passed");
	return 0;
}
