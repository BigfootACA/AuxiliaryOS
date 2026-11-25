/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/task-stack.h>
#include<errno.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void test_launch_modes(desktop_task_manager*manager){
	struct desktop_task_start_request request={
		.component="editor",
		.mode=DESKTOP_TASK_LAUNCH_STANDARD,
	};
	struct desktop_task_start_result first={0},second={0},top={0},single={0};
	struct desktop_task_summary summary={0};
	check(desktop_task_start(manager,&request,&first)==0&&first.task_created&&
		first.action==DESKTOP_TASK_START_PUSHED,
		"standard launch creates a task and pushes its root activity");
	request.task=first.task;
	check(desktop_task_start(manager,&request,&second)==0&&
		second.activity!=first.activity&&second.action==DESKTOP_TASK_START_PUSHED,
		"standard launch pushes a second activity on the same task");
	request.mode=DESKTOP_TASK_LAUNCH_SINGLE_TOP;
	check(desktop_task_start(manager,&request,&top)==0&&
		top.activity==second.activity&&
		top.action==DESKTOP_TASK_START_DELIVERED_TOP,
		"singleTop delivers to a matching top activity without pushing");
	request.component="settings";
	request.mode=DESKTOP_TASK_LAUNCH_STANDARD;
	check(desktop_task_start(manager,&request,&single)==0&&
		single.activity!=second.activity,
		"a different component is pushed independently");
	request.component="editor";
	request.mode=DESKTOP_TASK_LAUNCH_SINGLE_TASK;
	check(desktop_task_start(manager,&request,&single)==0&&
		single.action==DESKTOP_TASK_START_REUSED_SINGLE_TASK&&single.activity==first.activity&&
		single.popped==2,
		"singleTask activates its target and pops activities above it");
	check(desktop_task_summary(manager,first.task,&summary)==0&&
		summary.activity_count==1&&summary.top==first.activity&&summary.focused,
		"singleTask leaves one resumed root activity focused");
}

static void test_back_precedence(desktop_task_manager*manager){
	struct desktop_task_start_request request={
		.component="dialog",
		.mode=DESKTOP_TASK_LAUNCH_STANDARD,
		.new_instance=true,
		.supports_multiple=true,
	};
	struct desktop_task_start_result started={0};
	struct desktop_task_back_result result={0};
	struct desktop_task_summary summary={0};
	check(desktop_task_start(manager,&request,&started)==0,
		"a second task can be created when multiple instances are allowed");
	check(desktop_task_set_back_state(manager,started.task,started.activity,
		true,true,true)==0,
		"the top activity accepts modal, IME and view back state");
	check(desktop_task_back(manager,started.task,&result)==0&&
		result.action==DESKTOP_TASK_BACK_MODAL,
		"Back dismisses a modal before touching IME or the stack");
	check(desktop_task_back(manager,started.task,&result)==0&&
		result.action==DESKTOP_TASK_BACK_IME,
		"Back dismisses IME after the modal is gone");
	check(desktop_task_back(manager,started.task,&result)==0&&
		result.action==DESKTOP_TASK_BACK_VIEW,
		"Back gives the current view handler the next chance");
	check(desktop_task_back(manager,started.task,&result)==0&&
		result.action==DESKTOP_TASK_BACK_TASK,
		"Back backgrounds a root task after its local handlers are exhausted");
	check(desktop_task_summary(manager,started.task,&summary)==0&&
		!summary.focused&&summary.background,
		"root Back leaves the task unfocused and backgrounded");
	check(desktop_task_activate(manager,started.task)==0&&
		desktop_task_summary(manager,started.task,&summary)==0&&summary.focused&&
		!summary.background,
		"activating a task restores its top activity");
}

static void test_activity_pop(desktop_task_manager*manager){
	struct desktop_task_start_request request={
		.component="viewer",
		.mode=DESKTOP_TASK_LAUNCH_STANDARD,
		.new_instance=true,
		.supports_multiple=true,
	};
	struct desktop_task_start_result root={0},child={0};
	struct desktop_task_back_result result={0};
	check(desktop_task_start(manager,&request,&root)==0,
		"pop test root launch succeeds");
	request.task=root.task;
	request.new_instance=false;
	check(desktop_task_start(manager,&request,&child)==0,
		"pop test child launch succeeds");
	check(desktop_task_back(manager,root.task,&result)==0&&
		result.action==DESKTOP_TASK_BACK_ACTIVITY&&result.activity==child.activity&&
		result.revealed==root.activity,
		"unconsumed Back pops exactly one activity");
}

static void test_return_token(desktop_task_manager*manager){
	struct desktop_task_start_request source_request={
		.component="source",
		.mode=DESKTOP_TASK_LAUNCH_STANDARD,
		.new_instance=true,
		.supports_multiple=true,
	};
	struct desktop_task_start_request target_request={
		.component="target",
		.mode=DESKTOP_TASK_LAUNCH_STANDARD,
	};
	struct desktop_task_start_result source={0},target={0};
	check(desktop_task_start(manager,&source_request,&source)==0,
		"return-token source launch succeeds");
	target_request.source_task=source.task;
	target_request.source_activity=source.activity;
	check(desktop_task_start(manager,&target_request,&target)==0&&
		target.return_token!=0,
		"cross-task launch creates a nonzero return token");
	check(desktop_task_consume_return(manager,target.task,target.activity,
		target.return_token)==0,
		"return token is consumed once by its owning activity");
	errno=0;
	check(desktop_task_consume_return(manager,target.task,target.activity,
		target.return_token)<0&&errno==EPERM,
		"a consumed return token cannot be replayed");
	errno=0;
	check(desktop_task_consume_return(manager,target.task,target.activity,1)<0&&
		errno==EPERM,
		"a forged return token is rejected");
}

static void test_negative(void){
	desktop_task_manager manager={0};
	struct desktop_task_start_request request={.component="x"};
	struct desktop_task_start_result result={0};
	struct desktop_task_summary summary={0};
	errno=0;
	check(desktop_task_manager_init(NULL,0,0)<0&&errno==EINVAL,
		"manager initialization rejects a null pointer");
	check(desktop_task_manager_init(&manager,1,1)==0,
		"small manager fixture initializes");
	request.new_instance=true;
	request.supports_multiple=false;
	errno=0;
	check(desktop_task_start(&manager,&request,&result)<0&&errno==EPERM,
		"new-instance launch requires the manifest multiple-instance capability");
	request.new_instance=false;
	request.component="";
	errno=0;
	check(desktop_task_start(&manager,&request,&result)<0&&errno==EINVAL,
		"empty activity components are rejected");
	request.component="x";
	check(desktop_task_start(&manager,&request,&result)==0,
		"negative fixture root launch succeeds");
	request.component="y";
	errno=0;
	check(desktop_task_start(&manager,&request,&result)<0&&errno==ENOSPC,
		"activity capacity is bounded");
	errno=0;
	check(desktop_task_summary(&manager,99,&summary)<0&&errno==ENOENT,
		"unknown task queries fail instead of inventing a stack");
	desktop_task_manager_destroy(&manager);
}

int main(void){
	desktop_task_manager manager={0};
	if(desktop_task_manager_init(&manager,8,8)<0){
		perror("desktop task manager");
		return 1;
	}
	test_launch_modes(&manager);
	test_back_precedence(&manager);
	test_activity_pop(&manager);
	test_return_token(&manager);
	desktop_task_manager_destroy(&manager);
	test_negative();
	if(failures){
		printf("ff-task-back: %u failures\n",failures);
		return 1;
	}
	puts("ff-task-back: all checks passed");
	return 0;
}
