/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * VirtIO-FS VFS client, adapted from Linux FUSE request semantics.
 */

#define TAG "virtio-fs"
#include"virtio-fs-private.h"
#include<assert.h>
#include<fcntl.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>

#define VIRTIO_FS_SUPER_MAGIC 0x65735546U
#define VIRTIO_FS_DIRECTORY_BUFFER 8192U

static int virtio_fs_call(
	virtio_fs_super*super,uint32_t opcode,uint64_t nodeid,
	const void*payload,size_t payload_length,const void*tail,size_t tail_length,
	void*response,size_t response_capacity,size_t*response_length
){
	fuse_in_header*header;
	uint8_t*request;
	size_t request_length;
	int r;
	if(unlikely(!super||(!payload&&payload_length)||(!tail&&tail_length)))RET(EINVAL);
	if(unlikely(payload_length>SIZE_MAX-tail_length||
		sizeof(*header)>SIZE_MAX-payload_length-tail_length))RET(EOVERFLOW);
	request_length=sizeof(*header)+payload_length+tail_length;
	if(unlikely(request_length>VIRTIO_FS_MAX_REQUEST||request_length>UINT32_MAX))RET(E2BIG);
	if(unlikely(!(request=zalloc(request_length))))RET(ENOMEM);
	header=(fuse_in_header*)request;
	header->len=(uint32_t)request_length;
	header->opcode=opcode;
	header->unique=virtio_fs_next_unique(super);
	header->nodeid=nodeid;
	if(payload_length)memcpy(request+sizeof(*header),payload,payload_length);
	if(tail_length)memcpy(request+sizeof(*header)+payload_length,tail,tail_length);
	r=virtio_fs_rpc(
		super,request,request_length,response,response_capacity,response_length
	);
	free(request);
	return r;
}

static int virtio_fs_call_no_reply(
	virtio_fs_super*super,uint32_t opcode,uint64_t nodeid,
	const void*payload,size_t payload_length
){
	fuse_in_header*header;
	uint8_t*request;
	size_t request_length;
	int r;
	if(unlikely(!super||(!payload&&payload_length)))RET(EINVAL);
	if(unlikely(payload_length>SIZE_MAX-sizeof(*header)))RET(EOVERFLOW);
	request_length=sizeof(*header)+payload_length;
	if(unlikely(request_length>VIRTIO_FS_MAX_REQUEST||request_length>UINT32_MAX))RET(E2BIG);
	if(unlikely(!(request=zalloc(request_length))))RET(ENOMEM);
	header=(fuse_in_header*)request;
	header->len=(uint32_t)request_length;
	header->opcode=opcode;
	header->unique=virtio_fs_next_unique(super);
	header->nodeid=nodeid;
	if(payload_length)memcpy(request+sizeof(*header),payload,payload_length);
	r=virtio_fs_rpc_no_reply(super,request,request_length);
	free(request);
	return r;
}

static int virtio_fs_init_connection(virtio_fs_super*super){
	struct{
		fuse_out_header header;
		fuse_init_out body;
	}response={0};
	struct{
		uint32_t major;
		uint32_t minor;
		uint32_t max_readahead;
		uint32_t flags;
	}request={
		.major=FUSE_KERNEL_VERSION,
		.minor=FUSE_KERNEL_MINOR_VERSION,
		.max_readahead=VIRTIO_FS_MAX_READ,
		.flags=FUSE_ASYNC_READ|FUSE_BIG_WRITES|FUSE_MAX_PAGES,
	};
	size_t length;
	int r;
	if((r=virtio_fs_call(
		super,FUSE_INIT,0,&request,sizeof(request),NULL,0,
		&response,sizeof(response),&length
	))!=0)return r;
	if(unlikely(length<sizeof(response.header)+offsetof(fuse_init_out,time_gran)))RET(EPROTO);
	if(unlikely(response.body.major!=FUSE_KERNEL_VERSION))RET(ENOTSUP);
	if(unlikely(response.body.minor<9U))RET(ENOTSUP);
	super->max_write=response.body.max_write;
	if(!super->max_write)super->max_write=4096U;
	super->max_write=MIN(
		super->max_write,
		(uint32_t)(VIRTIO_FS_MAX_REQUEST-sizeof(fuse_in_header)-sizeof(fuse_write_in))
	);
	super->max_readahead=MIN((uint64_t)response.body.max_readahead,(uint64_t)VIRTIO_FS_MAX_READ);
	return 0;
}

static int virtio_fs_getattr(
	virtio_fs_super*super,uint64_t nodeid,fuse_attr*attr
){
	struct{
		fuse_out_header header;
		fuse_attr_out body;
	}response;
	fuse_getattr_in request={0};
	size_t length;
	int r;
	if(unlikely(!attr))RET(EINVAL);
	if((r=virtio_fs_call(
		super,FUSE_GETATTR,nodeid,&request,sizeof(request),NULL,0,
		&response,sizeof(response),&length
	))!=0)return r;
	if(unlikely(length<sizeof(response)))RET(EPROTO);
	*attr=response.body.attr;
	return 0;
}

static int virtio_fs_lookup(
	virtio_fs_super*super,uint64_t parent,const char*name,fuse_entry_out*entry
){
	struct{
		fuse_out_header header;
		fuse_entry_out body;
	}response;
	size_t length,name_length;
	int r;
	if(unlikely(!name||!name[0]||!entry))RET(EINVAL);
	name_length=strlen(name)+1U;
	if((r=virtio_fs_call(
		super,FUSE_LOOKUP,parent,NULL,0,name,name_length,
		&response,sizeof(response),&length
	))!=0)return r;
	if(unlikely(length<sizeof(response)||!response.body.nodeid))RET(EPROTO);
	*entry=response.body;
	return 0;
}

static uint32_t virtio_fs_open_flags(file_flag flags){
	uint32_t open_flags;
	if(has_bit(flags,FILE_READ)&&has_bit(flags,FILE_WRITE))open_flags=O_RDWR;
	else if(has_bit(flags,FILE_WRITE))open_flags=O_WRONLY;
	else open_flags=O_RDONLY;
	if(has_bit(flags,FILE_APPEND))open_flags|=O_APPEND;
	return open_flags;
}

static int virtio_fs_open_node(virtio_fs_file*state,file_flag flags){
	struct{
		fuse_out_header header;
		fuse_open_out body;
	}response;
	fuse_open_in request={.flags=virtio_fs_open_flags(flags)};
	uint32_t opcode=state->directory?FUSE_OPENDIR:FUSE_OPEN;
	size_t length;
	int r;
	if((r=virtio_fs_call(
		state->super,opcode,state->nodeid,&request,sizeof(request),NULL,0,
		&response,sizeof(response),&length
	))!=0)return r;
	if(unlikely(length<sizeof(response)))RET(EPROTO);
	state->fh=response.body.fh;
	return 0;
}

static int virtio_fs_release_node(virtio_fs_file*state){
	fuse_out_header response;
	fuse_release_in request={.fh=state->fh};
	size_t length;
	uint32_t opcode=state->directory?FUSE_RELEASEDIR:FUSE_RELEASE;
	int r;
	if((r=virtio_fs_call(
		state->super,opcode,state->nodeid,&request,sizeof(request),NULL,0,
		&response,sizeof(response),&length
	))!=0)return r;
	return length==sizeof(response)?0:EPROTO;
}

static int virtio_fs_forget_node(virtio_fs_super*super,uint64_t nodeid){
	fuse_forget_in request={.nlookup=1};
	return virtio_fs_call_no_reply(super,FUSE_FORGET,nodeid,&request,sizeof(request));
}

static int virtio_fs_destroy_connection(virtio_fs_super*super){
	fuse_out_header response;
	size_t length;
	int r;
	if((r=virtio_fs_call(
		super,FUSE_DESTROY,0,NULL,0,NULL,0,
		&response,sizeof(response),&length
	))!=0)return r;
	return length==sizeof(response)?0:EPROTO;
}

static file_type virtio_fs_file_type(uint32_t mode){
	switch(mode&S_IFMT){
		case S_IFDIR:return FILE_FOLDER;
		case S_IFLNK:return FILE_SYMLINK;
		case S_IFCHR:return FILE_CHAR;
		case S_IFBLK:return FILE_BLOCK;
		case S_IFSOCK:return FILE_SOCKET;
		default:return FILE_NORMAL;
	}
}

static void virtio_fs_apply_attr(file*fo,virtio_fs_file*state,const fuse_attr*attr){
	state->mode=attr->mode;
	state->size=attr->size;
	state->directory=S_ISDIR(attr->mode);
	fo->type=virtio_fs_file_type(attr->mode);
	fo->mode=(mode_t)attr->mode;
	fo->ino=attr->ino?:state->nodeid;
	fo->rdev=(dev_t)attr->rdev;
}

static int virtio_fs_make_root(
	virtio_fs_super*super,file*root
){
	virtio_fs_file*state;
	fuse_attr attr;
	int r;
	if(unlikely(!(state=zalloc(sizeof(*state)))))RET(ENOMEM);
	state->super=super;
	state->nodeid=FUSE_ROOT_ID;
	state->root=true;
	state->directory=true;
	if((r=virtio_fs_getattr(super,FUSE_ROOT_ID,&attr))!=0)goto fail;
	if(unlikely(!S_ISDIR(attr.mode))){r=ENOTDIR;goto fail;}
	if((r=virtio_fs_open_node(state,FILE_READ))!=0)goto fail;
	root->userdata=state;
	virtio_fs_apply_attr(root,state,&attr);
	return 0;
fail:
	free(state);
	return r;
}

static int virtio_fs_mount(filesystem*fs,file*root){
	virtio_fs_super*super=fs?fs->userdata:NULL;
	bool created=false;
	int r;
	if(unlikely(!fs||!root))RET(EINVAL);
	if(!super){
		if(unlikely(!(super=zalloc(sizeof(*super)))))RET(ENOMEM);
		super->transport=virtio_fs_transport_find(fs->source_name);
		if(unlikely(!super->transport)){free(super);RET(ENODEV);}
		mutex_init(&super->lock,"virtio-fs-super");
		super->next_unique=1;
		if((r=virtio_fs_init_connection(super))!=0){
			virtio_fs_transport_put(super->transport);
			free(super);
			return r;
		}
		fs->userdata=super;
		created=true;
	}
	if((r=virtio_fs_make_root(super,root))!=0&&created){
		fs->userdata=NULL;
		virtio_fs_transport_put(super->transport);
		free(super);
	}
	return r;
}

static int virtio_fs_umount(filesystem*fs){
	virtio_fs_super*super=fs?fs->userdata:NULL;
	if(unlikely(!super))RET(EINVAL);
	fs->userdata=NULL;
	(void)virtio_fs_destroy_connection(super);
	virtio_fs_transport_put(super->transport);
	free(super);
	return 0;
}

static int virtio_fs_open_file(
	file*parent,file**out,const char*name,file_flag flags
){
	virtio_fs_file*source=parent?parent->userdata:NULL,*state;
	fuse_entry_out entry={0};
	file*child;
	file_type type;
	int r;
	if(unlikely(!parent||!out||!name||!source))RET(EINVAL);
	if(unlikely(!source->directory))RET(ENOTDIR);
	if((r=virtio_fs_lookup(source->super,source->nodeid,name,&entry))!=0)return r;
	if(unlikely(!(state=zalloc(sizeof(*state))))){
		(void)virtio_fs_forget_node(source->super,entry.nodeid);
		RET(ENOMEM);
	}
	state->super=source->super;
	state->nodeid=entry.nodeid;
	state->mode=entry.attr.mode;
	state->size=entry.attr.size;
	state->directory=S_ISDIR(entry.attr.mode);
	type=virtio_fs_file_type(entry.attr.mode);
	if(type!=FILE_SYMLINK&&type!=FILE_CHAR&&type!=FILE_BLOCK&&type!=FILE_SOCKET&&
		(r=virtio_fs_open_node(state,flags))!=0)goto fail;
	if(unlikely(!(child=file_new_child(parent,name,type)))){
		r=ENOMEM;
		goto fail_release;
	}
	child->userdata=state;
	virtio_fs_apply_attr(child,state,&entry.attr);
	*out=child;
	return 0;
fail_release:
	if(type!=FILE_SYMLINK&&type!=FILE_CHAR&&type!=FILE_BLOCK&&type!=FILE_SOCKET)
		(void)virtio_fs_release_node(state);
fail:
	(void)virtio_fs_forget_node(source->super,entry.nodeid);
	free(state);
	return r;
}

static int virtio_fs_close(file*fo){
	virtio_fs_file*state=fo?fo->userdata:NULL;
	int r=0;
	if(!fo)return EINVAL;
	fo->userdata=NULL;
	if(!state)return 0;
	if(fo->type!=FILE_SYMLINK&&fo->type!=FILE_CHAR&&fo->type!=FILE_BLOCK&&fo->type!=FILE_SOCKET)
		r=virtio_fs_release_node(state);
	if(!state->root){
		int forget=virtio_fs_forget_node(state->super,state->nodeid);
		if(!r)r=forget;
	}
	free(state->dir_buffer);
	free(state);
	return r;
}

static int virtio_fs_read_file(
	file*fo,void*buffer,size_t count,size_t*done
){
	virtio_fs_file*state=fo?fo->userdata:NULL;
	fuse_read_in request;
	uint8_t*response;
	size_t length,amount;
	int r;
	if(done)*done=0;
	if(unlikely(!state||(!buffer&&count)||!done))RET(EINVAL);
	if(unlikely(state->directory))RET(EISDIR);
	amount=MIN(count,(size_t)VIRTIO_FS_MAX_READ);
	if(unlikely(!(response=malloc(sizeof(fuse_out_header)+amount))))RET(ENOMEM);
	request=(fuse_read_in){
		.fh=state->fh,
		.offset=(uint64_t)fo->pos,
		.size=(uint32_t)amount,
		.flags=virtio_fs_open_flags(fo->flags),
	};
	r=virtio_fs_call(
		state->super,FUSE_READ,state->nodeid,&request,sizeof(request),NULL,0,
		response,sizeof(fuse_out_header)+amount,&length
	);
	if(!r){
		if(unlikely(length<sizeof(fuse_out_header)))r=EPROTO;
		else{
			*done=length-sizeof(fuse_out_header);
			memcpy(buffer,response+sizeof(fuse_out_header),*done);
			fo->pos+=(off_t)*done;
		}
	}
	free(response);
	return r;
}

static int virtio_fs_write_file(
	file*fo,const void*buffer,size_t count,size_t*done
){
	virtio_fs_file*state=fo?fo->userdata:NULL;
	struct{
		fuse_out_header header;
		fuse_write_out body;
	}response;
	fuse_write_in request;
	size_t length,amount;
	int r;
	if(done)*done=0;
	if(unlikely(!state||(!buffer&&count)||!done))RET(EINVAL);
	if(unlikely(state->directory))RET(EISDIR);
	amount=MIN(count,(size_t)state->super->max_write);
	request=(fuse_write_in){
		.fh=state->fh,
		.offset=(uint64_t)fo->pos,
		.size=(uint32_t)amount,
		.flags=virtio_fs_open_flags(fo->flags),
	};
	r=virtio_fs_call(
		state->super,FUSE_WRITE,state->nodeid,&request,sizeof(request),buffer,amount,
		&response,sizeof(response),&length
	);
	if(!r){
		if(unlikely(length<sizeof(response)||response.body.size>amount))r=EPROTO;
		else{
			*done=response.body.size;
			fo->pos+=(off_t)*done;
			state->size=MAX(state->size,(uint64_t)fo->pos);
		}
	}
	return r;
}

static int virtio_fs_fill_dir(virtio_fs_file*state){
	fuse_read_in request;
	size_t length;
	int r;
	if(unlikely(!state||!state->directory))RET(ENOTDIR);
	if(!state->dir_buffer){
		state->dir_capacity=VIRTIO_FS_DIRECTORY_BUFFER+sizeof(fuse_out_header);
		if(unlikely(!(state->dir_buffer=malloc(state->dir_capacity))))RET(ENOMEM);
	}
	request=(fuse_read_in){
		.fh=state->fh,
		.offset=state->dir_offset,
		.size=(uint32_t)(state->dir_capacity-sizeof(fuse_out_header)),
		.flags=O_RDONLY,
	};
	r=virtio_fs_call(
		state->super,FUSE_READDIR,state->nodeid,&request,sizeof(request),NULL,0,
		state->dir_buffer,state->dir_capacity,&length
	);
	if(r)return r;
	if(unlikely(length<sizeof(fuse_out_header)))RET(EPROTO);
	state->dir_pos=sizeof(fuse_out_header);
	state->dir_used=length;
	return length==sizeof(fuse_out_header)?ENOENT:0;
}

static int virtio_fs_readdir(
	file*fo,size_t index,char*name,size_t capacity
){
	virtio_fs_file*state=fo?fo->userdata:NULL;
	if(unlikely(!state||!state->directory))RET(ENOTDIR);
	if(index==0||index<state->dir_index){
		state->dir_index=0;
		state->dir_offset=0;
		state->dir_pos=state->dir_used=0;
	}
	while(state->dir_index<=index){
		fuse_dirent*entry;
		size_t size;
		int r;
		if(state->dir_pos>=state->dir_used){
			if((r=virtio_fs_fill_dir(state))!=0)return r;
		}
		if(unlikely(state->dir_used-state->dir_pos<FUSE_NAME_OFFSET))RET(EPROTO);
		entry=(fuse_dirent*)(state->dir_buffer+state->dir_pos);
		if(unlikely(!entry->namelen||entry->namelen>=capacity))RET(ENAMETOOLONG);
		size=FUSE_DIRENT_SIZE(entry);
		if(unlikely(size>state->dir_used-state->dir_pos))RET(EPROTO);
		memcpy(name,entry->name,entry->namelen);
		name[entry->namelen]=0;
		state->dir_offset=entry->off;
		state->dir_pos+=size;
		state->dir_index++;
	}
	return 0;
}

static int virtio_fs_readlink(
	file*fo,char*target,size_t capacity,size_t*used
){
	virtio_fs_file*state=fo?fo->userdata:NULL;
	uint8_t*response;
	size_t length;
	int r;
	if(used)*used=0;
	if(unlikely(!state||fo->type!=FILE_SYMLINK||!target||!capacity||!used))RET(EINVAL);
	if(unlikely(!(response=malloc(sizeof(fuse_out_header)+capacity))))RET(ENOMEM);
	r=virtio_fs_call(
		state->super,FUSE_READLINK,state->nodeid,NULL,0,NULL,0,
		response,sizeof(fuse_out_header)+capacity,&length
	);
	if(!r){
		if(unlikely(length<=sizeof(fuse_out_header)))r=EPROTO;
		else{
			*used=length-sizeof(fuse_out_header);
			if(unlikely(*used>=capacity))r=ENAMETOOLONG;
			else memcpy(target,response+sizeof(fuse_out_header),*used),target[*used]=0;
		}
	}
	free(response);
	return r;
}

static int virtio_fs_get_size(file*fo,size_t*out){
	virtio_fs_file*state=fo?fo->userdata:NULL;
	fuse_attr attr;
	int r;
	if(unlikely(!state||!out))RET(EINVAL);
	if((r=virtio_fs_getattr(state->super,state->nodeid,&attr))==0){
		virtio_fs_apply_attr(fo,state,&attr);
		*out=state->size>SIZE_MAX?SIZE_MAX:(size_t)state->size;
	}
	return r;
}

static int virtio_fs_check_pos(file*fo,off_t position){
	(void)fo;
	return position<0?EINVAL:0;
}

static int virtio_fs_statfs(filesystem*fs,struct statfs*st){
	virtio_fs_super*super=fs?fs->userdata:NULL;
	struct{
		fuse_out_header header;
		fuse_statfs_out body;
	}response;
	size_t length;
	int r;
	if(unlikely(!super||!st))RET(EINVAL);
	if((r=virtio_fs_call(
		super,FUSE_STATFS,FUSE_ROOT_ID,NULL,0,NULL,0,
		&response,sizeof(response),&length
	))!=0)return r;
	if(unlikely(length<sizeof(response)))RET(EPROTO);
	memzero(st,sizeof(*st));
	st->f_type=VIRTIO_FS_SUPER_MAGIC;
	st->f_bsize=response.body.st.bsize?:4096U;
	st->f_frsize=response.body.st.frsize?:st->f_bsize;
	st->f_blocks=response.body.st.blocks;
	st->f_bfree=response.body.st.bfree;
	st->f_bavail=response.body.st.bavail;
	st->f_files=response.body.st.files;
	st->f_ffree=response.body.st.ffree;
	st->f_namelen=response.body.st.namelen?:FILE_NAME_MAX-1U;
	return 0;
}

static fs_driver virtio_fs_vfs_driver={
	.name="virtio-fs",
	.sign=VIRTIO_FS_SUPER_MAGIC,
	.requires_device=true,
	.fs_mount=virtio_fs_mount,
	.fs_umount=virtio_fs_umount,
	.fs_statfs=virtio_fs_statfs,
	.fs_open=virtio_fs_open_file,
	.fs_close=virtio_fs_close,
	.fs_read=virtio_fs_read_file,
	.fs_write=virtio_fs_write_file,
	.fs_readdir=virtio_fs_readdir,
	.fs_readlink=virtio_fs_readlink,
	.fs_check_pos=virtio_fs_check_pos,
	.fs_get_size=virtio_fs_get_size,
};

REGISTER_FILESYSTEM_DRIVER(virtio_fs_vfs_driver);
