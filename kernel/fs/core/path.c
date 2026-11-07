/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Path assembly
 *
 */

#include"fs.h"

char*file_append_path(file*fo,char*out,size_t len){
	size_t at,used;
	if(unlikely(!fo||!out||len<=0))EPRET(EINVAL);
	used=strnlen(out,len);
	if(unlikely(!used))EPRET(EINVAL);
	for(file*item=fo;item;item=item->parent){
		if(!item->name[0]){
			if(item->parent)EPRET(ELOOP);
			continue;
		}
		size_t name=strlen(item->name);
		if(unlikely(used+1+name>=len))EPRET(ENAMETOOLONG);
		used+=1+name;
	}
	at=len-1;
	out[at]=0;
	for(file*item=fo;item;item=item->parent){
		if(!item->name[0])continue;
		size_t name=strlen(item->name);
		if(unlikely(at<=name+1))EPRET(ENAMETOOLONG);
		at-=name;
		memcpy(out+at,item->name,name);
		out[--at]='/';
	}
	memmove(out,out+at,len-at);
	return out;
}

char*file_get_path(file*fo,char*out,size_t len){
	if(unlikely(!fo||!out||len<=0))EPRET(EINVAL);
	memset(out,0,len);
	strlcpy(out,"/",len);
	if(unlikely(!fo->name[0]&&!fo->parent))return out;
	return file_append_path(fo,out,len);
}

static char*append_from_root(file*root,file*fo,char*out,size_t len){
	size_t at=len-1,depth=0;
	if(unlikely(!root||!fo||!out||len<2))EPRET(EINVAL);
	if(fo==root){
		strlcpy(out,"/",len);
		return out;
	}
	for(file*item=fo;item&&item!=root;item=item->parent){
		if(!item->name[0])EPRET(ELOOP);
		size_t name=strlen(item->name);
		if(unlikely(at<=name+1))EPRET(ENAMETOOLONG);
		at-=name;
		memcpy(out+at,item->name,name);
		out[--at]='/';
		depth++;
	}
	if(unlikely(!depth))EPRET(EINVAL);
	memmove(out,out+at,len-at);
	return out;
}

char*file_get_path_from_root(file*root,file*fo,char*out,size_t len){
	if(unlikely(!fo||!out||len<=0))EPRET(EINVAL);
	memset(out,0,len);
	if(!root)return file_get_path(fo,out,len);
	return append_from_root(root,fo,out,len);
}
