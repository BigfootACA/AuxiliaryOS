/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static int image_viewer_test_load(
	void*opaque,const char*path,uint8_t**data,size_t*length,size_t limit
){
	image_viewer_test_backend*backend=opaque;
	uint8_t*copy;
	if(!backend||!path||!data||!length){errno=EINVAL;return -1;}
	backend->loads++;
	strlcpy(backend->path,path,sizeof(backend->path));
	if(backend->error&&(!backend->error_path||!strcmp(path,backend->error_path))){
		errno=backend->error;
		return -1;
	}
	if(backend->length>limit){errno=EFBIG;return -1;}
	if(!(copy=malloc(backend->length?:1U)))return -1;
	if(backend->length)memcpy(copy,backend->data,backend->length);
	*data=copy,*length=backend->length;
	return 0;
}

const gui_image_viewer_backend_ops image_viewer_test_backend_ops={
	.load=image_viewer_test_load,
};
