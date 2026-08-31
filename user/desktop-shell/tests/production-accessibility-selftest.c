/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../production-accessibility.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>

static desktop_shell_production_accessibility test_accessibility;
static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static desktop_shell_production_accessibility_node button_node(
	uint64_t id,uint64_t parent,const char*name,
	desktop_shell_production_accessibility_command_kind command,uint64_t value
){
	return (desktop_shell_production_accessibility_node){
		.id=id,
		.parent_id=parent,
		.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
		.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
		.frame={.x=8,.y=8,.width=80,.height=32},
		.name=name,
		.command_action=GUI_ACCESSIBILITY_ACTION_ACTIVATE,
		.command={.kind=command,.value=value},
	};
}

static void test_main_surface(void){
	const gui_accessibility_tree*tree;
	const gui_accessibility_node*node;
	desktop_shell_production_accessibility_command command;
	desktop_shell_production_accessibility_node description;
	struct window_event event;
	check(desktop_shell_production_accessibility_begin(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
		800,480,"Desktop Shell","Desktop"
	)==0,"main production tree begins");
	description=button_node(
		DESKTOP_SHELL_PRODUCTION_APPS_CONTROL_ID,
		DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID,"Applications",
		DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_LAUNCHER,0
	);
	check(desktop_shell_production_accessibility_add(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
		&description
	)==0,"main production tree adds the Apps control");
	description=button_node(
		DESKTOP_SHELL_PRODUCTION_SESSION_ID,
		DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID,"Power",
		DESKTOP_SHELL_PRODUCTION_COMMAND_SHOW_SESSION_MENU,0
	);
	check(desktop_shell_production_accessibility_add(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
		&description
	)==0,"main production tree adds the session control");
	description=(desktop_shell_production_accessibility_node){
		.id=DESKTOP_SHELL_PRODUCTION_MAIN_SEARCH_ID,
		.parent_id=DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_TEXT_FIELD,
		.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS),
		.frame={.x=8,.y=48,.width=240,.height=36},
		.name="Application search",
		.value="term",
		.command_action=GUI_ACCESSIBILITY_ACTION_FOCUS,
		.command={.kind=DESKTOP_SHELL_PRODUCTION_COMMAND_FOCUS_SEARCH},
	};
	check(desktop_shell_production_accessibility_add(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
		&description
	)==0,"main production tree adds editable search semantics");
	description=button_node(
		desktop_shell_production_accessibility_app_id(63),
		DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID,"Terminal",
		DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCH_APP,63
	);
	check(desktop_shell_production_accessibility_add(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
		&description
	)==0,"application identity remains tied to the registry index");
	description=button_node(
		desktop_shell_production_accessibility_notification_action_id(55,2),
		DESKTOP_SHELL_PRODUCTION_MAIN_WINDOW_ID,"Open",
		DESKTOP_SHELL_PRODUCTION_COMMAND_ACTIVATE_NOTIFICATION_ACTION,
		((uint64_t)55<<32)|2U
	);
	check(desktop_shell_production_accessibility_add(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
		&description
	)==0,"notification action identity remains tied to its notification ID");
	tree=desktop_shell_production_accessibility_tree(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN
	);
	node=gui_accessibility_find(tree,DESKTOP_SHELL_PRODUCTION_MAIN_SEARCH_ID);
	check(tree&&tree->count==7&&node&&node->value_length==4&&
		!memcmp(node->value,"term",4),
		"production tree owns the published query text");
	check(desktop_shell_production_accessibility_perform(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
		DESKTOP_SHELL_PRODUCTION_SESSION_ID,GUI_ACCESSIBILITY_ACTION_ACTIVATE,
		0,&command
	)==1&&command.kind==DESKTOP_SHELL_PRODUCTION_COMMAND_SHOW_SESSION_MENU,
		"session control activation routes the session menu command");
	check(desktop_shell_production_accessibility_perform(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
		DESKTOP_SHELL_PRODUCTION_MAIN_SEARCH_ID,GUI_ACCESSIBILITY_ACTION_FOCUS,
		0,&command
	)==1&&command.kind==DESKTOP_SHELL_PRODUCTION_COMMAND_FOCUS_SEARCH&&
		tree->focused_id==DESKTOP_SHELL_PRODUCTION_MAIN_SEARCH_ID,
		"search focus routes a production command and updates focus state");
	check(desktop_shell_production_accessibility_perform(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
		desktop_shell_production_accessibility_app_id(63),
		GUI_ACCESSIBILITY_ACTION_ACTIVATE,0,&command
	)==1&&command.kind==DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCH_APP&&
		command.value==63,
		"application activation preserves its global registry index");
	check(desktop_shell_production_accessibility_perform(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
		desktop_shell_production_accessibility_notification_action_id(55,2),
		GUI_ACCESSIBILITY_ACTION_ACTIVATE,0,&command
	)==1&&command.kind==DESKTOP_SHELL_PRODUCTION_COMMAND_ACTIVATE_NOTIFICATION_ACTION&&
		command.value==(((uint64_t)55<<32)|2U),
		"notification action activation preserves its notification ID and index");
	test_accessibility.surfaces[
		DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN
	].snapshot_generation=9;
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={
			.snapshot_generation=9,
			.node_id=DESKTOP_SHELL_PRODUCTION_APPS_CONTROL_ID,
			.action=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,
		},
	};
	check(desktop_shell_production_accessibility_handle_event(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
		&event,&command
	)==1&&command.kind==DESKTOP_SHELL_PRODUCTION_COMMAND_TOGGLE_LAUNCHER,
		"current kernel action events route through the production tree");
	event.accessibility.snapshot_generation=8;
	errno=0;
	check(desktop_shell_production_accessibility_handle_event(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN,
		&event,&command
	)<0&&errno==EAGAIN,"stale accessibility actions are rejected");
}

static void test_launcher_surface(void){
	const gui_accessibility_tree*main_tree,*launcher_tree;
	desktop_shell_production_accessibility_node description;
	check(desktop_shell_production_accessibility_begin(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_LAUNCHER,
		360,384,"Apps Launcher","1 of 4"
	)==0,"launcher production tree begins independently");
	description=button_node(
		desktop_shell_production_accessibility_app_id(63),
		DESKTOP_SHELL_PRODUCTION_LAUNCHER_WINDOW_ID,"Terminal",
		DESKTOP_SHELL_PRODUCTION_COMMAND_LAUNCH_APP,63
	);
	check(desktop_shell_production_accessibility_add(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_LAUNCHER,
		&description
	)==0,"launcher tree accepts an application with a surface-local parent");
	main_tree=desktop_shell_production_accessibility_tree(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_MAIN
	);
	launcher_tree=desktop_shell_production_accessibility_tree(
		&test_accessibility,DESKTOP_SHELL_PRODUCTION_ACCESSIBILITY_LAUNCHER
	);
	check(main_tree&&launcher_tree&&main_tree!=launcher_tree&&launcher_tree->count==3&&
		gui_accessibility_find(
			launcher_tree,DESKTOP_SHELL_PRODUCTION_LAUNCHER_ROOT_ID
		),"desktop launcher publishes a separate window hierarchy");
}

int main(void){
	check(desktop_shell_production_accessibility_init(&test_accessibility)==0,
		"production accessibility initializes");
	test_main_surface();
	test_launcher_surface();
	desktop_shell_production_accessibility_destroy(&test_accessibility);
	if(failures){
		printf("desktop-shell production accessibility selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("desktop-shell production accessibility selftest passed");
	return 0;
}
