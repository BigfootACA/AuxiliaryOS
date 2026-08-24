/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include<errno.h>
#include<limits.h>
#include<string.h>

static text_editor_test_backend backend;
static gui_text_editor editor;

static void setup_editor(void){
	text_editor_test_backend_reset(&backend);
	text_editor_test_check(gui_text_editor_init(
		&editor,&text_editor_test_backend_ops,&backend
	)==0,"editor model initializes with an injected backend");
}

static void test_utf8_and_history(void){
	static const char text[]="a\xc3\xa9\nxyz";
	setup_editor();
	text_editor_test_check(gui_text_editor_insert(
		&editor,text,sizeof(text)-1
	)>0&&editor.document.length==7&&editor.line_count==2,
		"UTF-8 text insertion updates bytes and line metrics");
	errno=0;
	text_editor_test_check(gui_text_editor_set_cursor(&editor,2,false)<0&&
		errno==EINVAL,"cursor placement rejects a UTF-8 continuation byte");
	text_editor_test_check(gui_text_editor_set_cursor(&editor,3,false)>0&&
		gui_text_editor_delete(&editor,true)>0&&
		!memcmp(editor.document.text,"a\nxyz",5),
		"backspace removes one complete UTF-8 scalar");
	text_editor_test_check(gui_text_editor_undo(&editor)>0&&
		!memcmp(editor.document.text,text,sizeof(text)-1),
		"undo restores the removed UTF-8 scalar");
	text_editor_test_check(gui_text_editor_redo(&editor)>0&&
		!memcmp(editor.document.text,"a\nxyz",5),
		"redo reapplies the scalar deletion");
	errno=0;
	text_editor_test_check(gui_text_editor_insert(
		&editor,"\xc0\x80",2
	)<0&&errno==EILSEQ&&editor.document.length==5,
		"invalid UTF-8 insertion is rejected atomically");
	gui_text_editor_destroy(&editor);
}

static void test_clipboard_and_branching(void){
	setup_editor();
	gui_text_editor_insert(&editor,"alpha beta",10);
	gui_text_edit_set_selection(&editor.document,0,5);
	text_editor_test_check(gui_text_editor_copy(&editor)>0&&
		editor.clipboard_length==5&&!memcmp(editor.clipboard,"alpha",5)&&
		backend.clipboard_sets==1&&backend.clipboard_length==5&&
		!memcmp(backend.clipboard_data,"alpha",5),
		"copy stores the selected bytes in local and system clipboards");
	text_editor_test_check(gui_text_editor_cut(&editor)>0&&
		!strcmp(editor.document.text," beta")&&gui_text_editor_undo(&editor)>0&&
		!strcmp(editor.document.text,"alpha beta"),
		"cut participates in operation history");
	gui_text_editor_set_cursor(&editor,editor.document.length,false);
	text_editor_test_check(gui_text_editor_paste(&editor)>0&&
		!strcmp(editor.document.text,"alpha betaalpha")&&backend.clipboard_gets==1,
		"paste refreshes the system clipboard before inserting text");
	text_editor_test_check(gui_text_editor_undo(&editor)>0&&
		gui_text_editor_insert(&editor,"!",1)>0&&
		editor.history.index==editor.history.count&&gui_text_editor_redo(&editor)==0,
		"editing after undo discards the redo branch");
	errno=0;
	text_editor_test_check(gui_text_editor_insert(
		&editor,"x",GUI_TEXT_EDITOR_DOCUMENT_MAX+1U
	)<0&&errno==EFBIG,"document growth is rejected beyond the 16 MiB bound");
	gui_text_editor_destroy(&editor);
}

static void test_vertical_movement(void){
	size_t line,column;
	setup_editor();
	gui_text_editor_insert(&editor,"ab\nx\n1234",9);
	gui_text_editor_set_cursor(&editor,2,false);
	text_editor_test_check(gui_text_editor_move_vertical(&editor,1,false)>0&&
		editor.document.cursor==4&&gui_text_editor_move_vertical(
		&editor,1,false
	)>0&&editor.document.cursor==7,
		"vertical movement preserves the desired visual column across short lines");
	text_editor_test_check(gui_text_editor_cursor_position(
		&editor,&line,&column
	)==0&&line==2&&column==2,"cursor position reports zero-based line and visual column");
	gui_text_editor_destroy(&editor);
}

static void test_multiline_metrics(void){
	static const char inserted[]="a\n123456\nbb";
	setup_editor();
	text_editor_test_check(gui_text_editor_insert(&editor,"z",1)>0&&
		gui_text_editor_insert(&editor,inserted,sizeof(inserted)-1)>0&&
		editor.line_count==3&&editor.max_columns==6,
		"incremental multiline insertion measures every affected line");
	gui_text_editor_destroy(&editor);
}

static void test_search_and_replace(void){
	size_t count,start,end;
	setup_editor();
	gui_text_editor_insert(&editor,"one two one",11);
	gui_text_editor_set_cursor(&editor,0,false);
	text_editor_test_check(gui_text_editor_find(
		&editor,"one",3,true
	)>0&&gui_text_edit_selection(&editor.document,&start,&end)==0&&start==0&&end==3,
		"find selects the next bounded UTF-8 match");
	text_editor_test_check(gui_text_editor_replace_next(
		&editor,"one",3,"three",5,true
	)>0&&!strcmp(editor.document.text,"three two one"),
		"replace-next replaces the active match as one edit");
	text_editor_test_check(gui_text_editor_replace_all(
		&editor,"o",1,"OO",2,&count
	)>0&&count==2&&!strcmp(editor.document.text,"three twOO OOne"),
		"replace-all computes one bounded replacement transaction");
	text_editor_test_check(gui_text_editor_undo(&editor)>0&&
		!strcmp(editor.document.text,"three two one"),
		"replace-all is reversible with one undo operation");
	gui_text_editor_set_cursor(&editor,editor.document.length,false);
	text_editor_test_check(gui_text_editor_find(
		&editor,"three",5,true
	)>0&&editor.document.anchor==0,"wrapped find resumes from the document start");
	gui_text_editor_destroy(&editor);
}

static void test_history_bounds(void){
	setup_editor();
	for(unsigned index=0;index<GUI_TEXT_EDITOR_HISTORY_MAX+32U;index++)
		text_editor_test_check(gui_text_editor_insert(&editor,"x",1)>0,
			"bounded-history fixture accepts a small edit");
	text_editor_test_check(editor.history.count==GUI_TEXT_EDITOR_HISTORY_MAX&&
		editor.history.index==editor.history.count&&
		editor.history.bytes<=GUI_TEXT_EDITOR_HISTORY_BYTES_MAX,
		"history evicts oldest records at its entry and byte bounds");
	gui_text_editor_destroy(&editor);
}

void text_editor_model_selftest(void){
	test_utf8_and_history();
	test_clipboard_and_branching();
	test_vertical_movement();
	test_multiline_metrics();
	test_search_and_replace();
	test_history_bounds();
}
