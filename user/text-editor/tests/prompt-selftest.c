/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../text-editor-private.h"
#include<stdlib.h>
#include<string.h>

static text_editor_test_backend prompt_backend;
static gui_text_editor prompt_editor;

void text_editor_prompt_selftest(void){
	char*clipboard,*storage;
	size_t capacity;
	int initialized;
	text_editor_test_backend_reset(&prompt_backend);
	initialized=gui_text_editor_init(
		&prompt_editor,&text_editor_test_backend_ops,&prompt_backend
	);
	text_editor_test_check(initialized==0,"initialize the scalable prompt fixture");
	if(initialized<0)return;
	clipboard=malloc(5001U);
	text_editor_test_check(clipboard!=NULL,"allocate scalable prompt text");
	if(!clipboard){gui_text_editor_destroy(&prompt_editor);return;}
	memset(clipboard,'q',5000U),clipboard[5000]=0;
	prompt_editor.clipboard=clipboard,prompt_editor.clipboard_length=5000U;
	prompt_editor.clipboard_capacity=5001U;
	text_editor_test_check(gui_text_editor_dispatch(
		&prompt_editor,GUI_TEXT_EDITOR_ACTION_FIND,NULL
	)>0&&prompt_editor.mode==GUI_TEXT_EDITOR_MODE_FIND,
		"open the dynamic find prompt"
	);
	text_editor_test_check(text_editor_prompt_insert(&prompt_editor,clipboard,5000U)>0&&
		prompt_editor.prompt.length==5000U&&
		prompt_editor.prompt.capacity>GUI_TEXT_EDITOR_PATH_MAX&&
		!memcmp(prompt_editor.prompt.text,clipboard,5000U),
		"grow prompt storage for a long insertion"
	);
	storage=prompt_editor.prompt.text,capacity=prompt_editor.prompt.capacity;
	text_editor_test_check(text_editor_prompt_set(&prompt_editor,clipboard,4999U)>=0&&
		prompt_editor.prompt.length==4999U&&prompt_editor.prompt.text==storage,
		"replace a dynamically grown prompt in place");
	text_editor_test_check(gui_text_editor_dispatch(
		&prompt_editor,GUI_TEXT_EDITOR_ACTION_CANCEL,NULL
	)>0&&gui_text_editor_dispatch(
		&prompt_editor,GUI_TEXT_EDITOR_ACTION_FIND,NULL
	)>0&&prompt_editor.prompt.text==storage&&prompt_editor.prompt.capacity==capacity&&
		!prompt_editor.prompt.length,"reuse prompt storage after reopening an empty query");
	gui_text_editor_destroy(&prompt_editor);
	text_editor_test_check(!prompt_editor.prompt.text&&!prompt_editor.prompt.capacity,
		"release dynamic prompt storage");
}
