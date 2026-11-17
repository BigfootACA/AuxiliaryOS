/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * The VFS side of the VirtIO 9P2000.L client.  Handles are represented by
 * independent server fids, so the flat VFS model never shares file offsets.
 */

#define TAG "9p"
#include"p9-private.h"
#include<assert.h>
#include<fcntl.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/fs/inode.h>

#define P9_VERSION "9P2000.L"
#define P9_GETATTR_BASIC (UINT64_C(0x00000000000003ff))
#define P9_GETATTR_MODE UINT64_C(0x0000000000000001)
#define P9_GETATTR_RDEV UINT64_C(0x0000000000000010)
#define P9_GETATTR_SIZE UINT64_C(0x0000000000000200)
#define P9_SETATTR_SIZE 0x00000008U

static uint32_t p9_min_msize(const p9_super*super){
	return super&&super->msize>=1024?super->msize:P9_MAX_MSIZE;
}

static size_t p9_io_limit(const p9_file*file){
	size_t limit=p9_min_msize(file?file->super:NULL)-24U;
	if(file&&file->iounit)limit=MIN(limit,(size_t)file->iounit);
	return limit;
}

static int p9_alloc_packet(
	p9_super*super,uint8_t type,uint16_t tag,
	uint8_t**request,p9_packet*packet
){
	size_t capacity=p9_min_msize(super);
	if(unlikely(!request||!packet||capacity<64))RET(EINVAL);
	*request=malloc(capacity);
	if(unlikely(!*request))RET(ENOMEM);
	if(unlikely(p9_packet_init(packet,*request,capacity,type,tag)!=0)){
		free(*request),*request=NULL;
		RET(EINVAL);
	}
	return 0;
}

static uint16_t p9_next_tag(p9_transport*transport){
	uint16_t tag=__atomic_fetch_add(&transport->next_tag,1,__ATOMIC_RELAXED);
	if(!tag||tag==P9_NOTAG)tag=__atomic_fetch_add(&transport->next_tag,1,__ATOMIC_RELAXED);
	return tag;
}

static int p9_finish_rpc(
	p9_transport*transport,p9_packet*packet,
	uint8_t*response,size_t capacity,size_t*length
){
	CHKRET(p9_packet_finish(packet));
	return p9_rpc(transport,packet->data,packet->length,response,capacity,length);
}

static int p9_version(p9_super*super){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length,offset=7,version_length;
	const uint8_t*version;
	uint32_t msize;
	int r;
	if(unlikely(!super||!super->transport))RET(EINVAL);
	if((r=p9_alloc_packet(super,P9_TVERSION,P9_NOTAG,&request,&packet))!=0)return r;
	response=malloc(P9_MAX_MSIZE);
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,P9_MAX_MSIZE))==0)r=p9_packet_string(&packet,P9_VERSION);
	if(r==0)r=p9_finish_rpc(super->transport,&packet,response,P9_MAX_MSIZE,&length);
	if(r==0)r=p9_packet_get_u32(response,length,&offset,&msize);
	if(r==0)r=p9_packet_get_string(response,length,&offset,&version,&version_length);
	if(r==0&&(
		msize<1024||version_length!=sizeof(P9_VERSION)-1||
		memcmp(version,P9_VERSION,sizeof(P9_VERSION)-1)
	))r=ENOTSUP;
	if(r==0)super->msize=MIN(msize,(uint32_t)P9_MAX_MSIZE);
	free(response),free(request);
	return r;
}

static int p9_attach(p9_super*super,uint32_t*fid,p9_qid*qid){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length,offset=7;
	uint32_t root;
	int r;
	if(unlikely(!super||!super->transport||!fid||!qid))RET(EINVAL);
	root=p9_alloc_fid(super->transport);
	if(unlikely(root==P9_NOFID))RET(EOVERFLOW);
	if((r=p9_alloc_packet(super,P9_TATTACH,p9_next_tag(super->transport),&request,&packet))!=0)return r;
	response=malloc(P9_MAX_MSIZE);
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,root))==0)r=p9_packet_u32(&packet,P9_NOFID);
	if(r==0)r=p9_packet_string(&packet,"root");
	if(r==0)r=p9_packet_string(&packet,"");
	if(r==0)r=p9_packet_u32(&packet,0);
	if(r==0)r=p9_finish_rpc(super->transport,&packet,response,P9_MAX_MSIZE,&length);
	if(r==0)r=p9_packet_get_qid(response,length,&offset,qid);
	if(r==0)*fid=root;
	free(response),free(request);
	return r;
}

static int p9_clunk(p9_super*super,uint32_t fid){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length;
	int r;
	if(unlikely(!super||!super->transport||fid==P9_NOFID))RET(EINVAL);
	if((r=p9_alloc_packet(super,P9_TCLUNK,p9_next_tag(super->transport),&request,&packet))!=0)return r;
	response=malloc(P9_MAX_MSIZE);
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,fid))==0)
		r=p9_finish_rpc(super->transport,&packet,response,P9_MAX_MSIZE,&length);
	free(response),free(request);
	return r;
}

void p9_file_init_mount_clone(p9_file*file,p9_super*super,uint32_t fid){
	if(!file)return;
	file->super=super,file->fid=fid,file->qid=(p9_qid){0},file->root=false;
}

bool p9_file_owns_fid(const p9_file*file){
	return file&&!file->root&&file->fid!=P9_NOFID;
}

static int p9_walk(
	p9_super*super,uint32_t parent,const char*name,uint32_t*fid,p9_qid*qid
){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length,offset=7;
	uint16_t count;
	uint32_t child;
	int r;
	if(unlikely(!super||!name||!fid||!qid))RET(EINVAL);
	child=p9_alloc_fid(super->transport);
	if(unlikely(child==P9_NOFID))RET(EOVERFLOW);
	if((r=p9_alloc_packet(super,P9_TWALK,p9_next_tag(super->transport),&request,&packet))!=0)return r;
	response=malloc(P9_MAX_MSIZE);
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,parent))==0)r=p9_packet_u32(&packet,child);
	if(r==0)r=p9_packet_u16(&packet,1);
	if(r==0)r=p9_packet_string(&packet,name);
	if(r==0)r=p9_finish_rpc(super->transport,&packet,response,P9_MAX_MSIZE,&length);
	if(r==0)r=p9_packet_get_u16(response,length,&offset,&count);
	if(r==0&&count!=1)r=ENOENT;
	if(r==0)r=p9_packet_get_qid(response,length,&offset,qid);
	if(r==0)*fid=child;
	free(response),free(request);
	return r;
}

static int p9_clone(p9_super*super,uint32_t parent,uint32_t*fid){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length,offset=7;
	uint16_t count;
	uint32_t child;
	int r;
	if(unlikely(!super||!fid))RET(EINVAL);
	child=p9_alloc_fid(super->transport);
	if(unlikely(child==P9_NOFID))RET(EOVERFLOW);
	if((r=p9_alloc_packet(super,P9_TWALK,p9_next_tag(super->transport),&request,&packet))!=0)return r;
	response=malloc(P9_MAX_MSIZE);
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,parent))==0)r=p9_packet_u32(&packet,child);
	if(r==0)r=p9_packet_u16(&packet,0);
	if(r==0)r=p9_finish_rpc(super->transport,&packet,response,P9_MAX_MSIZE,&length);
	if(r==0)r=p9_packet_get_u16(response,length,&offset,&count);
	if(r==0&&count!=0)r=EPROTO;
	if(r==0)*fid=child;
	free(response),free(request);
	return r;
}

static uint32_t p9_open_flags(file_flag flags){
	uint32_t result;
	if(has_bit(flags,FILE_WRITE)&&has_bit(flags,FILE_READ))result=P9_ORDWR;
	else if(has_bit(flags,FILE_WRITE))result=P9_OWRITE;
	else result=P9_OREAD;
	return result;
}

static int p9_open(p9_file*file,file_flag flags){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length,offset=7;
	uint32_t open_flags;
	uint32_t iounit;
	p9_qid qid;
	int r;
	if(unlikely(!file||!file->super))RET(EINVAL);
	open_flags=p9_open_flags(flags);
	if((r=p9_alloc_packet(file->super,P9_TLOPEN,p9_next_tag(file->super->transport),&request,&packet))!=0)return r;
	response=malloc(P9_MAX_MSIZE);
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,file->fid))==0)r=p9_packet_u32(&packet,open_flags);
	if(r==0)r=p9_finish_rpc(file->super->transport,&packet,response,P9_MAX_MSIZE,&length);
	if(r==0)r=p9_packet_get_qid(response,length,&offset,&qid);
	if(r==0)r=p9_packet_get_u32(response,length,&offset,&iounit);
	if(r==0){
		file->qid=qid;
		file->iounit=iounit;
	}
	free(response),free(request);
	return r;
}

static int p9_create_rpc(p9_file*state,const char*name,file_flag flags,mode_t mode){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length,offset=7;
	uint32_t open_flags,iounit;
	p9_qid qid;
	int r;
	if(unlikely(!state||!state->super||!name))RET(EINVAL);
	open_flags=p9_open_flags(flags)|O_CREAT;
	if(has_bit(flags,FILE_EXCL))open_flags|=O_EXCL;
	if(has_bit(flags,FILE_APPEND))open_flags|=O_APPEND;
	if(has_bit(flags,FILE_NONBLOCK))open_flags|=O_NONBLOCK;
	if((r=p9_alloc_packet(state->super,P9_TLCREATE,p9_next_tag(state->super->transport),&request,&packet))!=0)return r;
	response=malloc(p9_min_msize(state->super));
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,state->fid))==0)r=p9_packet_string(&packet,name);
	if(r==0)r=p9_packet_u32(&packet,open_flags);
	if(r==0)r=p9_packet_u32(&packet,S_IFREG|(mode&07777));
	if(r==0)r=p9_packet_u32(&packet,0);
	if(r==0)r=p9_finish_rpc(state->super->transport,&packet,response,p9_min_msize(state->super),&length);
	if(r==0)r=p9_packet_get_qid(response,length,&offset,&qid);
	if(r==0)r=p9_packet_get_u32(response,length,&offset,&iounit);
	if(r==0)state->qid=qid,state->iounit=iounit;
	free(response),free(request);
	return r;
}

static int p9_mkdir_rpc(p9_file*parent,const char*name,mode_t mode,p9_qid*qid){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length,offset=7;
	int r;
	if(unlikely(!parent||!parent->super||!name||!qid))RET(EINVAL);
	if((r=p9_alloc_packet(parent->super,P9_TMKDIR,p9_next_tag(parent->super->transport),&request,&packet))!=0)return r;
	response=malloc(p9_min_msize(parent->super));
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,parent->fid))==0)r=p9_packet_string(&packet,name);
	if(r==0)r=p9_packet_u32(&packet,S_IFDIR|(mode&07777));
	if(r==0)r=p9_packet_u32(&packet,0);
	if(r==0)r=p9_finish_rpc(parent->super->transport,&packet,response,p9_min_msize(parent->super),&length);
	if(r==0)r=p9_packet_get_qid(response,length,&offset,qid);
	free(response),free(request);
	return r;
}

static int p9_mknod_rpc(p9_file*parent,const char*name,mode_t mode,dev_t rdev,p9_qid*qid){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length,offset=7;
	int r;
	if(unlikely(!parent||!parent->super||!name||!qid))RET(EINVAL);
	if((r=p9_alloc_packet(parent->super,P9_TMKNOD,p9_next_tag(parent->super->transport),&request,&packet))!=0)return r;
	response=malloc(p9_min_msize(parent->super));
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,parent->fid))==0)r=p9_packet_string(&packet,name);
	if(r==0)r=p9_packet_u32(&packet,mode);
	if(r==0)r=p9_packet_u32(&packet,major(rdev));
	if(r==0)r=p9_packet_u32(&packet,minor(rdev));
	if(r==0)r=p9_packet_u32(&packet,0);
	if(r==0)r=p9_finish_rpc(parent->super->transport,&packet,response,p9_min_msize(parent->super),&length);
	if(r==0)r=p9_packet_get_qid(response,length,&offset,qid);
	free(response),free(request);
	return r;
}

static int p9_unlinkat_rpc(p9_file*parent,const char*name,bool directory){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length;
	int r;
	if(unlikely(!parent||!parent->super||!name))RET(EINVAL);
	if((r=p9_alloc_packet(parent->super,P9_TUNLINKAT,p9_next_tag(parent->super->transport),&request,&packet))!=0)return r;
	response=malloc(p9_min_msize(parent->super));
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,parent->fid))==0)r=p9_packet_string(&packet,name);
	if(r==0)r=p9_packet_u32(&packet,directory?P9_AT_REMOVEDIR:0);
	if(r==0)r=p9_finish_rpc(parent->super->transport,&packet,response,p9_min_msize(parent->super),&length);
	free(response),free(request);
	return r;
}

static int p9_renameat_rpc(p9_file*old_parent,const char*old_name,p9_file*new_parent,const char*new_name){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length;
	int r;
	if(unlikely(!old_parent||!old_parent->super||!old_name||!new_parent||!new_name))RET(EINVAL);
	if(unlikely(old_parent->super!=new_parent->super))RET(EXDEV);
	if((r=p9_alloc_packet(old_parent->super,P9_TRENAMEAT,p9_next_tag(old_parent->super->transport),&request,&packet))!=0)return r;
	response=malloc(p9_min_msize(old_parent->super));
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,old_parent->fid))==0)r=p9_packet_string(&packet,old_name);
	if(r==0)r=p9_packet_u32(&packet,new_parent->fid);
	if(r==0)r=p9_packet_string(&packet,new_name);
	if(r==0)r=p9_finish_rpc(old_parent->super->transport,&packet,response,p9_min_msize(old_parent->super),&length);
	free(response),free(request);
	return r;
}

static int p9_truncate_rpc(p9_file*state,uint64_t size){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length;
	int r;
	if(unlikely(!state||!state->super))RET(EINVAL);
	if((r=p9_alloc_packet(state->super,P9_TSETATTR,p9_next_tag(state->super->transport),&request,&packet))!=0)return r;
	response=malloc(p9_min_msize(state->super));
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,state->fid))==0)r=p9_packet_u32(&packet,P9_SETATTR_SIZE);
	if(r==0)r=p9_packet_u32(&packet,0);
	if(r==0)r=p9_packet_u32(&packet,0);
	if(r==0)r=p9_packet_u32(&packet,0);
	if(r==0)r=p9_packet_u64(&packet,size);
	for(unsigned i=0;r==0&&i<4;i++)r=p9_packet_u64(&packet,0);
	if(r==0)r=p9_finish_rpc(state->super->transport,&packet,response,p9_min_msize(state->super),&length);
	if(r==0)state->size=size;
	free(response),free(request);
	return r;
}

static int p9_getattr(p9_file*file){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length,offset=7;
	uint64_t mask,size,rdev,ignored64;
	uint32_t mode,ignored32;
	p9_qid qid;
	int r;
	if(unlikely(!file||!file->super))RET(EINVAL);
	if((r=p9_alloc_packet(file->super,P9_TGETATTR,p9_next_tag(file->super->transport),&request,&packet))!=0)return r;
	response=malloc(P9_MAX_MSIZE);
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,file->fid))==0)r=p9_packet_u64(&packet,P9_GETATTR_BASIC);
	if(r==0)r=p9_finish_rpc(file->super->transport,&packet,response,P9_MAX_MSIZE,&length);
	if(r==0)r=p9_packet_get_u64(response,length,&offset,&mask);
	if(r==0)r=p9_packet_get_qid(response,length,&offset,&qid);
	if(r==0)r=p9_packet_get_u32(response,length,&offset,&mode);
	if(r==0)r=p9_packet_get_u32(response,length,&offset,&ignored32);
	if(r==0)r=p9_packet_get_u32(response,length,&offset,&ignored32);
	if(r==0)r=p9_packet_get_u64(response,length,&offset,&ignored64);
	if(r==0)r=p9_packet_get_u64(response,length,&offset,&rdev);
	if(r==0)r=p9_packet_get_u64(response,length,&offset,&size);
	if(r==0){
		file->qid=qid;
		file->mode=mask&P9_GETATTR_MODE?mode:
			qid.type&P9_QTDIR?S_IFDIR:qid.type&P9_QTSYMLINK?S_IFLNK:S_IFREG;
		if(mask&P9_GETATTR_RDEV)file->rdev=(dev_t)rdev;
		if(mask&P9_GETATTR_SIZE)file->size=size;
	}
	free(response),free(request);
	return r;
}

static file_type p9_file_type(const p9_file*state){
	if(state->qid.type&P9_QTDIR||S_ISDIR(state->mode))return FILE_FOLDER;
	if(state->qid.type&P9_QTSYMLINK||S_ISLNK(state->mode))return FILE_SYMLINK;
	if(S_ISCHR(state->mode))return FILE_CHAR;
	if(S_ISBLK(state->mode))return FILE_BLOCK;
	if(S_ISSOCK(state->mode))return FILE_SOCKET;
	return FILE_NORMAL;
}

static int p9_read(p9_file*file,off_t position,void*buffer,size_t count,size_t*done){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length,offset=7,received;
	uint32_t amount;
	int r;
	if(done)*done=0;
	if(unlikely(!file||(!buffer&&count)||!done))RET(EINVAL);
	amount=(uint32_t)MIN(count,p9_io_limit(file));
	if((r=p9_alloc_packet(file->super,P9_TREAD,p9_next_tag(file->super->transport),&request,&packet))!=0)return r;
	response=malloc(p9_min_msize(file->super));
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,file->fid))==0)r=p9_packet_u64(&packet,(uint64_t)position);
	if(r==0)r=p9_packet_u32(&packet,amount);
	if(r==0)r=p9_finish_rpc(file->super->transport,&packet,response,p9_min_msize(file->super),&length);
	if(r==0)r=p9_packet_get_u32(response,length,&offset,&amount);
	if(r==0&&amount>count)r=EOVERFLOW;
	if(r==0&&amount>length-offset)r=EPROTO;
	if(r==0){
		received=amount;
		memcpy(buffer,response+offset,received);
		*done=received;
	}
	free(response),free(request);
	return r;
}

static int p9_write(p9_file*file,off_t position,const void*buffer,size_t count,size_t*done){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length,offset=7;
	uint32_t amount;
	int r;
	if(done)*done=0;
	if(unlikely(!file||(!buffer&&count)||!done))RET(EINVAL);
	amount=(uint32_t)MIN(count,p9_io_limit(file));
	if((r=p9_alloc_packet(file->super,P9_TWRITE,p9_next_tag(file->super->transport),&request,&packet))!=0)return r;
	response=malloc(p9_min_msize(file->super));
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,file->fid))==0)r=p9_packet_u64(&packet,(uint64_t)position);
	if(r==0)r=p9_packet_u32(&packet,amount);
	if(r==0)r=p9_packet_append(&packet,buffer,amount);
	if(r==0)r=p9_finish_rpc(file->super->transport,&packet,response,p9_min_msize(file->super),&length);
	if(r==0)r=p9_packet_get_u32(response,length,&offset,&amount);
	if(r==0&&amount>count)r=EOVERFLOW;
	if(r==0)*done=amount;
	free(response),free(request);
	return r;
}

static int p9_symlink_rpc(p9_file*parent,const char*name,const char*target){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length,offset=7;
	p9_qid qid;
	int r;
	if(unlikely(!parent||!parent->super||!name||!target))RET(EINVAL);
	if((r=p9_alloc_packet(parent->super,P9_TSYMLINK,p9_next_tag(parent->super->transport),&request,&packet))!=0)return r;
	response=malloc(p9_min_msize(parent->super));
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,parent->fid))==0)r=p9_packet_string(&packet,name);
	if(r==0)r=p9_packet_string(&packet,target);
	if(r==0)r=p9_packet_u32(&packet,0);
	if(r==0)r=p9_finish_rpc(parent->super->transport,&packet,response,p9_min_msize(parent->super),&length);
	if(r==0)r=p9_packet_get_qid(response,length,&offset,&qid);
	free(response),free(request);
	return r;
}

static int p9_readlink_rpc(p9_file*state,char*target,size_t capacity,size_t*used){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	const uint8_t*value;
	size_t length,offset=7,value_length,copy;
	int r;
	if(used)*used=0;
	if(unlikely(!state||!state->super||!target||!capacity))RET(EINVAL);
	if((r=p9_alloc_packet(state->super,P9_TREADLINK,p9_next_tag(state->super->transport),&request,&packet))!=0)return r;
	response=malloc(p9_min_msize(state->super));
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,state->fid))==0)
		r=p9_finish_rpc(state->super->transport,&packet,response,p9_min_msize(state->super),&length);
	if(r==0)r=p9_packet_get_string(response,length,&offset,&value,&value_length);
	if(r==0){
		copy=MIN(capacity,value_length);
		memcpy(target,value,copy);
		if(used)*used=copy;
	}
	free(response),free(request);
	return r;
}

static int p9_readdir_one(p9_file*file,char*name,size_t length,file_dirent_info*info){
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t response_length,offset=7,name_length,record_end;
	uint32_t bytes;
	uint64_t next_offset;
	p9_qid qid;
	uint8_t type;
	const uint8_t*text;
	int r;
	if((r=p9_alloc_packet(file->super,P9_TREADDIR,p9_next_tag(file->super->transport),&request,&packet))!=0)return r;
	response=malloc(p9_min_msize(file->super));
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,file->fid))==0)r=p9_packet_u64(&packet,file->dir_offset);
	if(r==0)r=p9_packet_u32(&packet,(uint32_t)p9_io_limit(file));
	if(r==0)r=p9_finish_rpc(file->super->transport,&packet,response,p9_min_msize(file->super),&response_length);
	if(r==0)r=p9_packet_get_u32(response,response_length,&offset,&bytes);
	if(r==0&&bytes>response_length-offset)r=EPROTO;
	if(r==0&&!bytes)r=ENOENT;
	if(r==0){
		record_end=offset+(size_t)bytes;
		r=p9_packet_get_qid(response,record_end,&offset,&qid);
	}
	if(r==0)r=p9_packet_get_u64(response,record_end,&offset,&next_offset);
	if(r==0)r=p9_packet_get_u8(response,record_end,&offset,&type);
	if(r==0)r=p9_packet_get_string(response,record_end,&offset,&text,&name_length);
	if(r==0&&name_length>=length)r=ENAMETOOLONG;
	if(r==0){
		memcpy(name,text,name_length),name[name_length]=0;
		info->ino=qid.path;
		switch(type){
			case FILE_DT_FIFO:case FILE_DT_CHR:case FILE_DT_DIR:case FILE_DT_BLK:
			case FILE_DT_REG:case FILE_DT_LNK:case FILE_DT_SOCK:info->type=type;break;
			default:info->type=FILE_DT_UNKNOWN;break;
		}
		file->dir_offset=next_offset;
	}
	free(response),free(request);
	return r;
}

static int p9_mount(filesystem*fs,file*root){
	p9_super*super=fs?fs->userdata:NULL;
	p9_file*state;
	p9_qid qid;
	int r;
	if(unlikely(!fs||!root))RET(EINVAL);
	if(super){
		state=zalloc(sizeof(*state));
		if(unlikely(!state))RET(ENOMEM);
		p9_file_init_mount_clone(state,super,P9_NOFID);
		if((r=p9_clone(super,super->root_fid,&state->fid))!=0){free(state);return r;}
		state->qid.type=P9_QTDIR;
		if((r=p9_open(state,FILE_READ))!=0){
			(void)p9_clunk(super,state->fid);
			free(state);
			return r;
		}
		(void)p9_getattr(state);
		root->userdata=state,root->type=FILE_FOLDER,root->mode=0555,root->ino=state->qid.path;
		return 0;
	}
	super=zalloc(sizeof(*super));
	if(unlikely(!super))RET(ENOMEM);
	mutex_init(&super->rename_lock,"9p-rename");
	super->transport=p9_transport_find(fs->source_name);
	if(unlikely(!super->transport)){free(super);RET(ENODEV);}
	if((r=p9_version(super))!=0)goto fail;
	if((r=p9_attach(super,&super->root_fid,&qid))!=0)goto fail;
	state=zalloc(sizeof(*state));
	if(unlikely(!state)){r=ENOMEM;goto fail_root;}
	state->super=super,state->fid=super->root_fid,state->qid=qid,state->root=true;
	if((r=p9_open(state,FILE_READ))!=0){free(state);goto fail_root;}
	fs->userdata=super;
	root->userdata=state,root->type=FILE_FOLDER,root->mode=0555,root->ino=qid.path;
	return 0;
fail_root:
	(void)p9_clunk(super,super->root_fid);
fail:
	p9_transport_put(super->transport),free(super);
	return r;
}

static int p9_umount(filesystem*fs){
	p9_super*super=fs?fs->userdata:NULL;
	if(unlikely(!super))RET(EINVAL);
	fs->userdata=NULL;
	(void)p9_clunk(super,super->root_fid);
	p9_transport_put(super->transport);
	free(super);
	return 0;
}

static int p9_open_file(file*parent,file**out,const char*name,file_flag flags){
	p9_file*source=parent?parent->userdata:NULL,*state;
	file*child;
	file_type type;
	p9_qid qid={0};
	uint32_t fid=P9_NOFID;
	int r;
	if(unlikely(!parent||!out||!name||!source))RET(EINVAL);
	if(!(source->qid.type&P9_QTDIR))RET(ENOTDIR);
	if((r=p9_walk(source->super,source->fid,name,&fid,&qid))!=0)return r;
	state=zalloc(sizeof(*state));
	if(unlikely(!state)){(void)p9_clunk(source->super,fid);RET(ENOMEM);}
	state->super=source->super,state->fid=fid,state->qid=qid;
	if((r=p9_getattr(state))!=0)goto fail;
	type=p9_file_type(state);
	if((type==FILE_NORMAL||type==FILE_FOLDER)&&(r=p9_open(state,flags))!=0)goto fail;
	if(unlikely(!(child=file_new_child(parent,name,type)))){
		r=ENOMEM;
		goto fail;
	}
	child->userdata=state,child->mode=state->mode&07777,child->rdev=state->rdev,child->ino=qid.path;
	*out=child;
	return 0;
fail:
	(void)p9_clunk(source->super,fid),free(state);
	return r;
}

static int p9_create_directory(file*parent,file**out,const char*name,mode_t mode){
	p9_file*source=parent?parent->userdata:NULL,*state=NULL;
	p9_qid created={0};
	file*child=NULL;
	int r;
	if(unlikely(!source||!out||!name))RET(EINVAL);
	if(!(source->qid.type&P9_QTDIR))RET(ENOTDIR);
	if(unlikely(!(state=zalloc(sizeof(*state)))))RET(ENOMEM);
	state->super=source->super,state->fid=P9_NOFID;
	if(unlikely(!(child=file_new_child(parent,name,FILE_FOLDER)))){
		free(state);
		RET(ENOMEM);
	}
	if((r=p9_mkdir_rpc(source,name,mode,&created))!=0)goto fail;
	if(unlikely(!(created.type&P9_QTDIR))){r=EPROTO;goto fail;}
	if((r=p9_walk(source->super,source->fid,name,&state->fid,&state->qid))!=0)goto fail;
	if(unlikely(!(state->qid.type&P9_QTDIR)||state->qid.path!=created.path)){r=EPROTO;goto fail;}
	if((r=p9_open(state,FILE_READ))!=0)goto fail;
	state->size=0;
	child->userdata=state,child->mode=mode&07777,child->ino=state->qid.path;
	*out=child;
	return 0;
fail:
	if(state->fid!=P9_NOFID)(void)p9_clunk(source->super,state->fid);
	file_unref(child);
	free(state);
	return r;
}

static int p9_create_file(file*parent,file**out,const char*name,file_flag flags,mode_t mode){
	p9_file*source=parent?parent->userdata:NULL,*state=NULL;
	file*child=NULL;
	int r;
	if(unlikely(!source||!out||!name))RET(EINVAL);
	if(!(source->qid.type&P9_QTDIR))RET(ENOTDIR);
	if(has_bit(flags,FILE_DIR))return p9_create_directory(parent,out,name,mode);
	if(unlikely(!(state=zalloc(sizeof(*state)))))RET(ENOMEM);
	state->super=source->super,state->fid=P9_NOFID;
	if(unlikely(!(child=file_new_child(parent,name,FILE_NORMAL)))){
		free(state);
		RET(ENOMEM);
	}
	if((r=p9_clone(source->super,source->fid,&state->fid))!=0)goto fail;
	if((r=p9_create_rpc(state,name,flags,mode))!=0)goto fail;
	state->size=0;
	child->userdata=state,child->mode=mode&07777,child->ino=state->qid.path;
	*out=child;
	return 0;
fail:
	if(state->fid!=P9_NOFID)(void)p9_clunk(source->super,state->fid);
	file_unref(child);
	free(state);
	return r;
}

static int p9_mknod_file(file*parent,file**out,const char*name,file_type type,mode_t mode,dev_t rdev){
	p9_file*source=parent?parent->userdata:NULL,*state=NULL;
	p9_qid created={0};
	file*child=NULL;
	mode_t disk_mode;
	int r;
	if(unlikely(!source||!out||!name))RET(EINVAL);
	if(!(source->qid.type&P9_QTDIR))RET(ENOTDIR);
	switch(type){
		case FILE_CHAR:disk_mode=S_IFCHR;break;
		case FILE_BLOCK:disk_mode=S_IFBLK;break;
		case FILE_SOCKET:disk_mode=S_IFSOCK;break;
		default:RET(EINVAL);
	}
	disk_mode|=mode&07777;
	if(unlikely(!(state=zalloc(sizeof(*state)))))RET(ENOMEM);
	state->super=source->super,state->fid=P9_NOFID,state->mode=disk_mode,state->rdev=rdev;
	if(unlikely(!(child=file_new_child(parent,name,type)))){
		free(state);
		RET(ENOMEM);
	}
	if((r=p9_mknod_rpc(source,name,disk_mode,rdev,&created))!=0)goto fail;
	if((r=p9_walk(source->super,source->fid,name,&state->fid,&state->qid))!=0)goto fail;
	if(unlikely(state->qid.path!=created.path)){r=EPROTO;goto fail;}
	child->userdata=state,child->mode=mode&07777,child->rdev=rdev,child->ino=state->qid.path;
	*out=child;
	return 0;
fail:
	if(state->fid!=P9_NOFID)(void)p9_clunk(source->super,state->fid);
	file_unref(child);
	free(state);
	return r;
}

static int p9_close(file*fo){
	p9_file*state=fo?fo->userdata:NULL;
	if(!fo)return EINVAL;
	fo->userdata=NULL;
	if(!state)return 0;
	if(p9_file_owns_fid(state))(void)p9_clunk(state->super,state->fid);
	free(state);
	return 0;
}

static int p9_remove(file*fo){
	p9_file*state=fo?fo->userdata:NULL;
	p9_file*parent;
	int r;
	if(unlikely(!fo||!state))RET(EINVAL);
	if(unlikely(state->root))RET(EBUSY);
	CHKRET(mutex_lock(&state->super->rename_lock));
	parent=fo->parent?fo->parent->userdata:NULL;
	if(unlikely(!parent))r=EINVAL;
	else if(unlikely(state->super!=parent->super))r=EXDEV;
	else r=p9_unlinkat_rpc(parent,fo->name,fo->type==FILE_FOLDER);
	mutex_unlock(&state->super->rename_lock);
	return r;
}

static int p9_rename_file(file*fo,file*folder,const char*name,file*target,unsigned flags){
	p9_file*state=fo?fo->userdata:NULL,*old_parent,*new_parent;
	file*old_parent_file=NULL;
	int r;
	(void)target;
	if(flags&FILE_RENAME_NOREPLACE)RET(ENOTSUP);
	if(flags)RET(EINVAL);
	if(unlikely(!fo||!folder||!name||!state))RET(EINVAL);
	if(unlikely(state->root))RET(EBUSY);
	if(target&&(r=file_rename_target_check(folder,target))!=0)RET(r);
	CHKRET(mutex_lock(&state->super->rename_lock));
	old_parent=fo->parent?fo->parent->userdata:NULL;
	new_parent=folder->userdata;
	if(unlikely(!old_parent||!new_parent))r=EINVAL;
	else if(unlikely(state->super!=old_parent->super||state->super!=new_parent->super))r=EXDEV;
	else if((r=p9_renameat_rpc(old_parent,fo->name,new_parent,name))==0){
		if(fo->parent!=folder){
			old_parent_file=fo->parent;
			fo->parent=file_ref(folder);
		}
		strlcpy(fo->name,name,sizeof(fo->name));
	}
	mutex_unlock(&state->super->rename_lock);
	if(old_parent_file)file_unref(old_parent_file);
	return r;
}

#ifdef CONFIG_FULL_SELFTEST
int p9_test_rename_flags(unsigned flags){
	p9_super super={0};
	p9_file state={.super=&super},parent={.super=&super};
	file source={.userdata=&state},folder={.userdata=&parent};
	return p9_rename_file(&source,&folder,"test",NULL,flags);
}
#endif

static int p9_move_file(file*fo,file*folder){
	if(unlikely(!fo))RET(EINVAL);
	return p9_rename_file(fo,folder,fo->name,NULL,0);
}

static int p9_read_file(
	file*fo,void*buffer,size_t count,size_t*done,off_t*pos
){
	p9_file*state=fo?fo->userdata:NULL;
	off_t off=file_io_offset(fo,pos);
	int r;
	if(unlikely(!state))RET(EBADF);
	r=p9_read(state,off,buffer,count,done);
	if(!r&&*done)file_io_advance(fo,pos,*done);
	return r;
}

static int p9_write_file(
	file*fo,const void*buffer,size_t count,size_t*done,off_t*pos
){
	p9_file*state=fo?fo->userdata:NULL;
	off_t off=file_io_offset(fo,pos);
	int r;
	if(unlikely(!state))RET(EBADF);
	r=p9_write(state,off,buffer,count,done);
	if(!r&&*done)file_io_advance(fo,pos,*done);
	return r;
}

static int p9_truncate_file(file*fo,uint64_t size){
	p9_file*state=fo?fo->userdata:NULL;
	if(unlikely(!state))RET(EBADF);
	if(unlikely(fo->type!=FILE_NORMAL))RET(EINVAL);
	return p9_truncate_rpc(state,size);
}

static int p9_readdir(file*fo,size_t index,char*name,size_t length,file_dirent_info*info){
	p9_file*state=fo?fo->userdata:NULL;
	int r;
	if(unlikely(!state||!(state->qid.type&P9_QTDIR)))RET(ENOTDIR);
	if(index==0||index<state->dir_index){
		state->dir_index=0,state->dir_offset=0;
	}
	while(state->dir_index<=index){
		r=p9_readdir_one(state,name,length,info);
		if(r)return r;
		state->dir_index++;
	}
	return 0;
}

static int p9_symlink_file(file*parent,file**out,const char*name,const char*target){
	p9_file*source=parent?parent->userdata:NULL,*state=NULL;
	uint32_t fid=P9_NOFID;
	p9_qid qid={0};
	file*child=NULL;
	int r;
	if(unlikely(!source||!out||!name||!target))RET(EINVAL);
	if(!(source->qid.type&P9_QTDIR))RET(ENOTDIR);
	if(unlikely(!(state=zalloc(sizeof(*state)))))RET(ENOMEM);
	if(unlikely(!(child=file_new_child(parent,name,FILE_SYMLINK)))){
		free(state);
		RET(ENOMEM);
	}
	if((r=p9_symlink_rpc(source,name,target))!=0)goto fail;
	if((r=p9_walk(source->super,source->fid,name,&fid,&qid))!=0)goto fail;
	if(unlikely(!(qid.type&P9_QTSYMLINK))){
		r=EPROTO;
		goto fail;
	}
	state->super=source->super,state->fid=fid,state->qid=qid;
	child->userdata=state,child->mode=0777,child->ino=qid.path;
	*out=child;
	return 0;
fail:
	if(fid!=P9_NOFID)(void)p9_clunk(source->super,fid);
	file_unref(child);
	free(state);
	return r;
}

static int p9_readlink_file(file*fo,char*target,size_t length,size_t*used){
	p9_file*state=fo?fo->userdata:NULL;
	if(unlikely(!state||fo->type!=FILE_SYMLINK))RET(EINVAL);
	return p9_readlink_rpc(state,target,length,used);
}

static int p9_size(file*fo,size_t*out){
	p9_file*state=fo?fo->userdata:NULL;
	if(unlikely(!state||!out))RET(EINVAL);
	if((fo->type==FILE_FOLDER)||(p9_getattr(state)!=0)){
		*out=fo->type==FILE_FOLDER?0:(size_t)state->size;
		return 0;
	}
	*out=state->size>SIZE_MAX?SIZE_MAX:(size_t)state->size;
	return 0;
}

static int p9_size64(file*fo,uint64_t*out){
	p9_file*state=fo?fo->userdata:NULL;
	if(unlikely(!state||!out))RET(EINVAL);
	if((fo->type==FILE_FOLDER)||(p9_getattr(state)!=0)){
		*out=fo->type==FILE_FOLDER?0:state->size;
		return 0;
	}
	*out=state->size;
	return 0;
}

static int p9_check_pos(file*fo,off_t pos){
	(void)fo;
	return pos<0?EINVAL:0;
}

static void p9_statfs_fallback(struct statfs*st){
	memzero(st,sizeof(*st));
	st->f_type=0x01021997;
	st->f_bsize=4096;
	st->f_frsize=4096;
	st->f_namelen=P9_MAX_NAME;
}

static int p9_statfs(filesystem*fs,struct statfs*st){
	p9_super*super=fs?fs->userdata:NULL;
	uint8_t*request=NULL,*response=NULL;
	p9_packet packet;
	size_t length,offset=7;
	uint64_t blocks,bfree,bavail,files,ffree,fsid;
	uint32_t type,bsize,namelen;
	int r;
	if(unlikely(!super||!st))RET(EINVAL);
	if((r=p9_alloc_packet(super,P9_TSTATFS,p9_next_tag(super->transport),&request,&packet))!=0)return r;
	response=malloc(p9_min_msize(super));
	if(unlikely(!response)){free(request);RET(ENOMEM);}
	if((r=p9_packet_u32(&packet,super->root_fid))==0)
		r=p9_finish_rpc(super->transport,&packet,response,p9_min_msize(super),&length);
	if(r==ENOSYS){
		p9_statfs_fallback(st);
		r=0;
		goto done;
	}
	if(r==0)r=p9_packet_get_u32(response,length,&offset,&type);
	if(r==0)r=p9_packet_get_u32(response,length,&offset,&bsize);
	if(r==0)r=p9_packet_get_u64(response,length,&offset,&blocks);
	if(r==0)r=p9_packet_get_u64(response,length,&offset,&bfree);
	if(r==0)r=p9_packet_get_u64(response,length,&offset,&bavail);
	if(r==0)r=p9_packet_get_u64(response,length,&offset,&files);
	if(r==0)r=p9_packet_get_u64(response,length,&offset,&ffree);
	if(r==0)r=p9_packet_get_u64(response,length,&offset,&fsid);
	if(r==0)r=p9_packet_get_u32(response,length,&offset,&namelen);
	if(r==0){
		memzero(st,sizeof(*st));
		st->f_type=type;
		st->f_bsize=bsize;
		st->f_frsize=bsize;
		st->f_blocks=blocks;
		st->f_bfree=bfree;
		st->f_bavail=bavail;
		st->f_files=files;
		st->f_ffree=ffree;
		st->f_fsid.__val[0]=(int32_t)(uint32_t)fsid;
		st->f_fsid.__val[1]=(int32_t)(uint32_t)(fsid>>32);
		st->f_namelen=namelen;
	}
done:
	free(response),free(request);
	return r;
}

static bool p9_d_revalidate(file*parent,struct inode*node,uint64_t time){
	(void)parent;(void)node;(void)time;
	return false;
}

static int p9_open_inode(file*parent,file**out,const char*name,struct inode*node,file_flag flags){
	(void)node;
	return p9_open_file(parent,out,name,flags);
}

static fs_driver p9_driver={
	.fs_open_inode=p9_open_inode,.fs_d_revalidate=p9_d_revalidate,
	.name="9p",
	.sign=0x9f,
	.requires_device=true,
	.fs_mount=p9_mount,
	.fs_umount=p9_umount,
	.fs_statfs=p9_statfs,
	.fs_open=p9_open_file,
	.fs_create=p9_create_file,
	.fs_mknod=p9_mknod_file,
	.fs_close=p9_close,
	.fs_remove=p9_remove,
	.fs_move=p9_move_file,
	.fs_rename=p9_rename_file,
	.fs_read=p9_read_file,
	.fs_write=p9_write_file,
	.fs_truncate=p9_truncate_file,
	.fs_readdir=p9_readdir,
	.fs_symlink=p9_symlink_file,
	.fs_readlink=p9_readlink_file,
	.fs_check_pos=p9_check_pos,
	.fs_get_size=p9_size,.fs_get_size64=p9_size64,
};

REGISTER_FILESYSTEM_DRIVER(p9_driver);
