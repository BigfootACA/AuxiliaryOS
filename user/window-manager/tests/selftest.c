/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../wm-private.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void test_ipc_capacity(void){
	wm_state state={0};
	for(size_t index=0;index<64U;index++){
		check(wm_ipc_client_reserve(&state,index+1U)==0,
			"IPC client table grows for every admitted connection");
		state.ipc_clients[index].fd=(int)index+3;
		state.ipc_count++;
	}
	check(state.ipc_count==64U&&state.ipc_capacity>=state.ipc_count&&
		state.ipc_clients[0].fd==3&&state.ipc_clients[63].fd==66,
		"IPC client growth preserves existing connection records");
	errno=0;
	check(wm_ipc_client_reserve(&state,SIZE_MAX)<0&&errno==EOVERFLOW&&
		state.ipc_count==64U,
		"IPC client growth rejects an overflowing allocation");
	free(state.ipc_clients);
}

int main(void){
	test_ipc_capacity();
	if(failures){
		printf("window-manager selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("window-manager selftest: all checks passed");
	return 0;
}
