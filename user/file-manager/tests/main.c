/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include<stdio.h>

unsigned file_manager_test_failures;

void file_manager_test_check(bool condition,const char*message){
	if(condition)return;
	file_manager_test_failures++;
	printf("FAIL: %s\n",message);
}

int main(void){
	file_manager_path_selftest();
	file_manager_model_selftest();
	file_manager_controller_selftest();
	file_manager_posix_selftest();
	file_manager_window_selftest();
	file_manager_chooser_selftest();
	file_manager_listing_selftest();
	file_manager_transfer_selftest();
	file_manager_view_selftest();
	if(file_manager_test_failures){
		printf("File manager selftest: %u failure(s)\n",
			file_manager_test_failures);
		return 1;
	}
	printf("File manager selftest: all checks passed\n");
	return 0;
}
