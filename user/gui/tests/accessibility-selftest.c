/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/accessibility.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

#define ACCESSIBILITY_TEST_NODES 32U
#define FOCUS_ACTIONS \
	(GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)| \
	 GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE))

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

static void add_button(uint64_t id,uint64_t parent,int32_t x,int32_t y,const char*name){
	gui_accessibility_node node=make_node(
		id,parent,GUI_ACCESSIBILITY_ROLE_BUTTON,0,FOCUS_ACTIONS,
		(gui_rect){x,y,100,40},name
	);
	(void)gui_accessibility_upsert(&tree,&node);
}

static void test_directional_navigation(void){
	uint64_t focused=0;
	gui_accessibility_node node;
	reset_tree();
	node=make_node(1,0,GUI_ACCESSIBILITY_ROLE_WINDOW,0,0,(gui_rect){0,0,320,240},"Window");
	(void)gui_accessibility_upsert(&tree,&node);
	add_button(2,1,20,20,"One");
	add_button(3,1,180,20,"Two");
	add_button(4,1,20,90,"Three");
	add_button(5,1,180,90,"Four");
	(void)gui_accessibility_perform(&tree,2,GUI_ACCESSIBILITY_ACTION_FOCUS,0,NULL,NULL);
	check(gui_accessibility_move_focus_directional(
		&tree,GUI_ACCESSIBILITY_DIRECTION_RIGHT,false,&focused
	)==1&&focused==3,"right chooses the aligned control on the right");
	check(gui_accessibility_move_focus_directional(
		&tree,GUI_ACCESSIBILITY_DIRECTION_DOWN,false,&focused
	)==1&&focused==5,"down chooses the aligned control below");
	check(gui_accessibility_move_focus_directional(
		&tree,GUI_ACCESSIBILITY_DIRECTION_LEFT,false,&focused
	)==1&&focused==4,"left chooses the aligned control on the left");
	check(gui_accessibility_move_focus_directional(
		&tree,GUI_ACCESSIBILITY_DIRECTION_UP,false,&focused
	)==1&&focused==2,"up returns to the control above");

	node=*gui_accessibility_find(&tree,2);
	node.directional[GUI_ACCESSIBILITY_DIRECTION_RIGHT]=5;
	(void)gui_accessibility_upsert(&tree,&node);
	(void)gui_accessibility_perform(&tree,2,GUI_ACCESSIBILITY_ACTION_FOCUS,0,NULL,NULL);
	check(gui_accessibility_move_focus_directional(
		&tree,GUI_ACCESSIBILITY_DIRECTION_RIGHT,false,&focused
	)==1&&focused==5,"an explicit neighbor overrides geometry");
	node=*gui_accessibility_find(&tree,2);
	node.directional[GUI_ACCESSIBILITY_DIRECTION_RIGHT]=999;
	(void)gui_accessibility_upsert(&tree,&node);
	(void)gui_accessibility_perform(&tree,2,GUI_ACCESSIBILITY_ACTION_FOCUS,0,NULL,NULL);
	check(gui_accessibility_move_focus_directional(
		&tree,GUI_ACCESSIBILITY_DIRECTION_RIGHT,false,&focused
	)==1&&focused==3,"a stale explicit neighbor falls back to geometry");
}

static void test_rtl_and_disabled_links(void){
	uint64_t focused=0;
	gui_accessibility_node node;
	reset_tree();
	node=make_node(1,0,GUI_ACCESSIBILITY_ROLE_WINDOW,0,0,(gui_rect){0,0,240,120},"Window");
	(void)gui_accessibility_upsert(&tree,&node);
	add_button(2,1,0,20,"Left");
	add_button(3,1,70,20,"Center");
	add_button(4,1,140,20,"Right");
	(void)gui_accessibility_perform(&tree,3,GUI_ACCESSIBILITY_ACTION_FOCUS,0,NULL,NULL);
	check(gui_accessibility_move_focus_directional(
		&tree,GUI_ACCESSIBILITY_DIRECTION_RIGHT,false,&focused
	)==1&&focused==4,"left-to-right fallback follows the visual direction");
	tree.rtl=true;
	(void)gui_accessibility_perform(&tree,3,GUI_ACCESSIBILITY_ACTION_FOCUS,0,NULL,NULL);
	check(gui_accessibility_move_focus_directional(
		&tree,GUI_ACCESSIBILITY_DIRECTION_RIGHT,false,&focused
	)==1&&focused==2,"right-to-left reverses the horizontal fallback");
	tree.rtl=false;

	node=*gui_accessibility_find(&tree,3);
	node.next_id=2;
	(void)gui_accessibility_upsert(&tree,&node);
	(void)gui_accessibility_perform(&tree,3,GUI_ACCESSIBILITY_ACTION_FOCUS,0,NULL,NULL);
	node=*gui_accessibility_find(&tree,2);
	node.state|=GUI_ACCESSIBILITY_STATE_DISABLED;
	(void)gui_accessibility_upsert(&tree,&node);
	check(gui_accessibility_move_focus(&tree,1,false,&focused)==1&&focused==4,
		"sequential navigation skips a disabled explicit target");
}

static void test_modal_and_list_scopes(void){
	uint64_t focused=0;
	gui_accessibility_node node;
	reset_tree();
	node=make_node(1,0,GUI_ACCESSIBILITY_ROLE_WINDOW,0,0,(gui_rect){0,0,320,240},"Window");
	(void)gui_accessibility_upsert(&tree,&node);
	add_button(2,1,0,0,"Outside");
	node=make_node(3,1,GUI_ACCESSIBILITY_ROLE_DIALOG,0,0,(gui_rect){0,100,200,120},"Dialog");
	(void)gui_accessibility_upsert(&tree,&node);
	add_button(4,3,10,110,"Inside one");
	add_button(5,3,60,110,"Inside two");
	(void)gui_accessibility_perform(&tree,2,GUI_ACCESSIBILITY_ACTION_FOCUS,0,NULL,NULL);
	check(gui_accessibility_move_focus_directional(
		&tree,GUI_ACCESSIBILITY_DIRECTION_DOWN,false,&focused
	)==1&&focused==4,"a visible dialog scopes focus away from outside controls");
	check(gui_accessibility_move_focus_directional(
		&tree,GUI_ACCESSIBILITY_DIRECTION_RIGHT,false,&focused
	)==1&&focused==5,"focus remains inside the dialog scope");

	reset_tree();
	node=make_node(1,0,GUI_ACCESSIBILITY_ROLE_WINDOW,0,0,(gui_rect){0,0,320,240},"Window");
	(void)gui_accessibility_upsert(&tree,&node);
	node=make_node(2,1,GUI_ACCESSIBILITY_ROLE_LIST,0,0,(gui_rect){0,0,100,200},"List");
	(void)gui_accessibility_upsert(&tree,&node);
	add_button(3,2,10,0,"Row one");
	add_button(4,2,10,40,"Row two");
	add_button(5,2,10,80,"Row three");
	add_button(6,1,200,0,"Outside");
	(void)gui_accessibility_perform(&tree,3,GUI_ACCESSIBILITY_ACTION_FOCUS,0,NULL,NULL);
	check(gui_accessibility_move_focus_directional(
		&tree,GUI_ACCESSIBILITY_DIRECTION_DOWN,false,&focused
	)==1&&focused==4,"vertical focus walks list items");
	(void)gui_accessibility_move_focus_directional(
		&tree,GUI_ACCESSIBILITY_DIRECTION_DOWN,true,&focused
	);
	(void)gui_accessibility_perform(&tree,5,GUI_ACCESSIBILITY_ACTION_FOCUS,0,NULL,NULL);
	check(gui_accessibility_move_focus_directional(
		&tree,GUI_ACCESSIBILITY_DIRECTION_DOWN,false,&focused
	)==0&&focused==5,"vertical focus stops at the list edge without wrapping");
	check(gui_accessibility_move_focus_directional(
		&tree,GUI_ACCESSIBILITY_DIRECTION_RIGHT,false,&focused
	)==1&&focused==6,"horizontal focus can leave a vertical list");
	(void)gui_accessibility_perform(&tree,5,GUI_ACCESSIBILITY_ACTION_FOCUS,0,NULL,NULL);
	check(gui_accessibility_move_focus_directional(
		&tree,GUI_ACCESSIBILITY_DIRECTION_DOWN,true,&focused
	)==1&&focused==3,"wrapping vertical focus stays in the list scope");
}

static void test_focus_restore(void){
	uint64_t focused=0;
	gui_accessibility_node node;
	reset_tree();
	node=make_node(1,0,GUI_ACCESSIBILITY_ROLE_WINDOW,0,0,(gui_rect){0,0,200,100},"Window");
	(void)gui_accessibility_upsert(&tree,&node);
	add_button(2,1,0,0,"First");
	add_button(3,1,0,50,"Second");
	(void)gui_accessibility_perform(&tree,2,GUI_ACCESSIBILITY_ACTION_FOCUS,0,NULL,NULL);
	check(gui_accessibility_focus_save(&tree)==1,"focus save records the active control");
	(void)gui_accessibility_perform(&tree,3,GUI_ACCESSIBILITY_ACTION_FOCUS,0,NULL,NULL);
	check(gui_accessibility_focus_restore(&tree,&focused)==1&&focused==2&&
		tree.focused_id==2,"focus restore returns to the saved control");
	(void)gui_accessibility_remove(&tree,2);
	check(gui_accessibility_focus_restore(&tree,&focused)==0,
		"focus restore ignores a control that no longer exists");
}

int main(void){
	test_structure_and_hit_testing();
	test_focus_and_actions();
	test_toggle_callback_and_removal();
	test_directional_navigation();
	test_rtl_and_disabled_links();
	test_modal_and_list_scopes();
	test_focus_restore();
	if(failures){
		printf("GUI accessibility selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("GUI accessibility selftest: all checks passed");
	return 0;
}
