/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_TEXT_EDITOR_TEST_H
#define AUXILIARYOS_TEXT_EDITOR_TEST_H

#include<stdbool.h>
#include<stddef.h>
#include<gui/text-editor.h>

#define TEXT_EDITOR_TEST_DATA_MAX 8192U

typedef struct text_editor_test_backend text_editor_test_backend;

struct text_editor_test_backend{
	char load_data[TEXT_EDITOR_TEST_DATA_MAX];
	size_t load_length;
	char saved_data[TEXT_EDITOR_TEST_DATA_MAX];
	size_t saved_length;
	char loaded_path[GUI_TEXT_EDITOR_PATH_MAX];
	char saved_path[GUI_TEXT_EDITOR_PATH_MAX];
	unsigned load_count;
	unsigned save_count;
	char clipboard_data[TEXT_EDITOR_TEST_DATA_MAX];
	size_t clipboard_length;
	unsigned clipboard_sets;
	unsigned clipboard_gets;
	int clipboard_error;
	int load_error;
	int save_error;
};

extern unsigned text_editor_test_failures;
extern const gui_text_editor_backend_ops text_editor_test_backend_ops;
extern void text_editor_test_check(bool condition,const char*message);
extern void text_editor_test_backend_reset(text_editor_test_backend*backend);
extern void text_editor_model_selftest(void);
extern void text_editor_document_selftest(void);
extern void text_editor_prompt_selftest(void);
extern void text_editor_input_selftest(void);
extern void text_editor_accessibility_selftest(void);

#endif
