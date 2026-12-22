/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Incremental cpio parser. The initramfs unpacker feeds it the output of a
 * segment, so archives are never mapped or buffered whole. The header layout
 * comes from the registered variant, so this file knows no archive magic.
 */

#define TAG "cpio"
#include<assert.h>
#include<errno.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/fs-config.h>
#include<kernel/fs/cpio.h>
#include"cpio-private.h"

enum cpio_state{
	CPIO_STATE_HEADER,
	CPIO_STATE_NAME,
	CPIO_STATE_DATA,
	CPIO_STATE_PAD,
	CPIO_STATE_TRAILER,
	CPIO_STATE_DONE,
};

struct cpio_parser{
	file*root;
	enum cpio_state state;
	const cpio_variant*variant;
	uint8_t magic[CPIO_MAGIC_LEN];
	size_t magic_len;
	uint8_t header[CPIO_HEADER_MAX];
	size_t header_size;
	size_t header_len;
	char name[FILE_PATH_MAX];
	size_t name_len,name_need;
	size_t pad_left,data_left;
	uint32_t filesize,mode,uid,gid,rdevmajor,rdevminor;
	int error;
	file*dir,*cur;
	char*target;
	size_t target_len;
	const char*base;
	bool skip,continuous,trailer,name_pad,use_fs_config;
	size_t entries,archives;
};

static size_t pad_align(size_t v,size_t align){
	return round_up(v,align);
}

static int make_parents(file*root,const char*path){
	int r;
	file*cur,*next;
	const char*p=path,*sep;
	char name[FILE_NAME_MAX];
	size_t n;
	cur=file_ref(root);
	for(;;){
		while(*p=='/')p++;
		if(!(sep=strchr(p,'/')))break;
		n=sep-p;
		if(unlikely(n>=sizeof(name))){
			file_unref(cur);
			RET(ENAMETOOLONG);
		}
		memcpy(name,p,n),name[n]=0;
		p=sep;
		if(!n||!strcmp(name,".")||!strcmp(name,".."))continue;
		r=file_open(cur,&next,name,FILE_READ);
		if(r!=0){
			r=file_create(cur,&next,name,FILE_DIR|FILE_READ,
				S_IRWXU|S_IRGRP|S_IXGRP|S_IROTH|S_IXOTH);
			if(unlikely(r!=0)){
				file_unref(cur);
				RET(r);
			}
		}
		file_unref(cur);
		cur=next;
	}
	file_unref(cur);
	return 0;
}

static int policy_name(char*name){
	char*src=name,*dst=name;
	while(*src){
		char*part;
		size_t len;
		while(*src=='/')src++;
		part=src;
		while(*src&&*src!='/')src++;
		len=src-part;
		if(!len)break;
		if(len==1&&part[0]=='.')continue;
		if(len==2&&part[0]=='.'&&part[1]=='.')return EINVAL;
		if(dst!=name)*dst++='/';
		memmove(dst,part,len);
		dst+=len;
	}
	*dst=0;
	return 0;
}

static int policy_parent(file*root,const char*path,file**out){
	file*cur=file_ref(root),*next;
	const char*part=path,*sep;
	char name[FILE_NAME_MAX];
	int r;
	while((sep=strchr(part,'/'))){
		size_t len=sep-part;
		if(len>=sizeof(name)){file_unref(cur);return ENAMETOOLONG;}
		memcpy(name,part,len);name[len]=0;
		r=file_lookup(cur,&next,name,FILE_READ);
		if(r==ENOENT)r=file_create(cur,&next,name,FILE_DIR|FILE_READ,0755);
		if(r){file_unref(cur);return r;}
		if(next->type!=FILE_FOLDER){
			r=next->type==FILE_SYMLINK?ELOOP:ENOTDIR;
			file_unref(next);file_unref(cur);return r;
		}
		file_unref(cur);cur=next;part=sep+1;
	}
	*out=cur;
	return 0;
}

static const char*basename_of(const char*path){
	const char*s=strrchr(path,'/');
	return s?s+1:path;
}

static int own(file*fo,uid_t uid,gid_t gid,mode_t mode,bool policy){
	int r;
	if(!fo||(!policy&&!uid&&!gid))return 0;
	r=file_chown(fo,uid,gid);
	if(r)return r;
	if(fo->type!=FILE_SYMLINK&&(policy||(mode&(S_ISUID|S_ISGID))))
		return file_chmod(fo,mode&07777);
	return 0;
}

static int remove_existing(file*dir,const char*base){
	file*old=NULL;
	int r=file_lookup(dir,&old,base,FILE_READ);
	if(r==ENOENT)return 0;
	if(r)return r;
	if(old->type==FILE_FOLDER){
		file_unref(old);
		return EISDIR;
	}
	r=file_remove(old);
	file_unref(old);
	return r;
}

static void entry_finish(struct cpio_parser*p){
	if(!p->skip){
		if(!p->base||!p->base[0])p->entries++;
		else if(S_ISLNK(p->mode)&&p->target){
			file*fo=NULL;
			int r;
			p->target[p->target_len]=0;
			r=file_symlink(p->dir,&fo,p->base,p->target);
			if(r)log_warn("extract %s failed: %s",p->name,strerror(r));
			else{
				r=own(fo,p->uid,p->gid,p->mode,p->use_fs_config);
				if(r&&p->use_fs_config){p->error=r;(void)file_remove(fo);}
				else p->entries++;
				file_unref(fo);
			}
		}else if(p->cur){
			int r=own(p->cur,p->uid,p->gid,p->mode,p->use_fs_config);
			if(r&&p->use_fs_config){
				p->error=r;
				if(p->cur->type!=FILE_FOLDER)(void)file_remove(p->cur);
			}else p->entries++;
		}
	}
	if(p->cur)file_unref(p->cur);
	if(p->dir)file_unref(p->dir);
	free(p->target);
	p->cur=NULL;
	p->dir=NULL;
	p->target=NULL;
	p->target_len=0;
	p->base=NULL;
	p->skip=false;
}

static void entry_begin(struct cpio_parser*p){
	int r;
	file*fo=NULL;
	const char*name=p->name;
	size_t plen;
	char parent[FILE_PATH_MAX];
	p->base=NULL;
	p->skip=false;
	p->cur=NULL;
	p->dir=NULL;
	p->target=NULL;
	p->target_len=0;
	if(p->use_fs_config&&(r=policy_name(p->name))){p->error=r;p->skip=true;return;}
	while(name[0]=='/')name++;
	if(name[0]=='.'&&name[1]=='/')name+=2;
	if(!name[0]||!strcmp(name,".")){p->skip=true;return;}
	if(p->use_fs_config){
		char path[FILE_PATH_MAX];
		mode_t mode=p->mode;
		if(snprintf(path,sizeof(path),"/%s",name)>=(int)sizeof(path)){p->skip=true;return;}
		fs_config_apply(path,&p->uid,&p->gid,&mode);
		p->mode=mode;
	}
	p->base=basename_of(name);
	plen=p->base-name;
	if(unlikely(plen>=sizeof(parent))){p->skip=true;return;}
	if(p->use_fs_config){
		if((r=policy_parent(p->root,name,&p->dir))){p->error=r;p->skip=true;return;}
	}else if((r=make_parents(p->root,name))){p->skip=true;return;}
	else if(plen==0)p->dir=file_ref(p->root);
	else{
		memcpy(parent,name,plen);
		parent[plen]=0;
		if((r=file_open(p->root,&p->dir,parent,FILE_READ))){
			p->skip=true;
			return;
		}
	}
	if(!p->base[0]||!strcmp(p->base,".")){p->skip=true;return;}
	if(S_ISDIR(p->mode)){
		r=p->use_fs_config?file_lookup(p->dir,&fo,p->base,FILE_READ):
			file_open(p->dir,&fo,p->base,FILE_READ);
		if(!r&&p->use_fs_config&&fo->type==FILE_SYMLINK){
			file_unref(fo);p->error=ELOOP;p->skip=true;return;
		}
		if(r==0&&fo->type!=FILE_FOLDER){
			file_unref(fo);
			fo=NULL;
			r=EISDIR;
		}
		/* A mounted filesystem keeps its own root: the policy covers only what is unpacked. */
		if(r==0&&p->use_fs_config&&fo->fs!=p->dir->fs){
			file_unref(fo);
			p->skip=true;
			return;
		}
		if(r==0){p->cur=fo;r=0;}
		else{
			r=remove_existing(p->dir,p->base);
			if(!r)r=file_create(p->dir,&fo,p->base,FILE_DIR|FILE_READ,
				p->mode&07777);
			if(!r)p->cur=fo;
		}
		if(r){log_warn("create %s failed: %s",p->name,strerror(r));p->skip=true;}
		return;
	}
	if(S_ISLNK(p->mode)){
		if(p->filesize>FILE_PATH_MAX){
			log_warn("symlink %s target too long",p->name);
			p->skip=true;
			return;
		}
		if((r=remove_existing(p->dir,p->base))){
			log_warn("replace %s failed: %s",p->name,strerror(r));
			p->skip=true;
			return;
		}
		p->target=malloc(p->filesize+1);
		if(!p->target)p->skip=true;
		return;
	}
	if(S_ISCHR(p->mode)||S_ISBLK(p->mode)){
		if((r=remove_existing(p->dir,p->base))){
			log_warn("replace %s failed: %s",p->name,strerror(r));
			p->skip=true;
			return;
		}
		r=file_mknod(p->dir,&fo,p->base,
			S_ISCHR(p->mode)?FILE_CHAR:FILE_BLOCK,p->mode&07777,
			makedev(p->rdevmajor,p->rdevminor));
		if(r){log_warn("create %s failed: %s",p->name,strerror(r));p->skip=true;}
		else p->cur=fo;
		return;
	}
	if(!S_ISREG(p->mode)){
		log_warn("skip %s: unsupported mode %o",p->name,p->mode);
		p->skip=true;
		return;
	}
	if((r=remove_existing(p->dir,p->base))){
		log_warn("replace %s failed: %s",p->name,strerror(r));
		p->skip=true;
		return;
	}
	r=file_create(p->dir,&fo,p->base,FILE_RW,p->mode&07777);
	if(r){log_warn("create %s failed: %s",p->name,strerror(r));p->skip=true;}
	else p->cur=fo;
}

static void entry_data(struct cpio_parser*p,const void*data,size_t len){
	if(!len||p->skip||!p->base)return;
	if(S_ISLNK(p->mode)){
		memcpy(p->target+p->target_len,data,len);
		p->target_len+=len;
		return;
	}
	if(!p->cur)return;
	while(len){
		size_t wrote=0;
		int r=file_write(p->cur,data,len,&wrote);
		if(r||!wrote){
			log_warn("write %s failed: %s",p->name,strerror(r?r:EIO));
			p->skip=true;
			return;
		}
		data=(const uint8_t*)data+wrote;
		len-=wrote;
	}
}

cpio_parser*cpio_parser_create(file*root){
	cpio_parser*p;
	if(!root)return NULL;
	p=calloc(1,sizeof(*p));
	if(!p)return NULL;
	p->root=file_ref(root);
	p->state=CPIO_STATE_DONE;
	return p;
}

void cpio_parser_use_fs_config(cpio_parser*p){
	if(p)p->use_fs_config=true;
}

void cpio_parser_destroy(cpio_parser*p){
	if(!p)return;
	if(p->base||p->skip)entry_finish(p);
	file_unref(p->root);
	free(p);
}

int cpio_parser_begin(cpio_parser*p,bool continuous){
	if(!p)return EINVAL;
	if(p->state!=CPIO_STATE_DONE&&p->state!=CPIO_STATE_HEADER)return EBUSY;
	p->state=CPIO_STATE_HEADER;
	p->variant=NULL;
	p->magic_len=0;
	p->header_len=0;
	p->header_size=0;
	p->name_len=p->name_need=0;
	p->pad_left=p->data_left=0;
	p->entries=p->archives=0;
	p->continuous=continuous;
	p->trailer=false;
	p->skip=false;
	p->error=0;
	return 0;
}

bool cpio_parser_complete(const cpio_parser*p){
	return p&&p->archives>0&&p->state==CPIO_STATE_HEADER;
}

int cpio_parser_end(cpio_parser*p,size_t*entries){
	if(!p)return EINVAL;
	if(p->error)return p->error;
	if(p->state!=CPIO_STATE_DONE&&p->state!=CPIO_STATE_HEADER)return EINVAL;
	if(p->state==CPIO_STATE_HEADER&&p->header_len)return EINVAL;
	if(!p->archives)return EINVAL;
	if(entries)*entries=p->entries;
	p->state=CPIO_STATE_DONE;
	return 0;
}

static void entry_start_data(struct cpio_parser*p){
	if(p->filesize){
		p->data_left=p->filesize;
		p->state=CPIO_STATE_DATA;
	}else{
		entry_finish(p);
		p->state=CPIO_STATE_HEADER;
	}
}

static void parser_trailer(struct cpio_parser*p){
	size_t used=p->header_size+p->name_need;
	p->trailer=true;
	p->archives++;
	p->pad_left=pad_align(used,p->variant->format->align)-used;
	if(p->pad_left)p->state=CPIO_STATE_TRAILER;
	else p->state=p->continuous?CPIO_STATE_HEADER:CPIO_STATE_DONE;
}

static int parser_header(struct cpio_parser*p){
	cpio_header fields;
	if(!p->variant->format->decode(p->header,&fields)){
		log_error("cpio: malformed %s header after %zu entries",
			p->variant->name,p->entries);
		return EBADMSG;
	}
	if(!fields.namesize||fields.namesize>FILE_PATH_MAX){
		log_error("cpio: invalid name length %u",fields.namesize);
		return ENAMETOOLONG;
	}
	p->header_len=0;
	p->magic_len=0;
	p->mode=fields.mode;
	p->uid=fields.uid;
	p->gid=fields.gid;
	p->filesize=fields.filesize;
	p->rdevmajor=fields.rdevmajor;
	p->rdevminor=fields.rdevminor;
	p->name_need=fields.namesize;
	p->name_len=0;
	p->state=CPIO_STATE_NAME;
	return 0;
}

int cpio_parser_feed(cpio_parser*p,const void*buff,size_t len,size_t*used){
	const uint8_t*bytes=buff;
	size_t done=0;
	int r;
	if(!p||(!buff&&len))return EINVAL;
	if(used)*used=0;
	while(done<len){
		size_t avail=len-done;
		switch(p->state){
			case CPIO_STATE_HEADER:{
				size_t copy;
				/* Padding between archives is zero; a header never is. */
				if(p->header_len==0&&p->magic_len==0){
					while(avail&&bytes[done]==0){done++;avail--;}
					if(!avail)break;
				}
				if(p->header_len==0){
					copy=CPIO_MAGIC_LEN-p->magic_len;
					if(copy>avail)copy=avail;
					memcpy(p->magic+p->magic_len,bytes+done,copy);
					p->magic_len+=copy;
					done+=copy;
					if(p->magic_len<CPIO_MAGIC_LEN)break;
					if(!(p->variant=cpio_variant_find(p->magic,CPIO_MAGIC_LEN))){
						log_error("cpio: unknown magic %.6s",p->magic);
						return EBADMSG;
					}
					p->header_size=p->variant->format->header_size;
					memcpy(p->header,p->magic,CPIO_MAGIC_LEN);
					p->header_len=CPIO_MAGIC_LEN;
					avail=len-done;
					if(!avail)break;
				}
				copy=p->header_size-p->header_len;
				if(copy>avail)copy=avail;
				memcpy(p->header+p->header_len,bytes+done,copy);
				p->header_len+=copy;
				done+=copy;
				if(p->header_len<p->header_size)break;
				if((r=parser_header(p)))return r;
				break;
			}
			case CPIO_STATE_NAME:{
				size_t copy=p->name_need-p->name_len;
				if(copy>avail)copy=avail;
				memcpy(p->name+p->name_len,bytes+done,copy);
				p->name_len+=copy;
				done+=copy;
				if(p->name_len<p->name_need)break;
				if(p->name[p->name_need-1]!=0){
					log_error("cpio: unterminated entry name");
					return EBADMSG;
				}
				if(p->variant->format->trailer(p->name)){
					parser_trailer(p);
					break;
				}
				entry_begin(p);
				size_t used_name=p->header_size+p->name_need;
				p->pad_left=pad_align(used_name,p->variant->format->align)-used_name;
				p->name_pad=p->pad_left!=0;
				if(p->name_pad)p->state=CPIO_STATE_PAD;
				else entry_start_data(p);
				break;
			}
			case CPIO_STATE_DATA:{
				size_t copy=p->data_left;
				if(copy>avail)copy=avail;
				entry_data(p,bytes+done,copy);
				p->data_left-=copy;
				done+=copy;
				if(p->data_left)break;
				size_t pad=pad_align(p->filesize,p->variant->format->align)-p->filesize;
				p->pad_left=pad;
				if(pad)p->state=CPIO_STATE_PAD;
				else{
					entry_finish(p);
					p->state=CPIO_STATE_HEADER;
				}
				break;
			}
			case CPIO_STATE_PAD:{
				size_t skip=p->pad_left;
				if(skip>avail)skip=avail;
				p->pad_left-=skip;
				done+=skip;
				if(p->pad_left)break;
				if(p->name_pad){
					p->name_pad=false;
					entry_start_data(p);
				}else{
					entry_finish(p);
					p->state=CPIO_STATE_HEADER;
				}
				break;
			}
			case CPIO_STATE_TRAILER:{
				size_t skip=p->pad_left;
				if(skip>avail)skip=avail;
				p->pad_left-=skip;
				done+=skip;
				if(p->pad_left)break;
				p->state=p->continuous?CPIO_STATE_HEADER:CPIO_STATE_DONE;
				break;
			}
			case CPIO_STATE_DONE:
				if(used)*used=done;
				return 0;
		}
		if(p->error)return p->error;
	}
	if(used)*used=done;
	return 0;
}
