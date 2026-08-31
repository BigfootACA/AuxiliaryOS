/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../desktop-shell-private.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>

struct accessibility_mock{
	unsigned launches;
	unsigned task_activations;
	unsigned closes;
	uint32_t next_owner;
};

static gui_desktop_shell test_shell;
static desktop_shell_accessibility test_accessibility;
static struct accessibility_mock test_mock;
static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int mock_launch(
	void*opaque,const gui_desktop_shell_app*app,uint32_t*task_id
){
	struct accessibility_mock*mock=opaque;
	(void)app;
	mock->launches++;
	*task_id=mock->next_owner++;
	return 0;
}

static int mock_activate_task(
	void*opaque,const gui_desktop_shell_task*task
){
	struct accessibility_mock*mock=opaque;
	(void)task;
	mock->task_activations++;
	return 0;
}

static int mock_close_task(
	void*opaque,const gui_desktop_shell_task*task
){
	struct accessibility_mock*mock=opaque;
	(void)task;
	mock->closes++;
	return 0;
}

static int mock_desktop(void*opaque,uint32_t desktop){
	(void)opaque;
	(void)desktop;
	return 0;
}

static const gui_desktop_shell_backend test_backend={
	.launch=mock_launch,
	.activate_task=mock_activate_task,
	.close_task=mock_close_task,
	.activate_desktop=mock_desktop,
};

static struct window_event action_event(
	uint64_t id,enum window_accessibility_action action
){
	return (struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={.node_id=id,.action=action},
	};
}

static void reset_shell(
	uint32_t width,uint32_t height,gui_desktop_shell_mode mode
){
	gui_desktop_shell_destroy(&test_shell);
	desktop_shell_accessibility_destroy(&test_accessibility);
	memset(&test_mock,0,sizeof(test_mock));
	test_mock.next_owner=100;
	gui_desktop_shell_init(&test_shell);
	desktop_shell_accessibility_init(&test_accessibility);
	gui_desktop_shell_set_backend(&test_shell,&test_backend,&test_mock);
	check(gui_desktop_shell_configure(&test_shell,width,height,mode)==0,
		"shell configures for accessibility");
}

static void test_desktop_tree(void){
	const gui_accessibility_node*node;
	struct window_event event;
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	check(gui_desktop_shell_add_app(
		&test_shell,1,"Terminal","/bin/terminal"
	)==0,"desktop app fixture installs");
	check(desktop_shell_accessibility_build(
		&test_accessibility,&test_shell
	)==0,"desktop accessibility tree builds");
	check(test_accessibility.tree.count>=10&&
		gui_accessibility_find(&test_accessibility.tree,
			DESKTOP_SHELL_ACCESSIBILITY_ROOT_ID)!=NULL&&
		gui_accessibility_find(&test_accessibility.tree,
			DESKTOP_SHELL_ACCESSIBILITY_TASKS_ID)!=NULL,
		"desktop tree contains application and task hierarchy");
	node=gui_accessibility_find(&test_accessibility.tree,
		DESKTOP_SHELL_ACCESSIBILITY_APP_BASE);
	check(node&&!(node->state&GUI_ACCESSIBILITY_STATE_HIDDEN)&&
		node->parent_id==DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_APPS_ID&&
		node->frame.width==test_shell.layout.desktop_apps[0].width,
		"desktop application icons are exposed with their workspace frames");
	node=gui_accessibility_find(&test_accessibility.tree,
		DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_APPS_ID);
	check(node&&!(node->state&GUI_ACCESSIBILITY_STATE_HIDDEN),
		"desktop application list is visible while the launcher is closed");
	event=action_event(DESKTOP_SHELL_ACCESSIBILITY_LAUNCHER_ID,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE);
	check(desktop_shell_accessibility_handle_event(
		&test_accessibility,&test_shell,&event
	)==1&&test_shell.launcher_open,"launcher activation routes through the shell");
	check(desktop_shell_accessibility_build(
		&test_accessibility,&test_shell
	)==0,"desktop tree rebuilds after launcher activation");
	node=gui_accessibility_find(&test_accessibility.tree,
		DESKTOP_SHELL_ACCESSIBILITY_APP_BASE);
	check(node&&!(node->state&GUI_ACCESSIBILITY_STATE_HIDDEN)&&
		node->parent_id==DESKTOP_SHELL_ACCESSIBILITY_APPS_ID&&
		node->actions&GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
		"open desktop launcher exposes application activation");
	node=gui_accessibility_find(&test_accessibility.tree,
		DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_APPS_ID);
	check(node&&node->state&GUI_ACCESSIBILITY_STATE_HIDDEN,
		"desktop application list is hidden beneath the open launcher");
	node=gui_accessibility_find(&test_accessibility.tree,
		DESKTOP_SHELL_ACCESSIBILITY_QUERY_ID);
	check(node&&!(node->state&GUI_ACCESSIBILITY_STATE_READ_ONLY)&&
		!(node->state&GUI_ACCESSIBILITY_STATE_HIDDEN)&&
		node->actions&GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS),
		"open launcher exposes an editable, focusable application search field");
	event=action_event(DESKTOP_SHELL_ACCESSIBILITY_APP_BASE,
		WINDOW_ACCESSIBILITY_ACTION_FOCUS);
	check(desktop_shell_accessibility_handle_event(
		&test_accessibility,&test_shell,&event
	)==1&&test_accessibility.focused_id==
		DESKTOP_SHELL_ACCESSIBILITY_APP_BASE,"application focus is retained");
	event=action_event(DESKTOP_SHELL_ACCESSIBILITY_APP_BASE,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE);
	check(desktop_shell_accessibility_handle_event(
		&test_accessibility,&test_shell,&event
	)==1&&test_mock.launches==1&&test_shell.task_count==1,
		"application activation launches through the backend");
}

static void test_tasks_and_mobile(void){
	const gui_accessibility_node*node;
	struct window_event event;
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	check(gui_desktop_shell_add_task(
		&test_shell,77,0,"Terminal"
	)==0,"task fixture installs");
	check(desktop_shell_accessibility_build(
		&test_accessibility,&test_shell
	)==0,"task tree builds");
	node=gui_accessibility_find(&test_accessibility.tree,
		DESKTOP_SHELL_ACCESSIBILITY_TASK_BASE);
	check(node&&!(node->state&GUI_ACCESSIBILITY_STATE_HIDDEN),
		"visible task is exposed as a list item");
	event=action_event(DESKTOP_SHELL_ACCESSIBILITY_TASK_CLOSE_BASE,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE);
	check(desktop_shell_accessibility_handle_event(
		&test_accessibility,&test_shell,&event
	)==1&&test_mock.closes==1&&test_shell.tasks[0].close_requested,
		"task close activation reaches the backend");
	reset_shell(320,480,GUI_DESKTOP_SHELL_MODE_MOBILE);
	check(gui_desktop_shell_add_app(
		&test_shell,1,"Terminal","/bin/terminal"
	)==0,"mobile app fixture installs");
	check(desktop_shell_accessibility_build(
		&test_accessibility,&test_shell
	)==0,"mobile accessibility tree builds");
	node=gui_accessibility_find(&test_accessibility.tree,
		DESKTOP_SHELL_ACCESSIBILITY_NAV_BASE+2);
	check(node&&!(node->state&GUI_ACCESSIBILITY_STATE_HIDDEN),
		"mobile task navigation is exposed");
	event=action_event(DESKTOP_SHELL_ACCESSIBILITY_NAV_BASE+2,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE);
	check(desktop_shell_accessibility_handle_event(
		&test_accessibility,&test_shell,&event
	)==1&&test_shell.mobile_view==GUI_DESKTOP_SHELL_MOBILE_TASKS,
		"mobile task navigation activates the matching view");
}

static void test_large_task_page(void){
	const gui_accessibility_node*task;
	const gui_accessibility_node*close;
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	for(size_t index=0;index<1024;index++)
		check(gui_desktop_shell_add_task(
			&test_shell,(uint32_t)(index+1),0,"Window"
		)==0,"large task fixture grows beyond the legacy accessibility range");
	check(gui_desktop_shell_set_active_task(&test_shell,1024)==0&&
		desktop_shell_accessibility_build(&test_accessibility,&test_shell)==0,
		"accessibility follows a task beyond the legacy 900-task limit");
	check(test_accessibility.tree.count<=WINDOW_ACCESSIBILITY_NODE_MAX,
		"paged accessibility remains within the window ABI node limit");
	task=gui_accessibility_find(&test_accessibility.tree,
		DESKTOP_SHELL_ACCESSIBILITY_TASK_BASE+1023);
	close=gui_accessibility_find(&test_accessibility.tree,
		DESKTOP_SHELL_ACCESSIBILITY_TASK_CLOSE_BASE+1023);
	check(task&&close&&task->parent_id==DESKTOP_SHELL_ACCESSIBILITY_TASKS_ID&&
		close->parent_id==task->id,
		"paged task and close controls retain distinct stable IDs");
}

static void test_large_desktop_registry(void){
	uint32_t desktops[64];
	const gui_accessibility_node*node;
	struct window_event event;
	size_t page;
	for(size_t index=0;index<ARRAY_SIZE(desktops);index++)desktops[index]=(uint32_t)index;
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	check(gui_desktop_shell_set_desktops(
		&test_shell,desktops,ARRAY_SIZE(desktops),desktops[63]
	)==0&&desktop_shell_accessibility_build(&test_accessibility,&test_shell)==0,
		"accessibility grows with a desktop registry beyond the former fixed limit");
	node=gui_accessibility_find(
		&test_accessibility.tree,DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_BASE+63U
	);
	check(node&&node->name&&!strcmp(node->name,"Desktop 64")&&
		!(node->state&GUI_ACCESSIBILITY_STATE_HIDDEN)&&
		test_accessibility.desktop_name_capacity>=ARRAY_SIZE(desktops),
		"dynamic desktop accessibility names retain stable non-overlapping nodes");
	node=gui_accessibility_find(
		&test_accessibility.tree,DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_PREVIOUS_ID
	);
	check(node&&!(node->state&GUI_ACCESSIBILITY_STATE_HIDDEN),
		"desktop accessibility exposes the visible previous-page control");
	event=action_event(
		DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_PREVIOUS_ID,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE
	);
	page=test_shell.desktop_page;
	check(desktop_shell_accessibility_handle_event(
		&test_accessibility,&test_shell,&event
	)==1&&test_shell.desktop_page+1U==page,
		"desktop accessibility actions browse the complete desktop registry");
}

static void test_large_launcher_page(void){
	const gui_accessibility_node*first_node;
	const gui_accessibility_node*next_node;
	const gui_accessibility_node*page_node;
	const gui_accessibility_node*off_page_node;
	struct window_event event;
	char name[48],command[64];
	size_t page_size;
	bool added=true;
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	for(size_t index=0;index<64;index++){
		(void)snprintf(name,sizeof(name),"Application %zu",index);
		(void)snprintf(command,sizeof(command),"/bin/application-%zu",index);
		if(gui_desktop_shell_add_app(
			&test_shell,2000U+(uint32_t)index,name,command
		)<0){added=false;break;}
	}
	check(added,"accessibility launcher fixture installs every application");
	if(!added)return;
	check(gui_desktop_shell_activate(
		&test_shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_LAUNCHER,0}
	)==0&&desktop_shell_accessibility_build(&test_accessibility,&test_shell)==0,
		"large launcher accessibility page builds");
	page_size=test_shell.launcher_page_size;
	first_node=gui_accessibility_find(
		&test_accessibility.tree,DESKTOP_SHELL_ACCESSIBILITY_APP_BASE
	);
	next_node=gui_accessibility_find(
		&test_accessibility.tree,DESKTOP_SHELL_ACCESSIBILITY_LAUNCHER_NEXT_ID
	);
	page_node=gui_accessibility_find(
		&test_accessibility.tree,DESKTOP_SHELL_ACCESSIBILITY_LAUNCHER_PAGE_ID
	);
	off_page_node=gui_accessibility_find(
		&test_accessibility.tree,DESKTOP_SHELL_ACCESSIBILITY_APP_BASE+page_size
	);
	check(page_size&&first_node&&!(first_node->state&GUI_ACCESSIBILITY_STATE_HIDDEN)&&
		off_page_node&&(off_page_node->state&GUI_ACCESSIBILITY_STATE_HIDDEN),
		"accessibility exposes only applications represented on the current launcher page");
	check(next_node&&!(next_node->state&GUI_ACCESSIBILITY_STATE_HIDDEN)&&
		!(next_node->state&GUI_ACCESSIBILITY_STATE_DISABLED)&&page_node&&
		page_node->value&&!strcmp(page_node->value,test_accessibility.launcher_page),
		"launcher page controls and indicator are represented by stable accessibility nodes");
	event=action_event(
		DESKTOP_SHELL_ACCESSIBILITY_LAUNCHER_NEXT_ID,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE
	);
	check(desktop_shell_accessibility_handle_event(
		&test_accessibility,&test_shell,&event
	)==1&&test_shell.launcher_page==1&&test_shell.launcher_selection==page_size&&
		desktop_shell_accessibility_build(&test_accessibility,&test_shell)==0,
		"accessibility activation advances the generic launcher page");
	first_node=gui_accessibility_find(
		&test_accessibility.tree,DESKTOP_SHELL_ACCESSIBILITY_APP_BASE
	);
	next_node=gui_accessibility_find(
		&test_accessibility.tree,DESKTOP_SHELL_ACCESSIBILITY_APP_BASE+page_size
	);
	check(first_node&&first_node->state&GUI_ACCESSIBILITY_STATE_HIDDEN&&next_node&&
		!(next_node->state&GUI_ACCESSIBILITY_STATE_HIDDEN),
		"accessibility visibility follows the launcher after page navigation");
}

int main(void){
	test_desktop_tree();
	test_tasks_and_mobile();
	test_large_task_page();
	test_large_desktop_registry();
	test_large_launcher_page();
	desktop_shell_accessibility_destroy(&test_accessibility);
	gui_desktop_shell_destroy(&test_shell);
	if(failures){
		printf("desktop-shell accessibility selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("desktop-shell accessibility selftest: all checks passed");
	return 0;
}
