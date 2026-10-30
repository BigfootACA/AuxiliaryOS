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
	size_t l;
	if(unlikely(!fo||!out||len<=0))EPRET(EINVAL);
	if(fo->parent&&!file_append_path(fo->parent,out,len))return NULL;
	// the root owns no name, the leading separator is its whole path
	if(!fo->name[0])return out;
	l=strnlen(out,len);
	/*
	 * Insert a separator unless there already is one.
	 *
	 * The old version wrote over the terminator without replacing it and
	 * relied on the caller having zeroed the buffer, and it appended a
	 * separator for the unnamed root too, so /lib/libc.so came out as
	 * ///lib/libc.so.
	 */
	if(l>0&&out[l-1]!='/'){
		if(unlikely(l+1>=len))EPRET(ENAMETOOLONG);
		out[l++]='/',out[l]=0;
	}
	if(unlikely(strlcat(out,fo->name,len)>=len))EPRET(ENAMETOOLONG);
	return out;
}

char*file_get_path(file*fo,char*out,size_t len){
	if(unlikely(!fo||!out||len<=0))EPRET(EINVAL);
	memset(out,0,len);
	strlcpy(out,"/",len);
	return file_append_path(fo,out,len);
}

static char*append_from_root(file*root,file*fo,char*out,size_t len){
	size_t l;
	if(fo==root){
		if(len<2)EPRET(ENAMETOOLONG);
		strlcpy(out,"/",len);
		return out;
	}
	if(!fo->parent||!append_from_root(root,fo->parent,out,len))return NULL;
	l=strnlen(out,len);
	if(l>1&&l+1<len)out[l++]='/',out[l]=0;
	if(unlikely(strlcat(out,fo->name,len)>=len))EPRET(ENAMETOOLONG);
	return out;
}

char*file_get_path_from_root(file*root,file*fo,char*out,size_t len){
	if(unlikely(!fo||!out||len<=0))EPRET(EINVAL);
	memset(out,0,len);
	if(!root)return file_get_path(fo,out,len);
	return append_from_root(root,fo,out,len);
}
