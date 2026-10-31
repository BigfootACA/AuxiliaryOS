/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"policy-private.h"
#include"backend-private.h"
#include<errno.h>
#include<string.h>

int of_tree_policy(uint64_t ram,const char*option,of_backend*backend){
	if(!backend)return EINVAL;
	if(!option||!*option||!strcmp(option,"auto"))
		*backend=ram>=2ULL*1024*1024*1024?OF_BACKEND_UNFLATTENED:OF_BACKEND_INDEX;
	else{
		const of_backend_driver*driver=of_backend_find_name(option);
		if(!driver)return EINVAL;
		*backend=driver->backend;
	}
	return 0;
}

int of_tree_fallback(of_backend backend,of_backend*next){
	if(!next)return EINVAL;
	if(backend==OF_BACKEND_UNFLATTENED)*next=OF_BACKEND_INDEX;
	else if(backend==OF_BACKEND_INDEX)*next=OF_BACKEND_BLOB;
	else return ENOENT;
	return 0;
}
