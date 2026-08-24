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

static int text_editor_test_clipboard_set(void*opaque,const char*text,size_t length){
	text_editor_test_backend*backend=opaque;
	if(backend->clipboard_error){errno=backend->clipboard_error;return -1;}
	if(length>=sizeof(backend->clipboard_data)){errno=EFBIG;return -1;}
	if(length)memcpy(backend->clipboard_data,text,length);
	backend->clipboard_data[length]='\0';
	backend->clipboard_length=length,backend->clipboard_sets++;
	return 0;
}

static int text_editor_test_clipboard_get(
	void*opaque,char**text,size_t*length,size_t limit
){
	text_editor_test_backend*backend=opaque;
	char*copy;
	if(!text||!length){errno=EINVAL;return -1;}
	if(backend->clipboard_error){errno=backend->clipboard_error;return -1;}
	if(backend->clipboard_length>limit){errno=E2BIG;return -1;}
	if(!(copy=malloc(backend->clipboard_length+1)))return -1;
	if(backend->clipboard_length)memcpy(
		copy,backend->clipboard_data,backend->clipboard_length
	);
	copy[backend->clipboard_length]='\0';
	*text=copy,*length=backend->clipboard_length;
	backend->clipboard_gets++;
	return 0;
}

const gui_text_editor_backend_ops text_editor_test_backend_ops={
	.load=text_editor_test_load,
	.save=text_editor_test_save,
	.clipboard_set=text_editor_test_clipboard_set,
	.clipboard_get=text_editor_test_clipboard_get,
};

void text_editor_test_backend_reset(text_editor_test_backend*backend){
	memset(backend,0,sizeof(*backend));
}
