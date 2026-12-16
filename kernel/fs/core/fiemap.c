/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include"fs.h"
#include<kernel/fs/fiemap.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>

#define FIEMAP_MAX_FILE_OFFSET ((uint64_t)INT64_MAX)
#define FIEMAP_SUPPORTED_FLAGS (FIEMAP_FLAG_SYNC)
#define FIEMAP_BATCH 1024U	/* the most extents one ioctl returns */

static int copy_in(struct mm_struct*mm,void*dst,uintn_t src,size_t len){
	if(!mm){
		if(!src)return EFAULT;
		memcpy(dst,(const void*)src,len);
		return 0;
	}
	return mm_copy_from_user(mm,dst,src,len)?EFAULT:0;
}

static int copy_out(struct mm_struct*mm,uintn_t dst,const void*src,size_t len){
	if(!mm){
		if(!dst)return EFAULT;
		memcpy((void*)dst,src,len);
		return 0;
	}
	return mm_copy_to_user(mm,dst,src,len)?EFAULT:0;
}

static int flush_pending(fiemap_ctx*ctx,bool last){
	if(!ctx->has_pending)return 0;
	if(last&&!ctx->more_after)ctx->pending.fe_flags|=FIEMAP_EXTENT_LAST;
	if(ctx->limit==0){
		ctx->mapped++;
		ctx->has_pending=false;
		return 0;
	}
	if(ctx->mapped<ctx->limit){
		size_t off=(size_t)ctx->mapped*sizeof(struct fiemap_extent);
		int r=copy_out(ctx->mm,ctx->out_addr+off,&ctx->pending,sizeof(ctx->pending));
		if(r){
			ctx->error=r;
			ctx->stop=true;
			return r;
		}
		ctx->mapped++;
	}
	ctx->has_pending=false;
	return 0;
}

static bool can_merge(const struct fiemap_extent*prev,
	uint64_t logical,uint64_t physical,uint32_t flags){
	if(prev->fe_flags!=flags)return false;
	if(prev->fe_logical+prev->fe_length!=logical)return false;
	if(flags&(FIEMAP_EXTENT_UNWRITTEN|FIEMAP_EXTENT_UNKNOWN|FIEMAP_EXTENT_DATA_INLINE))
		return prev->fe_physical==0&&physical==0;
	return prev->fe_physical+prev->fe_length==physical;
}

int vfs_fiemap_emit(fiemap_ctx*ctx,uint64_t logical,uint64_t physical,
	uint64_t length,uint32_t flags){
	if(!ctx)return EINVAL;
	if(ctx->stop||!length)return ctx->error;
	if(logical>UINT64_MAX-length)return EOVERFLOW;
	if(logical+length<=ctx->start)return 0;
	if(logical>=ctx->end){
		ctx->more_after=true;
		ctx->stop=true;
		return 0;
	}
	if(ctx->has_pending){
		if(can_merge(&ctx->pending,logical,physical,flags)){
			ctx->pending.fe_length+=length;
			return 0;
		}
		int r=flush_pending(ctx,false);
		if(r)return r;
		if(ctx->limit>0&&ctx->mapped>=ctx->limit){
			ctx->stop=true;
			return 0;
		}
	}
	memset(&ctx->pending,0,sizeof(ctx->pending));
	ctx->pending.fe_logical=logical;
	ctx->pending.fe_physical=physical;
	ctx->pending.fe_length=length;
	ctx->pending.fe_flags=flags;
	ctx->has_pending=true;
	return 0;
}

static int fiemap_prep_range(uint64_t start,uint64_t*length,uint32_t*flags){
	if(*length==0)return EINVAL;
	if(start>=FIEMAP_MAX_FILE_OFFSET)return EFBIG;
	uint32_t bad=(*flags)&~FIEMAP_SUPPORTED_FLAGS;
	if(bad){
		*flags=bad;
		return EBADR;
	}
	if(*length>FIEMAP_MAX_FILE_OFFSET||FIEMAP_MAX_FILE_OFFSET-*length<start)
		*length=FIEMAP_MAX_FILE_OFFSET-start;
	return 0;
}

int vfs_fiemap_range(file*fo,uint64_t start,uint64_t length,uint32_t flags,
	struct fiemap_extent*extents,uint32_t capacity,uint32_t*mapped_out){
	fs_driver*drv;
	if(!fo||!mapped_out)return EINVAL;
	*mapped_out=0;
	if(fo->type!=FILE_NORMAL)return EINVAL;
	if(!(drv=file_driver(fo)))return EBADF;
	if(!drv->fs_fiemap)return ENOTSUP;
	if(capacity>0&&!extents)return EINVAL;
	uint32_t f=flags;
	int r=fiemap_prep_range(start,&length,&f);
	if(r)return r;
	if((f&FIEMAP_FLAG_SYNC)&&drv->fs_sync){
		r=drv->fs_sync(fo->fs);
		if(r&&r!=EROFS)return r;
	}
	fiemap_ctx ctx={
		.start=start,
		.end=start+length,
		.flags=f,
		.limit=capacity,
		.mm=NULL,
		.out_addr=(uintn_t)extents,
	};
	r=drv->fs_fiemap(fo,&ctx);
	if(!r)r=ctx.error;
	if(!r)r=flush_pending(&ctx,true);
	*mapped_out=ctx.mapped;
	return r;
}

int vfs_fiemap_ioctl(file*fo,uint64_t value,struct mm_struct*mm,intn_t*result){
	fs_driver*drv;
	struct fiemap fm;
	if(!fo||!result)return EINVAL;
	*result=0;
	if(fo->type!=FILE_NORMAL)return EINVAL;
	if(!(drv=file_driver(fo)))return EBADF;
	if(!drv->fs_fiemap)return ENOTSUP;
	if(value>UINTN_MAX)return EFAULT;
	int r=copy_in(mm,&fm,(uintn_t)value,sizeof(fm));
	if(r)return r;
	if(fm.fm_extent_count>0){
		size_t max_count=(SIZE_MAX-sizeof(struct fiemap))/sizeof(struct fiemap_extent);
		if((size_t)fm.fm_extent_count>max_count)return EINVAL;
		size_t bytes=(size_t)fm.fm_extent_count*sizeof(struct fiemap_extent);
		if((uintn_t)value>UINTN_MAX-sizeof(struct fiemap)-bytes)return EFAULT;
	}
	uint64_t length=fm.fm_length;
	uint32_t flags=fm.fm_flags;
	r=fiemap_prep_range(fm.fm_start,&length,&flags);
	if(r){
		fm.fm_flags=flags;
		fm.fm_mapped_extents=0;
		int cr=copy_out(mm,(uintn_t)value,&fm,sizeof(fm));
		return cr?:r;
	}
	if((flags&FIEMAP_FLAG_SYNC)&&drv->fs_sync){
		r=drv->fs_sync(fo->fs);
		if(r&&r!=EROFS)return r;
	}
	/* The driver runs under its own lock, and the caller's buffer may be a mapping
	 * of the same filesystem: collect here first. A shorter answer without
	 * FIEMAP_EXTENT_LAST makes the caller ask again from where it ends. */
	struct fiemap_extent*extents=NULL;
	uint32_t limit=MIN(fm.fm_extent_count,FIEMAP_BATCH);
	if(limit&&!(extents=malloc(limit*sizeof(*extents))))return ENOMEM;
	fiemap_ctx ctx={
		.start=fm.fm_start,
		.end=fm.fm_start+length,
		.flags=flags,
		.limit=limit,
		.out_addr=(uintn_t)extents,
	};
	r=drv->fs_fiemap(fo,&ctx);
	if(!r)r=ctx.error;
	if(!r)r=flush_pending(&ctx,true);
	if(!r&&limit&&ctx.mapped)
		r=copy_out(mm,(uintn_t)value+offsetof(struct fiemap,fm_extents),extents,ctx.mapped*sizeof(*extents));
	free(extents);
	fm.fm_flags=flags;
	fm.fm_mapped_extents=ctx.mapped;
	int cr=copy_out(mm,(uintn_t)value,&fm,sizeof(fm));
	return r?:cr;
}
