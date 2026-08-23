/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include<errno.h>
#include<string.h>

static text_editor_test_backend backend;
static gui_text_editor editor;

static void setup_document(const char*text){
	text_editor_test_backend_reset(&backend);
	backend.load_length=strlen(text);
	memcpy(backend.load_data,text,backend.load_length+1);
	text_editor_test_check(gui_text_editor_init(
		&editor,&text_editor_test_backend_ops,&backend
	)==0,"document fixture initializes the editor");
}

static void test_open_save_and_revision(void){
	setup_document("loaded\ntext");
	text_editor_test_check(gui_text_editor_open_document(
		&editor,"/notes.txt"
	)>0&&!strcmp(editor.document.text,"loaded\ntext")&&
		!strcmp(editor.path,"/notes.txt")&&!gui_text_editor_modified(&editor),
		"open replaces the document only after a successful bounded load");
	gui_text_editor_insert(&editor,"!",1);
	text_editor_test_check(gui_text_editor_modified(&editor)&&
		gui_text_editor_save_document(&editor)>0&&backend.save_count==1&&
		!strcmp(backend.saved_path,"/notes.txt")&&!gui_text_editor_modified(&editor),
		"save records the current revision and delegates the complete byte stream");
	gui_text_editor_insert(&editor,"?",1);
	text_editor_test_check(gui_text_editor_undo(&editor)>0&&
		!gui_text_editor_modified(&editor),
		"undo back to the saved revision clears the modified state");
	backend.save_error=EIO;
	errno=0;
	text_editor_test_check(gui_text_editor_save_document_as(
		&editor,"/failed.txt"
	)<0&&errno==EIO&&!strcmp(editor.path,"/notes.txt"),
		"failed save-as preserves the previous document path and revision");
	gui_text_editor_destroy(&editor);
}

static void test_unsaved_confirmation(void){
	setup_document("replacement");
	gui_text_editor_insert(&editor,"draft",5);
	text_editor_test_check(gui_text_editor_dispatch(
		&editor,GUI_TEXT_EDITOR_ACTION_NEW,NULL
	)>0&&editor.mode==GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD&&
		editor.pending==GUI_TEXT_EDITOR_PENDING_NEW&&
		!strcmp(editor.document.text,"draft"),
		"new queues an explicit confirmation without discarding dirty content");
	text_editor_test_check(gui_text_editor_dispatch(
		&editor,GUI_TEXT_EDITOR_ACTION_CANCEL,NULL
	)>0&&editor.mode==GUI_TEXT_EDITOR_MODE_EDIT&&!strcmp(editor.document.text,"draft"),
		"cancel preserves unsaved content and clears the pending action");
	text_editor_test_check(gui_text_editor_dispatch(
		&editor,GUI_TEXT_EDITOR_ACTION_OPEN,"/next.txt"
	)>0&&editor.pending==GUI_TEXT_EDITOR_PENDING_OPEN&&
		!strcmp(editor.pending_path,"/next.txt"),
		"open captures its path while waiting for unsaved confirmation");
	text_editor_test_check(gui_text_editor_dispatch(
		&editor,GUI_TEXT_EDITOR_ACTION_CONFIRM_DISCARD,NULL
	)>0&&!strcmp(editor.document.text,"replacement")&&
		!strcmp(editor.path,"/next.txt")&&!gui_text_editor_modified(&editor),
		"discard confirmation executes the captured open operation");
	gui_text_editor_insert(&editor,"!",1);
	text_editor_test_check(gui_text_editor_dispatch(
		&editor,GUI_TEXT_EDITOR_ACTION_QUIT,NULL
	)>0&&!editor.quit_requested&&editor.pending==GUI_TEXT_EDITOR_PENDING_QUIT&&
		gui_text_editor_dispatch(
			&editor,GUI_TEXT_EDITOR_ACTION_CONFIRM_DISCARD,NULL
		)>0&&editor.quit_requested,
		"quit waits for unsaved confirmation before changing lifecycle state");
	gui_text_editor_destroy(&editor);
}

static void test_failure_atomicity(void){
	setup_document("unused");
	gui_text_editor_insert(&editor,"resident",8);
	backend.load_error=EACCES;
	errno=0;
	text_editor_test_check(gui_text_editor_open_document(
		&editor,"/denied"
	)<0&&errno==EACCES&&!strcmp(editor.document.text,"resident"),
		"failed open leaves the resident document and history untouched");
	backend.load_error=0,backend.load_length=2;
	backend.load_data[0]=(char)0xc0,backend.load_data[1]=(char)0x80;
	errno=0;
	text_editor_test_check(gui_text_editor_open_document(
		&editor,"/invalid"
	)<0&&errno==EILSEQ&&!strcmp(editor.document.text,"resident"),
		"invalid UTF-8 files are rejected before replacing the resident document");
	gui_text_editor_destroy(&editor);
}

void text_editor_document_selftest(void){
	test_open_save_and_revision();
	test_unsaved_confirmation();
	test_failure_atomicity();
}
