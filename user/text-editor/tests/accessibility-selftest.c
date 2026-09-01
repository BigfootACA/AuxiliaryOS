/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../text-editor-private.h"
#include<gui/accessibility.h>
#include<limits.h>
#include<string.h>

static text_editor_test_backend accessibility_backend;
static gui_text_editor accessibility_editor;

static void accessibility_setup(void){
	text_editor_test_backend_reset(&accessibility_backend);
	text_editor_test_check(gui_text_editor_init(
		&accessibility_editor,&text_editor_test_backend_ops,
		&accessibility_backend
	)==0&&gui_text_editor_insert(
		&accessibility_editor,"hello\nworld",11
	)>0,"accessibility fixture initializes a multiline document");
}

static struct window_event accessibility_event(
	uint64_t node_id,uint32_t action
){
	return (struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={
			.node_id=node_id,
			.action=action,
		},
	};
}

static void test_accessibility_tree(void){
	text_editor_accessibility accessibility;
	const gui_accessibility_node*document;
	const gui_accessibility_node*path;
	text_editor_test_check(text_editor_accessibility_init(&accessibility)==0&&
		text_editor_accessibility_build(
			&accessibility,&accessibility_editor,640,400
		)==0&&accessibility.tree.count==14,
		"accessibility publishes the document, toolbar, and status hierarchy");
	document=gui_accessibility_find(
		&accessibility.tree,TEXT_EDITOR_ACCESSIBILITY_DOCUMENT_ID
	);
	path=gui_accessibility_find(
		&accessibility.tree,TEXT_EDITOR_ACCESSIBILITY_PATH_ID
	);
	text_editor_test_check(document&&
		document->role==GUI_ACCESSIBILITY_ROLE_TEXT_FIELD&&document->value&&
		!strcmp(document->value,"hello\nworld")&&path&&path->value&&
		!strcmp(path->value,"Untitled"),
		"document text and the current pathname are exposed to assistive clients");
	text_editor_accessibility_destroy(&accessibility);
}

static void test_accessibility_actions(void){
	text_editor_accessibility accessibility;
	const gui_accessibility_node*cancel,*primary,*menu,*item;
	struct window_event event;
	size_t select_all=SIZE_MAX;
	text_editor_test_check(text_editor_accessibility_init(&accessibility)==0&&
		text_editor_accessibility_build(
			&accessibility,&accessibility_editor,640,400
		)==0,"accessibility action fixture builds its semantic tree");
	event=accessibility_event(
		TEXT_EDITOR_ACCESSIBILITY_DOCUMENT_ID,
		WINDOW_ACCESSIBILITY_ACTION_FOCUS
	);
	text_editor_test_check(text_editor_accessibility_handle_event(
		&accessibility,&accessibility_editor,&event,640,400
	)>0&&accessibility.focused_id==TEXT_EDITOR_ACCESSIBILITY_DOCUMENT_ID,
		"focusing the document records the semantic focus target");
	event=accessibility_event(
		TEXT_EDITOR_ACCESSIBILITY_TOOLBAR_BASE+6,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE
	);
	text_editor_test_check(text_editor_accessibility_handle_event(
		&accessibility,&accessibility_editor,&event,640,400
	)>0&&accessibility.focused_id==TEXT_EDITOR_ACCESSIBILITY_PROMPT_ID&&
		accessibility_editor.mode==GUI_TEXT_EDITOR_MODE_FIND,
		"activating Find reuses the editor dispatch path and opens its prompt");
	text_editor_test_check(text_editor_accessibility_build(
		&accessibility,&accessibility_editor,640,400
	)==0&&accessibility.tree.count==18&&gui_accessibility_find(
		&accessibility.tree,TEXT_EDITOR_ACCESSIBILITY_PROMPT_ID
	),"modal prompt text is published while the editor is waiting for input");
	cancel=gui_accessibility_find(
		&accessibility.tree,TEXT_EDITOR_ACCESSIBILITY_DIALOG_CANCEL_ID
	);
	primary=gui_accessibility_find(
		&accessibility.tree,TEXT_EDITOR_ACCESSIBILITY_DIALOG_PRIMARY_ID
	);
	text_editor_test_check(cancel&&primary&&
		cancel->role==GUI_ACCESSIBILITY_ROLE_BUTTON&&
		primary->role==GUI_ACCESSIBILITY_ROLE_BUTTON,
		"modal prompt actions are exposed as semantic buttons");
	event=accessibility_event(
		TEXT_EDITOR_ACCESSIBILITY_PROMPT_ID,
		WINDOW_ACCESSIBILITY_ACTION_FOCUS
	);
	text_editor_test_check(text_editor_accessibility_handle_event(
		&accessibility,&accessibility_editor,&event,640,400
	)>0&&accessibility.focused_id==TEXT_EDITOR_ACCESSIBILITY_PROMPT_ID,
		"prompt focus actions move semantic focus to the active input field");
	event=accessibility_event(
		TEXT_EDITOR_ACCESSIBILITY_DIALOG_CANCEL_ID,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE
	);
	text_editor_test_check(text_editor_accessibility_handle_event(
		&accessibility,&accessibility_editor,&event,640,400
	)>0&&accessibility_editor.mode==GUI_TEXT_EDITOR_MODE_EDIT&&
		accessibility.focused_id==TEXT_EDITOR_ACCESSIBILITY_DOCUMENT_ID,
		"semantic Cancel activation returns focus to the document");
	for(size_t index=0;index<text_editor_context_menu_control_count();index++)
		if(text_editor_context_menu_control_action(index)==
			GUI_TEXT_EDITOR_ACTION_SELECT_ALL)select_all=index;
	text_editor_context_menu_open(&accessibility_editor,620,390,select_all);
	text_editor_test_check(select_all!=SIZE_MAX&&text_editor_accessibility_build(
		&accessibility,&accessibility_editor,640,400
	)==0&&accessibility.tree.count==21,
		"an open edit menu is added to the semantic tree without hiding the document");
	menu=gui_accessibility_find(
		&accessibility.tree,TEXT_EDITOR_ACCESSIBILITY_CONTEXT_MENU_ID
	);
	item=gui_accessibility_find(
		&accessibility.tree,TEXT_EDITOR_ACCESSIBILITY_CONTEXT_MENU_BASE+select_all
	);
	text_editor_test_check(menu&&item&&menu->role==GUI_ACCESSIBILITY_ROLE_MENU&&
		item->role==GUI_ACCESSIBILITY_ROLE_MENU_ITEM&&
		(item->state&GUI_ACCESSIBILITY_STATE_FOCUSED),
		"the semantic context menu exposes its focused edit action");
	event=accessibility_event(
		TEXT_EDITOR_ACCESSIBILITY_CONTEXT_MENU_BASE+select_all,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE
	);
	text_editor_test_check(text_editor_accessibility_handle_event(
		&accessibility,&accessibility_editor,&event,640,400
	)>0&&!accessibility_editor.context_menu_visible&&
		gui_text_edit_has_selection(&accessibility_editor.document)&&
		accessibility.focused_id==TEXT_EDITOR_ACCESSIBILITY_DOCUMENT_ID,
		"semantic menu activation uses the editor dispatch path and restores document focus");
	gui_text_editor_destroy(&accessibility_editor);
	text_editor_accessibility_destroy(&accessibility);
}

static void test_accessibility_replace_all(void){
	text_editor_accessibility accessibility;
	const gui_accessibility_node*replace_all;
	struct window_event event;
	text_editor_test_check(text_editor_accessibility_init(&accessibility)==0&&
		gui_text_editor_dispatch(
			&accessibility_editor,GUI_TEXT_EDITOR_ACTION_REPLACE,"l"
		)>0&&text_editor_prompt_set(&accessibility_editor,"L",1)>=0&&
		text_editor_accessibility_build(
			&accessibility,&accessibility_editor,640,400
		)==0&&accessibility.tree.count==19,
		"the replacement prompt publishes its complete semantic action set");
	replace_all=gui_accessibility_find(
		&accessibility.tree,TEXT_EDITOR_ACCESSIBILITY_DIALOG_SECONDARY_ID
	);
	text_editor_test_check(replace_all&&replace_all->role==GUI_ACCESSIBILITY_ROLE_BUTTON&&
		replace_all->name&&!strcmp(replace_all->name,"Replace all"),
		"the secondary replacement action has an explicit accessible name");
	event=accessibility_event(
		TEXT_EDITOR_ACCESSIBILITY_DIALOG_SECONDARY_ID,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE
	);
	text_editor_test_check(text_editor_accessibility_handle_event(
		&accessibility,&accessibility_editor,&event,640,400
	)>0&&accessibility_editor.mode==GUI_TEXT_EDITOR_MODE_EDIT&&
		!strcmp(accessibility_editor.document.text,"heLLo\nworLd")&&
		accessibility.focused_id==TEXT_EDITOR_ACCESSIBILITY_DOCUMENT_ID,
		"accessible replace-all activation updates every match and restores document focus");
	gui_text_editor_destroy(&accessibility_editor);
	text_editor_accessibility_destroy(&accessibility);
}

void text_editor_accessibility_selftest(void){
	accessibility_setup();
	test_accessibility_tree();
	test_accessibility_actions();
	accessibility_setup();
	test_accessibility_replace_all();
}
