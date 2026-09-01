/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include"bridge-chain.h"

int display_bridge_chain_count(display_bridge*bridge,size_t*count){
	display_bridge*slow=bridge,*fast=bridge;
	size_t result=0;
	if(unlikely(!count))RET(EINVAL);
	while(fast&&fast->next){
		slow=slow->next,fast=fast->next->next;
		if(unlikely(slow==fast))RET(ELOOP);
	}
	for(;bridge;bridge=bridge->next){
		if(unlikely(result==SIZE_MAX))RET(EOVERFLOW);
		result++;
	}
	*count=result;
	return 0;
}

display_bridge*display_bridge_chain_at(display_bridge*bridge,size_t index){
	for(size_t i=0;bridge&&i<index;i++)bridge=bridge->next;
	return bridge;
}
