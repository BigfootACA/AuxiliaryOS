/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<list.h>
#include<kernel/core/initdata.h>
#include<kernel/video/color.h>

int log_trace_errno(int err,const char*file,int line,const char*func){
	(void)file;
	(void)line;
	(void)func;
	return err;
}

size_t initdata_get_count(void){
	return 0;
}

initdata_item*initdata_get_item(size_t index){
	(void)index;
	return NULL;
}

list*list_first(list*point){
	(void)point;
	return NULL;
}

int list_obj_add_new(list_ext**lst,void*data){
	(void)lst;
	(void)data;
	return 0;
}

color_convertor*color_convertor_create_middle_by(
	color_format from,color_format to,color_format middle
){
	(void)from;
	(void)to;
	(void)middle;
	return NULL;
}
