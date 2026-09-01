/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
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

static void test_scalable_search_and_replace(void){
	const size_t query_length=2048U,replacement_length=1536U;
	char*query=malloc(query_length+1U);
	char*replacement=malloc(replacement_length+1U);
	char*document=malloc(query_length*2U+2U);
	char*find_storage;
	size_t count,find_capacity;
	bool allocated=query&&replacement&&document;
	text_editor_test_check(allocated,"allocate scalable search fixtures");
	if(!allocated){free(query),free(replacement),free(document);return;}
	memset(query,'a',query_length),query[query_length]=0;
	memset(replacement,'b',replacement_length),replacement[replacement_length]=0;
	memcpy(document,query,query_length),document[query_length]='X';
	memcpy(document+query_length+1U,query,query_length+1U);
	setup_editor();
	text_editor_test_check(gui_text_editor_insert(
		&editor,document,query_length*2U+1U
	)>0&&gui_text_editor_find(
		&editor,query,query_length,true
	)>0&&editor.find_length==query_length&&editor.find_capacity>query_length,
		"find a query beyond the former fixed search limit"
	);
	text_editor_test_check(gui_text_editor_replace_next(
		&editor,query,query_length,replacement,replacement_length,true
	)>0&&editor.replace_length==replacement_length&&
		editor.document.length==replacement_length+1U+query_length&&
		!memcmp(editor.document.text,replacement,replacement_length)&&
		editor.document.text[replacement_length]=='X',
		"replace one long match with a dynamically stored replacement"
	);
	text_editor_test_check(gui_text_editor_replace_all(
		&editor,query,query_length,replacement,replacement_length,&count
	)>0&&count==1U&&editor.document.length==replacement_length*2U+1U&&
		!memcmp(editor.document.text,replacement,replacement_length)&&
		editor.document.text[replacement_length]=='X'&&
		!memcmp(editor.document.text+replacement_length+1U,replacement,replacement_length),
		"replace every remaining long match without truncating search state"
	);
	find_storage=editor.find_text,find_capacity=editor.find_capacity;
	text_editor_test_check(gui_text_editor_find(
		&editor,"X",1,true
	)>0&&editor.find_text==find_storage&&editor.find_capacity==find_capacity&&
		!strcmp(editor.find_text,"X"),
		"reuse dynamic search storage for a shorter query"
	);
	gui_text_editor_destroy(&editor);
	text_editor_test_check(
		!editor.find_text&&!editor.replace_text&&!editor.find_capacity&&
		!editor.replace_capacity,"release dynamic search storage"
	);
	free(query),free(replacement),free(document);
}

static void test_scalable_history(void){
	setup_editor();
	for(unsigned index=0;index<512U;index++)
		text_editor_test_check(gui_text_editor_insert(&editor,"x",1)>0,
			"scalable-history fixture accepts a small edit");
	text_editor_test_check(editor.history.count==512U&&
		editor.history.index==editor.history.count&&
		editor.history.capacity>=editor.history.count&&editor.history.bytes==512U,
		"history retains edits beyond the former 128-entry limit");
	for(unsigned index=0;index<512U;index++)
		text_editor_test_check(gui_text_editor_undo(&editor)>0,
			"every dynamically retained edit remains undoable");
	text_editor_test_check(!editor.document.length&&!editor.history.index,
		"undo reaches the document state before the first retained edit");
	gui_text_editor_destroy(&editor);
	text_editor_test_check(!editor.history.entries&&!editor.history.capacity,
		"editor destruction releases dynamic history metadata");
}

static void test_history_byte_budget(void){
	const size_t length=GUI_TEXT_EDITOR_HISTORY_BYTES_MAX/2U+1U;
	char*text=malloc(length);
	text_editor_test_check(text!=NULL,"allocate the history byte-budget fixture");
	if(!text)return;
	memset(text,'x',length);
	setup_editor();
	text_editor_test_check(gui_text_editor_insert(&editor,text,length)>0&&
		gui_text_editor_insert(&editor,text,length)>0,
		"large edits remain recordable within the document budget");
	text_editor_test_check(editor.history.count==1U&&editor.history.index==1U&&
		editor.history.bytes==length,
		"history evicts content only at the existing byte budget");
	for(unsigned index=0;index<32U;index++)
		text_editor_test_check(gui_text_editor_insert(&editor,"x",1)>0,
			"wrapped history accepts another small edit");
	text_editor_test_check(editor.history.count==33U&&editor.history.capacity>=33U,
		"wrapped history linearizes while growing beyond its initial capacity");
	for(unsigned index=0;index<32U;index++)
		text_editor_test_check(gui_text_editor_undo(&editor)>0,
			"small edits remain ordered after wrapped history growth");
	text_editor_test_check(gui_text_editor_undo(&editor)>0&&
		editor.document.length==length&&gui_text_editor_undo(&editor)==0,
		"byte-budget eviction removes only the oldest oversized history record");
	gui_text_editor_destroy(&editor);
	free(text);
}

void text_editor_model_selftest(void){
	test_utf8_and_history();
	test_clipboard_and_branching();
	test_vertical_movement();
	test_multiline_metrics();
	test_search_and_replace();
	test_scalable_search_and_replace();
	test_scalable_history();
	test_history_byte_budget();
}
