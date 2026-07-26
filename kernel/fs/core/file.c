#include"fs.h"

file*file_ref(file*f){
	if(unlikely(!f))return f;
	WARN_ON(f->refcnt<0);
	f->refcnt++;
	return f;
}

void file_unref(file*f){
	if(unlikely(!f))return;
	WARN_ON(f->refcnt<=0);
	f->refcnt--;
	if(f->refcnt!=0)return;
	mm_mem_free(f);
}

file*file_new(void){
	file*f;
	if((f=mm_mem_alloc(sizeof(file)))){
		memset(f,0,sizeof(file));
		file_ref(f);
	}
	return f;
}
