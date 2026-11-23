/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"filemap-private.h"
#include<kernel/task/wait-bit.h>

bool folio_test_uptodate(folio*f){
	return __atomic_load_n(&f->folio_flags,__ATOMIC_ACQUIRE)&(1UL<<FOLIO_UPTODATE);
}

bool folio_trylock(folio*f){
	return !(__atomic_fetch_or(&f->folio_flags,1UL<<FOLIO_LOCKED,__ATOMIC_ACQUIRE)&(1UL<<FOLIO_LOCKED));
}

int folio_lock(folio*f){
	while(!folio_trylock(f)){
		int error=wait_on_bit(&f->folio_flags,FOLIO_LOCKED);
		if(error)return error;
	}
	return 0;
}

void folio_unlock(folio*f){
	__atomic_fetch_and(&f->folio_flags,~(1UL<<FOLIO_LOCKED),__ATOMIC_RELEASE);
	wake_up_bit(&f->folio_flags,FOLIO_LOCKED);
}

void folio_put(folio*f){
	if(page_ref_dec(f)==0)free_pages(f,0);
}

bool folio_try_get(folio*f){
	return page_ref_inc(f)>0;
}
