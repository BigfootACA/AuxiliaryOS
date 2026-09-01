/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include<stdio.h>

unsigned text_editor_test_failures;

void text_editor_test_check(bool condition,const char*message){
	if(condition)return;
	fprintf(stderr,"FAIL: %s\n",message);
	text_editor_test_failures++;
}

int main(void){
	text_editor_model_selftest();
	text_editor_document_selftest();
	text_editor_prompt_selftest();
	text_editor_input_selftest();
	text_editor_accessibility_selftest();
	if(text_editor_test_failures){
		fprintf(stderr,"Text editor selftest: %u failure(s)\n",text_editor_test_failures);
		return 1;
	}
	printf("Text editor selftest: all checks passed\n");
	return 0;
}
