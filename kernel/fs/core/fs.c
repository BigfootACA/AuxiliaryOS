#include"fs.h"

filesystem*filesystem_ref(filesystem*f){
	if(unlikely(!f))return f;
	WARN_ON(f->refcnt<0);
	f->refcnt++;
	return f;
}

void filesystem_unref(filesystem*f){
	if(unlikely(!f))return;
	WARN_ON(f->refcnt<=0);
	f->refcnt--;
	if(f->refcnt!=0)return;
	mm_mem_free(f);
}

filesystem*filesystem_new(void){
	filesystem*f;
	if((f=mm_mem_alloc(sizeof(filesystem)))){
		memset(f,0,sizeof(filesystem));
		filesystem_ref(f);
	}
	return f;
}
