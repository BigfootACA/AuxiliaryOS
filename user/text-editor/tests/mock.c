/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static int text_editor_test_load(
	void*opaque,const char*path,char**data,size_t*length,size_t limit
){
	text_editor_test_backend*backend=opaque;
	char*buffer;
	backend->load_count++;
	strlcpy(backend->loaded_path,path,sizeof(backend->loaded_path));
	if(backend->load_error){errno=backend->load_error;return -1;}
	if(backend->load_length>limit){errno=EFBIG;return -1;}
	if(!(buffer=malloc(backend->load_length+1)))return -1;
	if(backend->load_length)memcpy(buffer,backend->load_data,backend->load_length);
	buffer[backend->load_length]='\0';
	*data=buffer,*length=backend->load_length;
	return 0;
}

static int text_editor_test_save(
	void*opaque,const char*path,const char*data,size_t length
){
	text_editor_test_backend*backend=opaque;
	backend->save_count++;
	strlcpy(backend->saved_path,path,sizeof(backend->saved_path));
	if(backend->save_error){errno=backend->save_error;return -1;}
	if(length>=sizeof(backend->saved_data)){errno=EFBIG;return -1;}
	if(length)memcpy(backend->saved_data,data,length);
	backend->saved_data[length]='\0';
	backend->saved_length=length;
	return 0;
}

const gui_text_editor_backend_ops text_editor_test_backend_ops={
	.load=text_editor_test_load,
	.save=text_editor_test_save,
};

void text_editor_test_backend_reset(text_editor_test_backend*backend){
	memset(backend,0,sizeof(*backend));
}
