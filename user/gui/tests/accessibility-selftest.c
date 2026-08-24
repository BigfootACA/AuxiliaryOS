/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/accessibility.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

#define ACCESSIBILITY_TEST_NODES 16U

typedef struct action_result action_result;

struct action_result{
	unsigned calls;
	uint64_t id;
	gui_accessibility_action action;
	int64_t value;
};

static gui_accessibility_node nodes[ACCESSIBILITY_TEST_NODES];
static gui_accessibility_tree tree;
static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static gui_accessibility_node make_node(
	uint64_t id,uint64_t parent,gui_accessibility_role role,
	uint32_t state,uint32_t actions,gui_rect frame,const char*name
){
	return (gui_accessibility_node){
		.id=id,
		.parent_id=parent,
		.role=role,
		.state=state,
		.actions=actions,
		.frame=frame,
		.name=name,
		.name_length=name?strlen(name):0,
	};
}

static void reset_tree(void){
	check(gui_accessibility_tree_init(
		&tree,nodes,ACCESSIBILITY_TEST_NODES
	)==0,"accessibility tree accepts caller-owned storage");
}

static void test_structure_and_hit_testing(void){
	const gui_accessibility_node*found=NULL;
	gui_accessibility_node node;
	reset_tree();
	node=make_node(1,0,GUI_ACCESSIBILITY_ROLE_WINDOW,0,0,(gui_rect){0,0,320,200},"Window");
	check(gui_accessibility_upsert(&tree,&node)==0,"tree adds a root window");
	node=make_node(2,1,GUI_ACCESSIBILITY_ROLE_GROUP,0,0,(gui_rect){10,10,200,100},"Panel");
	check(gui_accessibility_upsert(&tree,&node)==0,"tree adds a child group");
	node=make_node(3,2,GUI_ACCESSIBILITY_ROLE_BUTTON,0,
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
		(gui_rect){20,20,80,30},"Open");
	check(gui_accessibility_upsert(&tree,&node)==0&&tree.count==3&&
		gui_accessibility_child_count(&tree,1)==1&&
		gui_accessibility_child_at(&tree,2,0,&found)==0&&found->id==3,
		"tree preserves parent and child ordering");
	check(gui_accessibility_hit_test(&tree,(gui_point){25,25},&found)==1&&found->id==3,
		"hit testing chooses the deepest semantic node");
	check(gui_accessibility_hit_test(&tree,(gui_point){319,199},&found)==1&&found->id==1,
		"hit testing falls back to the containing root");
	node=make_node(4,99,GUI_ACCESSIBILITY_ROLE_LABEL,0,0,(gui_rect){0},"Missing");
	errno=0;
	check(gui_accessibility_upsert(&tree,&node)<0&&errno==ENOENT,
		"tree rejects a missing parent");
	node=*gui_accessibility_find(&tree,1),node.parent_id=3;
	errno=0;
	check(gui_accessibility_upsert(&tree,&node)<0&&errno==ELOOP,
		"tree rejects a parent cycle atomically");
}

static void test_focus_and_actions(void){
	uint64_t focused=0;
	gui_accessibility_node node;
	reset_tree();
	node=make_node(1,0,GUI_ACCESSIBILITY_ROLE_WINDOW,0,0,(gui_rect){0,0,200,100},"Window");
	(void)gui_accessibility_upsert(&tree,&node);
	node=make_node(2,1,GUI_ACCESSIBILITY_ROLE_BUTTON,0,
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
		(gui_rect){0,0,40,20},"Run");
	(void)gui_accessibility_upsert(&tree,&node);
	node=make_node(3,1,GUI_ACCESSIBILITY_ROLE_CHECKBOX,GUI_ACCESSIBILITY_STATE_DISABLED,
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_TOGGLE),
		(gui_rect){0,25,40,20},"Disabled");
	(void)gui_accessibility_upsert(&tree,&node);
	node=make_node(4,1,GUI_ACCESSIBILITY_ROLE_SLIDER,0,
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_INCREMENT)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_DECREMENT)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_SET_VALUE),
		(gui_rect){0,50,100,20},"Volume");
	node.numeric=true,node.value_minimum=0,node.value_maximum=10;
	node.value_now=5,node.value_step=2;
	(void)gui_accessibility_upsert(&tree,&node);
	check(gui_accessibility_move_focus(&tree,1,false,&focused)==1&&focused==2&&
		(gui_accessibility_find(&tree,2)->state&GUI_ACCESSIBILITY_STATE_FOCUSED),
		"forward traversal focuses the first actionable node");
	check(gui_accessibility_move_focus(&tree,1,true,&focused)==1&&focused==4,
		"focus traversal skips disabled nodes");
	check(gui_accessibility_move_focus(&tree,-1,true,&focused)==1&&focused==2,
		"reverse traversal wraps in semantic order");
	check(gui_accessibility_perform(
		&tree,4,GUI_ACCESSIBILITY_ACTION_INCREMENT,0,NULL,NULL
	)==1&&gui_accessibility_find(&tree,4)->value_now==7,
		"increment action advances by the declared step");
	check(gui_accessibility_perform(
		&tree,4,GUI_ACCESSIBILITY_ACTION_SET_VALUE,99,NULL,NULL
	)==1&&gui_accessibility_find(&tree,4)->value_now==10,
		"set-value action clamps to the semantic range");
	errno=0;
	check(gui_accessibility_perform(
		&tree,3,GUI_ACCESSIBILITY_ACTION_TOGGLE,0,NULL,NULL
	)<0&&errno==EACCES,"disabled nodes reject actions");
}

static int record_action(
	void*opaque,const gui_accessibility_node*node,
	gui_accessibility_action action,int64_t value
){
	action_result*result=opaque;
	result->calls++,result->id=node->id,result->action=action,result->value=value;
	return 0;
}

static void test_toggle_callback_and_removal(void){
	action_result result={0};
	gui_accessibility_node node;
	reset_tree();
	node=make_node(1,0,GUI_ACCESSIBILITY_ROLE_WINDOW,0,0,(gui_rect){0,0,100,100},"Window");
	(void)gui_accessibility_upsert(&tree,&node);
	node=make_node(2,1,GUI_ACCESSIBILITY_ROLE_GROUP,0,0,(gui_rect){0,0,100,100},"Group");
	(void)gui_accessibility_upsert(&tree,&node);
	node=make_node(8,1,GUI_ACCESSIBILITY_ROLE_LABEL,GUI_ACCESSIBILITY_STATE_HIDDEN,0,
		(gui_rect){0,0,10,10},"Hidden sibling");
	(void)gui_accessibility_upsert(&tree,&node);
	node=make_node(3,2,GUI_ACCESSIBILITY_ROLE_CHECKBOX,0,
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_TOGGLE),
		(gui_rect){5,5,20,20},"Check");
	(void)gui_accessibility_upsert(&tree,&node);
	node=make_node(4,3,GUI_ACCESSIBILITY_ROLE_LABEL,0,0,(gui_rect){5,5,10,10},"Nested");
	(void)gui_accessibility_upsert(&tree,&node);
	check(gui_accessibility_perform(
		&tree,3,GUI_ACCESSIBILITY_ACTION_TOGGLE,0,record_action,&result
	)==1&&result.calls==1&&result.id==3&&
		(gui_accessibility_find(&tree,3)->state&GUI_ACCESSIBILITY_STATE_CHECKED),
		"toggle action invokes the backend and updates semantic state");
	check(gui_accessibility_perform(
		&tree,3,GUI_ACCESSIBILITY_ACTION_FOCUS,0,NULL,NULL
	)==1&&tree.focused_id==3,"focus action updates the tree invariant");
	check(gui_accessibility_remove(&tree,2)==3&&tree.count==2&&
		!gui_accessibility_find(&tree,3)&&gui_accessibility_find(&tree,8)&&
		tree.focused_id==0,
		"subtree removal drops interleaved descendants without deleting a hidden sibling");
}

static void test_control_adapter(void){
	gui_control control;
	gui_accessibility_node node;
	gui_control_init(&control,GUI_CONTROL_CHECKBOX,"Wi-Fi");
	control.frame=(gui_rect){4,5,80,28};
	control.state=GUI_CONTROL_FOCUSED|GUI_CONTROL_CHECKED;
	check(gui_accessibility_from_control(&control,9,1,&node)==0&&
		node.role==GUI_ACCESSIBILITY_ROLE_CHECKBOX&&node.id==9&&node.parent_id==1&&
		node.name_length==5&&(node.state&GUI_ACCESSIBILITY_STATE_FOCUSED)&&
		(node.state&GUI_ACCESSIBILITY_STATE_CHECKED)&&
		(node.actions&GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_TOGGLE)),
		"control adapter exposes checkbox role state and actions");
	gui_control_init(&control,GUI_CONTROL_SLIDER,"Brightness");
	control.minimum=10,control.maximum=90,control.value=55;
	check(gui_accessibility_from_control(&control,10,1,&node)==0&&node.numeric&&
		node.value_minimum==10&&node.value_maximum==90&&node.value_now==55,
		"control adapter exposes bounded slider values");
	gui_control_init(&control,GUI_CONTROL_LABEL,"Status");
	control.state=GUI_CONTROL_FOCUSED;
	check(gui_accessibility_from_control(&control,11,1,&node)==0&&
		!(node.state&GUI_ACCESSIBILITY_STATE_FOCUSED),
		"control adapter drops transient focus from a non-focusable label");
}

int main(void){
	test_structure_and_hit_testing();
	test_focus_and_actions();
	test_toggle_callback_and_removal();
	test_control_adapter();
	if(failures){
		printf("GUI accessibility selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("GUI accessibility selftest: all checks passed");
	return 0;
}
