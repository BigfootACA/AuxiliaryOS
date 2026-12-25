/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"filesystem-private.h"
#include<stdio.h>

int efi_file_utf16_decode(const char16*input,size_t units,char*output,size_t capacity){
	size_t at=0;
	if(!input||!output||!capacity)return EINVAL;
	for(size_t i=0;i<units;i++){
		uint32_t code=input[i];
		if(!code){
			output[at]=0;
			return 0;
		}
		if(code>=0xD800&&code<=0xDBFF){
			if(++i>=units||input[i]<0xDC00||input[i]>0xDFFF)return EILSEQ;
			code=0x10000+((code-0xD800)<<10)+(input[i]-0xDC00);
		}else if(code>=0xDC00&&code<=0xDFFF)return EILSEQ;
		if(code=='\\')code='/';
		unsigned length=code<0x80?1:code<0x800?2:code<0x10000?3:4;
		if(length>=capacity-at)return ENAMETOOLONG;
		if(length==1)output[at++]=code;
		else{
			output[at++]=(uint8_t)((0xFFU<<(8-length))|(code>>(6*(length-1))));
			for(unsigned n=length-1;n;n--)output[at++]=0x80|((code>>(6*(n-1)))&0x3F);
		}
	}
	return EINVAL;
}

int efi_file_utf16_read(efi_domain*domain,uintn_t address,char*name,size_t capacity){
	char16*input=calloc(FILE_PATH_MAX,sizeof(char16));
	if(!input)return ENOMEM;
	int r=ENAMETOOLONG;
	if(!address||address>UINTN_MAX-FILE_PATH_MAX*sizeof(char16))r=EFAULT;
	else for(size_t i=0;i<FILE_PATH_MAX;i++){
		if(mm_copy_from_user(domain->mm,&input[i],address+i*sizeof(char16),sizeof(char16))){
			r=EFAULT;
			break;
		}
		if(!input[i]){
			r=efi_file_utf16_decode(input,i+1,name,capacity);
			break;
		}
	}
	free(input);
	return r;
}

int efi_file_utf16_encode(const char*input,char16*output,size_t capacity,size_t*units){
	size_t at=0;
	const uint8_t*p=(const uint8_t*)input;
	if(!input||!output||!units)return EINVAL;
	while(*p){
		uint32_t code=*p++;
		unsigned count=0;
		if(code>=0xC2&&code<=0xDF)count=1,code&=0x1F;
		else if(code>=0xE0&&code<=0xEF)count=2,code&=0x0F;
		else if(code>=0xF0&&code<=0xF4)count=3,code&=7;
		else if(code>=0x80)return EILSEQ;
		for(unsigned i=0;i<count;i++){
			if((*p&0xC0)!=0x80)return EILSEQ;
			code=(code<<6)|(*p++&0x3F);
		}
		if((count==1&&code<0x80)||(count==2&&code<0x800)||(count==3&&code<0x10000)||
			(code>=0xD800&&code<=0xDFFF)||code>0x10FFFF)return EILSEQ;
		if(at+(code>0xFFFF?2:1)>=capacity)return ENAMETOOLONG;
		if(code>0xFFFF){
			code-=0x10000;
			output[at++]=0xD800+(code>>10);
			output[at++]=0xDC00+(code&0x3FF);
		}else output[at++]=code;
	}
	if(at>=capacity)return ENAMETOOLONG;
	output[at++]=0;
	*units=at;
	return 0;
}

static bool at_root(file*root,file*f){
	if(root==f)return true;
	if((root->f_inode&&f->f_inode)||(root->ino&&f->ino))return file_same_inode(root,f);
	char a[FILE_PATH_MAX],b[FILE_PATH_MAX];
	return file_get_path(root,a,sizeof(a))&&file_get_path(f,b,sizeof(b))&&!strcmp(a,b);
}

static int lookup_name(file*parent,const char*name,file_flag flags,file**out){
	int r=file_lookup(parent,out,name,flags);
	if(r!=ENOENT)return r;
	/* Scanning by index rereads the directory per entry: tens of
	 * milliseconds for every name a loader merely probes for. */
	if(parent->fs&&parent->fs->drv&&parent->fs->drv->case_insensitive)return r;
	char entry[FILE_NAME_MAX],match[FILE_NAME_MAX]={0};
	for(size_t pos=0;;){
		r=file_readdir(parent,&pos,entry,sizeof(entry));
		if(r==ENOENT)break;
		if(r)return r;
		if(strcasecmp(name,entry))continue;
		if(match[0])return EEXIST;
		strlcpy(match,entry,sizeof(match));
	}
	if(!match[0])return ENOENT;
	return file_lookup(parent,out,match,flags);
}

static int resolve_path(
	file*root,file*base,const char*path,uint64_t mode,uint64_t attributes,file**out,bool*created,unsigned depth
){
	if(depth>40)return ELOOP;
	file*current=file_ref(path[0]=='/'?root:base),*next=NULL;
	const char*p=path;
	int r=0;
	while(*p){
		while(*p=='/')p++;
		if(!*p)break;
		const char*end=strchrnul(p,'/');
		size_t length=end-p;
		char name[FILE_NAME_MAX];
		if(length>=sizeof(name)){
			r=ENAMETOOLONG;
			goto done;
		}
		memcpy(name,p,length),name[length]=0;
		p=end;
		while(*p=='/')p++;
		if(!strcmp(name,"..")&&at_root(root,current)){
			r=EACCES;
			goto done;
		}
		file_flag flags=!*p&&(mode&EFI_FILE_MODE_WRITE)?FILE_RW:FILE_READ;
		r=lookup_name(current,name,flags,&next);
		if(r==ENOENT&&!*p&&(mode&EFI_FILE_MODE_CREATE)){
			if(attributes&EFI_FILE_DIRECTORY)flags|=FILE_DIR;
			r=file_create(current,&next,name,flags,attributes&EFI_FILE_DIRECTORY?0755:0644);
			if(!r)*created=true;
		}
		if(r)goto done;
		if(next->fs!=root->fs){
			r=EACCES;
			goto done;
		}
		if(next->type==FILE_SYMLINK){
			char*target=malloc(FILE_PATH_MAX),*joined=malloc(FILE_PATH_MAX);
			size_t used=0;
			if(!target||!joined)r=ENOMEM;
			else if(root->fs->mount_flags&MS_NOSYMFOLLOW)r=ELOOP;
			else if(!(r=file_readlink(next,target,FILE_PATH_MAX,&used))){
				if(!used||used>=FILE_PATH_MAX)r=ENOENT;
				else{
					target[used]=0;
					if(snprintf(joined,FILE_PATH_MAX,"%s%s%s",target,*p?"/":"",p)>=FILE_PATH_MAX)r=ENAMETOOLONG;
					else r=resolve_path(root,current,joined,mode,attributes,out,created,depth+1);
				}
			}
			free(joined),free(target);
			goto done;
		}
		file_unref(current);
		current=next,next=NULL;
	}
	if(current->type!=FILE_FOLDER&&current->type!=FILE_NORMAL)r=EACCES;
	else if((mode&EFI_FILE_MODE_WRITE)&&current->fs->mount_flags&MS_RDONLY)r=EROFS;
	else if((mode&EFI_FILE_MODE_WRITE)&&!(current->mode&0222))r=EACCES;
	else if(!(current->mode&0444))r=EACCES;
	/* What was made here is its maker's to use, and a folder is asked when it is read or changed. */
	else if(current->type==FILE_NORMAL&&!*created)
		r=file_permission(current,mode&EFI_FILE_MODE_WRITE?PERM_READ|PERM_WRITE:PERM_READ);
	if(!r)*out=file_ref(current);
done:
	file_unref(next);
	file_unref(current);
	return r;
}

int efi_file_resolve(file*root,file*base,const char*path,uint64_t mode,uint64_t attributes,file**out,bool*created){
	if(!root||!base||!path||!out||!created)return EINVAL;
	*out=NULL,*created=false;
	if(base->type!=FILE_FOLDER||!root->fs||base->fs!=root->fs)return EINVAL;
	return resolve_path(root,base,path,mode,attributes,out,created,0);
}
