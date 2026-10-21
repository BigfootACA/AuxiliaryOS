/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"event-private.h"

mm_struct*event_mm(void){
	task*t=task_current();
	return t?t->mm:NULL;
}

intn_t event_publish(const file_operations*ops,void*object,const char*name,uintn_t flags){
	file*fo;
	int fd;
	if(!(fo=file_new())){
		file f={.ops=ops,.private=object};
		ops->close(&f);
		return -ENOMEM;
	}
	fo->ops=ops;
	fo->private=object;
	fo->type=FILE_NORMAL;
	fo->mode=S_IRUSR|S_IWUSR;
	fo->flags=FILE_RW|((flags&O_NONBLOCK)?FILE_NONBLOCK:0);
	strlcpy(fo->name,name,sizeof(fo->name));
	if((fd=fd_install(fo,0,(flags&O_CLOEXEC)?FD_CLOEXEC:0))<0)file_unref(fo);
	return fd;
}
