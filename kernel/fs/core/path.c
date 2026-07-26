#include"fs.h"

char*file_append_path(file*file,char*out,size_t len){
	if(unlikely(!file||!out||len<=0))EPRET(EINVAL);
	if(file->parent)file_append_path(file->parent,out,len);
	size_t l=strnlen(out,len-1);
	if(l>0&&out[l-1])out[l++]='/';
	strlcat(out,file->name,len-1);
	return out;
}

char*file_get_path(file*file,char*out,size_t len){
	if(unlikely(!file||!out||len<=0))EPRET(EINVAL);
	memset(out,0,len);
	strlcat(out,"/",len-1);
	return file_append_path(file,out,len);
}
