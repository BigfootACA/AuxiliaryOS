/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "f2fs"
#include "writer-private.h"
#include <kernel/core/log.h>
#include <kernel/fs/f2fs-namespace.h>

#define F2FS_NODE_FSYNC 0x2U
#define F2FS_NODE_DENT 0x4U
#define F2FS_FADVISE_KEEP_SIZE 0x10U
#define F2FS_XATTR_OFFSET (UINT32_MAX>>3)

typedef struct recovery_intent{
	struct recovery_intent*next;
	uint32_t logical;
	uint32_t dest;
	uint64_t position;
}recovery_intent;

typedef struct recovery_inode{
	struct recovery_inode*next;
	struct recovery_inode*hash_next;
	uint32_t ino;
	uint32_t block,dentry_block,xattr_block;
	uint64_t last_marked,dentry_pos,inode_pos;
	uint32_t extra,xattrs,direct;
	uint32_t old_extra,old_direct;
	uint64_t old_size,new_size;
	bool has_fsync,exists,old_inline,inline_data,orphan,skip,dentry,claimed,keep_size;
	uint8_t*cur_raw,*fs_raw,*dentry_raw,*tx_raw;
	recovery_intent*intent_head,*intent_tail;
}recovery_inode;

typedef struct recovery_dnode{
	struct recovery_dnode*next;
	struct recovery_dnode*hash_next;
	uint32_t ino,noffset,block;
	uint64_t position;
}recovery_dnode;

typedef struct recovery_plan{
	optical_super*super;
	f2fs_volume*v;
	uint32_t*orphans;
	size_t orphan_count;
	uint8_t*reserved;
	recovery_inode*inodes;
	recovery_inode**inode_map;
	size_t inode_buckets,inode_count;
	recovery_dnode*dnodes;
	recovery_dnode**dnode_map;
	size_t dnode_buckets,dnode_count;
	recovery_inode**dentry_order;
	size_t dentry_count;
	size_t node_count,intent_count;
	uint32_t chain_start;
	uint64_t chain_length,max_last_marked,version;
	uint64_t allocation_estimate;
	uint32_t failed_ino,failed_block;
}recovery_plan;

static int recovery_footer(const uint8_t*raw,uint32_t nid,uint32_t ino,
	uint32_t noffset){
	uint32_t actual=optical_le32(raw+F2FS_NODE_FOOTER_OFFSET);
	if(!actual||optical_le32(raw+F2FS_NODE_FOOTER_OFFSET+4U)!=ino||
		(optical_le32(raw+F2FS_NODE_FOOTER_OFFSET+8U)>>3)!=noffset)return EUCLEAN;
	if(nid&&actual!=nid)return EUCLEAN;
	return 0;
}

static int recovery_layout(const f2fs_volume*v,const uint8_t*raw,
	uint32_t*extra,uint32_t*xattrs,uint32_t*direct){
	uint32_t extra_bytes=0,xattr_words=0,addresses;
	uint8_t flags=raw[3];
	if((flags&F2FS_EXTRA_ATTR)&&!(v->feature&F2FS_FEATURE_EXTRA_ATTR))return EUCLEAN;
	if(flags&F2FS_EXTRA_ATTR){
		extra_bytes=optical_le16(raw+F2FS_INODE_ADDR_OFFSET);
		if(extra_bytes<4U||extra_bytes>36U||(extra_bytes&3U))return EUCLEAN;
	}
	if(v->feature&F2FS_FEATURE_FLEXIBLE_INLINE_XATTR){
		if(extra_bytes)xattr_words=optical_le16(raw+362U);
	}else if(flags&(F2FS_INLINE_XATTR|F2FS_INLINE_DENTRY)){
		xattr_words=F2FS_DEFAULT_INLINE_XATTR_ADDRS;
	}
	if(extra_bytes/4U+xattr_words>=F2FS_DEF_ADDRS_PER_INODE)return EUCLEAN;
	addresses=F2FS_DEF_ADDRS_PER_INODE-extra_bytes/4U-xattr_words;
	if(extra)*extra=extra_bytes;
	if(xattrs)*xattrs=xattr_words;
	if(direct)*direct=addresses;
	return 0;
}

static bool recovery_supported_mode(uint16_t mode){
	return S_ISREG(mode)||S_ISDIR(mode)||S_ISLNK(mode);
}

static int recovery_read(optical_super*super,uint32_t block,void*data){
	f2fs_volume*v=f2fs_volume_of(super);
	if(!v||!data||block<v->main_blkaddr||block>=v->block_count)return EUCLEAN;
	return optical_read(super,(uint64_t)block*F2FS_BLOCK_SIZE,data,F2FS_BLOCK_SIZE);
}

static bool recovery_indirect_noffset(uint32_t ofs){
	const uint32_t n=F2FS_ADDRS_PER_BLOCK;
	if(ofs==3U||ofs==4U+n||ofs==5U+2U*n)return true;
	if(ofs>=6U+2U*n){
		uint32_t value=ofs-(6U+2U*n);
		return !(value%(n+1U))&&value/(n+1U)<n;
	}
	return false;
}

static bool recovery_direct_noffset(uint32_t ofs){
	const uint32_t n=F2FS_ADDRS_PER_BLOCK;
	if(!ofs||ofs==F2FS_XATTR_OFFSET||recovery_indirect_noffset(ofs))return false;
	if(ofs>=6U+2U*n){
		uint32_t value=ofs-(6U+2U*n);
		if(value/(n+1U)>=n)return false;
	}
	return true;
}

static int recovery_logical_start(uint32_t noffset,uint32_t direct,uint32_t*start){
	const uint32_t n=F2FS_ADDRS_PER_BLOCK;
	uint64_t index=2,value;
	if(!noffset){*start=0;return 0;}
	if(noffset<=2U){*start=direct+(noffset-1U)*n;return 0;}
	noffset-=3U;
	if(noffset<2U*(n+1U)){
		if(!(noffset%(n+1U)))return EUCLEAN;
		index+=(noffset/(n+1U))*n+noffset%(n+1U)-1U;
	}else{
		noffset-=2U*(n+1U);
		if(!noffset--)return EUCLEAN;
		if(!(noffset%(n+1U))||noffset/(n+1U)>=n)return EUCLEAN;
		index+=2U*n+(uint64_t)(noffset/(n+1U))*n+noffset%(n+1U)-1U;
	}
	value=direct+index*n;
	if(value>UINT32_MAX)return EUCLEAN;
	*start=(uint32_t)value;
	return 0;
}

static int recovery_dest_check(const f2fs_volume*v,uint32_t dest){
	if(!dest||dest==F2FS_NEW_ADDR)return 0;
	if(dest==F2FS_COMPRESS_ADDR)return ENOTSUP;
	if(dest<v->main_blkaddr||dest>=v->block_count)return EUCLEAN;
	return 0;
}

static size_t recovery_hash(uint32_t ino,uint32_t noffset,size_t buckets){
	uint32_t h=(ino*2654435761U)^(noffset*2246822519U);
	h^=h>>16;
	return (size_t)(h&(uint32_t)(buckets-1U));
}

static int recovery_reserve_block(recovery_plan*plan,uint32_t block){
	f2fs_volume*v=plan->v;
	uint32_t seg;
	if(block<v->main_blkaddr||block>=v->block_count)return EUCLEAN;
	seg=(block-v->main_blkaddr)/F2FS_BLOCKS_PER_SEG;
	if(seg>=v->segment_count_main)return EUCLEAN;
	if(!plan->reserved){
		size_t bytes=((size_t)v->segment_count_main+7U)/8U;
		if(!(plan->reserved=zalloc(bytes)))return ENOMEM;
	}
	plan->reserved[seg/8U]|=1U<<(seg%8U);
	return 0;
}

static void recovery_plan_free(recovery_plan*plan){
	while(plan->inodes){
		recovery_inode*inode=plan->inodes;
		plan->inodes=inode->next;
		while(inode->intent_head){
			recovery_intent*intent=inode->intent_head;
			inode->intent_head=intent->next;
			free(intent);
		}
		f2fs_free(inode->cur_raw,F2FS_BLOCK_SIZE);
		f2fs_free(inode->fs_raw,F2FS_BLOCK_SIZE);
		f2fs_free(inode->dentry_raw,F2FS_BLOCK_SIZE);
		free(inode);
	}
	while(plan->dnodes){
		recovery_dnode*dnode=plan->dnodes;
		plan->dnodes=dnode->next;
		free(dnode);
	}
	free(plan->orphans);free(plan->reserved);
	free(plan->inode_map);free(plan->dnode_map);free(plan->dentry_order);
	memset(plan,0,sizeof(*plan));
}

static int recovery_inode_map_grow(recovery_plan*plan){
	size_t buckets=plan->inode_buckets?plan->inode_buckets*2U:64U;
	recovery_inode**map=zalloc(buckets*sizeof(*map));
	if(!map)return ENOMEM;
	for(recovery_inode*inode=plan->inodes;inode;inode=inode->next){
		size_t bucket=recovery_hash(inode->ino,0,buckets);
		inode->hash_next=map[bucket];
		map[bucket]=inode;
	}
	free(plan->inode_map);
	plan->inode_map=map;plan->inode_buckets=buckets;
	return 0;
}

static recovery_inode*recovery_inode_find(recovery_plan*plan,uint32_t ino){
	if(!plan->inode_map)return NULL;
	size_t bucket=recovery_hash(ino,0,plan->inode_buckets);
	for(recovery_inode*inode=plan->inode_map[bucket];inode;inode=inode->hash_next)
		if(inode->ino==ino)return inode;
	return NULL;
}

static int recovery_inode_get(recovery_plan*plan,uint32_t ino,recovery_inode**out){
	recovery_inode*inode;
	int r;
	if(!plan||!out)return EINVAL;
	if(ino<=plan->v->root_ino||ino>=plan->v->max_nid)return EUCLEAN;
	if(!(inode=recovery_inode_find(plan,ino))){
		if(!plan->inode_map||plan->inode_count*2U>=plan->inode_buckets)
			if((r=recovery_inode_map_grow(plan)))return r;
		if(!(inode=zalloc(sizeof(*inode))))return ENOMEM;
		inode->ino=ino;inode->next=plan->inodes;plan->inodes=inode;
		size_t bucket=recovery_hash(ino,0,plan->inode_buckets);
		inode->hash_next=plan->inode_map[bucket];
		plan->inode_map[bucket]=inode;
		plan->inode_count++;
	}
	*out=inode;
	return 0;
}

static int recovery_inode_mark(recovery_plan*plan,uint32_t ino,uint64_t position){
	recovery_inode*inode;
	int r;
	if((r=recovery_inode_get(plan,ino,&inode)))return r;
	if(position>inode->last_marked)inode->last_marked=position;
	return 0;
}

static int recovery_dnode_map_grow(recovery_plan*plan){
	size_t buckets=plan->dnode_buckets?plan->dnode_buckets*2U:64U;
	recovery_dnode**map=zalloc(buckets*sizeof(*map));
	if(!map)return ENOMEM;
	for(recovery_dnode*dnode=plan->dnodes;dnode;dnode=dnode->next){
		size_t bucket=recovery_hash(dnode->ino,dnode->noffset,buckets);
		dnode->hash_next=map[bucket];
		map[bucket]=dnode;
	}
	free(plan->dnode_map);
	plan->dnode_map=map;plan->dnode_buckets=buckets;
	return 0;
}

static int recovery_dnode_set(recovery_plan*plan,uint32_t ino,uint32_t noffset,
	uint32_t block,uint64_t position){
	recovery_dnode*dnode;
	int r;
	if(!plan->dnode_map||plan->dnode_count*2U>=plan->dnode_buckets)
		if((r=recovery_dnode_map_grow(plan)))return r;
	size_t bucket=recovery_hash(ino,noffset,plan->dnode_buckets);
	for(dnode=plan->dnode_map[bucket];dnode;dnode=dnode->hash_next)
		if(dnode->ino==ino&&dnode->noffset==noffset){
			dnode->block=block;dnode->position=position;
			return 0;
		}
	if(!(dnode=malloc(sizeof(*dnode))))return ENOMEM;
	*dnode=(recovery_dnode){.next=plan->dnodes,.ino=ino,.noffset=noffset,
		.block=block,.position=position};
	plan->dnodes=dnode;
	dnode->hash_next=plan->dnode_map[bucket];
	plan->dnode_map[bucket]=dnode;
	plan->dnode_count++;
	return 0;
}

static int recovery_intent_add(recovery_plan*plan,recovery_inode*inode,
	uint32_t logical,uint32_t dest,uint64_t position){
	recovery_intent*intent;
	int r;
	if(dest&&dest!=F2FS_NEW_ADDR&&(r=recovery_reserve_block(plan,dest)))return r;
	if(!(intent=malloc(sizeof(*intent))))return ENOMEM;
	*intent=(recovery_intent){.logical=logical,.dest=dest,.position=position};
	if(inode->intent_tail)inode->intent_tail->next=intent;
	else inode->intent_head=intent;
	inode->intent_tail=intent;
	plan->intent_count++;
	return 0;
}

static bool recovery_tail_protected(const recovery_inode*inode,uint32_t logical){
	for(const recovery_intent*intent=inode->intent_head;intent;intent=intent->next)
		if(intent->logical==logical&&intent->position>=inode->inode_pos)
			return true;
	return false;
}

static bool recovery_is_orphan(recovery_plan*plan,uint32_t ino){
	size_t low=0,high=plan->orphan_count;
	while(low<high){
		size_t middle=low+(high-low)/2U;
		if(plan->orphans[middle]==ino)return true;
		if(plan->orphans[middle]<ino)low=middle+1U;
		else high=middle;
	}
	return false;
}

static void recovery_orphan_sift(uint32_t*values,size_t start,size_t count){
	uint32_t root=values[start];
	size_t child=start*2U+1U;
	while(child<count){
		if(child+1U<count&&values[child]<values[child+1U])child++;
		if(root>=values[child])break;
		values[start]=values[child];
		start=child;
		child=start*2U+1U;
	}
	values[start]=root;
}

static void recovery_orphan_sort(uint32_t*values,size_t count){
	if(count<2U)return;
	for(size_t i=count/2U;i>0U;i--)recovery_orphan_sift(values,i-1U,count);
	for(size_t end=count-1U;end>0U;end--){
		uint32_t last=values[end];
		values[end]=values[0];
		values[0]=last;
		recovery_orphan_sift(values,0,end);
	}
}

static int recovery_load_orphans(recovery_plan*plan){
	f2fs_volume*v=plan->v;
	uint32_t blocks,start;
	uint32_t*orphans=NULL;
	size_t count=0,capacity=0;
	uint8_t*buf=NULL;
	int r=0;
	if(!(v->cp_flags&F2FS_CP_ORPHAN_PRESENT))return 0;
	if(v->cp_pack_start<=1U+v->cp_payload)return EUCLEAN;
	start=v->cp_start+1U+v->cp_payload;
	blocks=v->cp_pack_start-1U-v->cp_payload;
	if(!blocks||blocks>F2FS_BLOCKS_PER_SEG)return EUCLEAN;
	if(!(buf=malloc(F2FS_BLOCK_SIZE)))return ENOMEM;
	for(uint32_t i=0;i<blocks;i++){
		uint32_t entries;
		plan->failed_ino=0;
		plan->failed_block=start+i;
		if((r=optical_read(plan->super,(uint64_t)(start+i)*F2FS_BLOCK_SIZE,buf,
			F2FS_BLOCK_SIZE)))goto out;
		if(optical_le16(buf+4084U)!=i+1U||optical_le16(buf+4086U)!=blocks){
			r=EUCLEAN;goto out;
		}
		entries=optical_le32(buf+4088U);
		if(!entries||entries>F2FS_ORPHANS_PER_PAGE){r=EUCLEAN;goto out;}
		if(count+entries>capacity){
			size_t next=capacity?capacity*2U:64U;
			while(next<count+entries)next*=2U;
			uint32_t*resized=realloc(orphans,next*sizeof(*resized));
			if(!resized){r=ENOMEM;goto out;}
			orphans=resized;capacity=next;
		}
		for(uint32_t j=0;j<entries;j++){
			uint32_t ino=optical_le32(buf+j*4U);
			plan->failed_ino=ino;
			if(ino<=v->root_ino||ino>=v->max_nid){r=EUCLEAN;goto out;}
			orphans[count++]=ino;
		}
	}
	recovery_orphan_sort(orphans,count);
	for(size_t i=1;i<count;i++)if(orphans[i]==orphans[i-1]){r=EUCLEAN;goto out;}
	plan->orphans=orphans;plan->orphan_count=count;orphans=NULL;
out:
	free(orphans);f2fs_free(buf,F2FS_BLOCK_SIZE);
	return r;
}

static bool recovery_node_ok(const f2fs_volume*v,uint64_t version,const uint8_t*raw){
	uint64_t actual=optical_le64(raw+F2FS_NODE_FOOTER_OFFSET+12U);
	if(v->cp_flags&F2FS_CP_NOCRC_RECOVERY)return (version<<32)==(actual<<32);
	if(v->cp_flags&F2FS_CP_CRC_RECOVERY){
		uint32_t offset=optical_le32(v->cp+164U);
		version|=(uint64_t)optical_le32(v->cp+offset)<<32;
	}
	return version==actual;
}

static uint64_t recovery_main_end(const f2fs_volume*v){
	return (uint64_t)v->main_blkaddr+
		(uint64_t)v->segment_count_main*F2FS_BLOCKS_PER_SEG;
}

static int recovery_check_cycle(recovery_plan*plan,uint32_t target,
	uint32_t*fast,bool*detecting,uint8_t*raw,uint64_t version){
	if(!*detecting)return 0;
	for(unsigned i=0;i<2U;i++){
		if(*fast<plan->v->main_blkaddr||
			(uint64_t)*fast>=recovery_main_end(plan->v)){
			*detecting=false;
			return 0;
		}
		int r=recovery_read(plan->super,*fast,raw);
		if(r)return r;
		if(!recovery_node_ok(plan->v,version,raw)){
			*detecting=false;
			return 0;
		}
		*fast=optical_le32(raw+F2FS_NODE_FOOTER_OFFSET+20U);
	}
	return *fast==target?EUCLEAN:0;
}

static int recovery_find_fsync(recovery_plan*plan){
	f2fs_volume*v=plan->v;
	uint32_t segment=optical_le32(v->cp+40U);
	uint16_t offset=optical_le16(v->cp+70U);
	uint64_t version=optical_le64(v->cp);
	uint64_t max_chain=(uint64_t)v->segment_count_main*F2FS_BLOCKS_PER_SEG;
	uint64_t position=0,max_marked=0;
	uint32_t block,fast;
	uint8_t*raw=NULL,*fraw=NULL;
	bool detecting=true;
	uint64_t main_end=recovery_main_end(v);
	int r=0;
	if(segment>=v->segment_count_main||offset>=F2FS_BLOCKS_PER_SEG)return 0;
	if(!(raw=malloc(F2FS_BLOCK_SIZE))||!(fraw=malloc(F2FS_BLOCK_SIZE))){
		r=ENOMEM;
		goto out;
	}
	block=v->main_blkaddr+segment*F2FS_BLOCKS_PER_SEG+offset;
	fast=block;
	while(block>=v->main_blkaddr&&(uint64_t)block<main_end){
		uint32_t nid,ino,flags,ofs,next;
		uint64_t cpver;
		plan->failed_block=block;
		if(position>=max_chain){r=EUCLEAN;break;}
		if((r=recovery_read(plan->super,block,raw)))break;
		if(!recovery_node_ok(v,version,raw)){r=0;break;}
		nid=optical_le32(raw+F2FS_NODE_FOOTER_OFFSET);
		ino=optical_le32(raw+F2FS_NODE_FOOTER_OFFSET+4U);
		flags=optical_le32(raw+F2FS_NODE_FOOTER_OFFSET+8U);
		ofs=flags>>3;
		cpver=optical_le64(raw+F2FS_NODE_FOOTER_OFFSET+12U);
		next=optical_le32(raw+F2FS_NODE_FOOTER_OFFSET+20U);
		if(!nid&&!ino&&!flags&&!cpver){r=0;break;}
		if(!nid||nid>=v->max_nid||!ino||ino>=v->max_nid){r=EUCLEAN;break;}
		plan->failed_ino=ino;
		position++;
		if((r=recovery_reserve_block(plan,block)))break;
		if(flags&F2FS_NODE_FSYNC){
			if(!ofs){
				if(nid!=ino){r=EUCLEAN;break;}
			}else if(ofs==F2FS_XATTR_OFFSET){
			}else if(recovery_direct_noffset(ofs)){
			}else if(recovery_indirect_noffset(ofs)){
				r=ENOTSUP;break;
			}else{
				r=EUCLEAN;break;
			}
			if((r=recovery_inode_mark(plan,ino,position)))break;
			if(position>max_marked)max_marked=position;
		}
		if(next<v->main_blkaddr||(uint64_t)next>=main_end)break;
		if(detecting){
			r=recovery_check_cycle(plan,next,&fast,&detecting,fraw,version);
			if(r)break;
		}
		block=next;
	}
	if(!r){
		plan->chain_start=v->main_blkaddr+segment*F2FS_BLOCKS_PER_SEG+offset;
		plan->version=version;
		plan->chain_length=position;
		plan->max_last_marked=max_marked;
		plan->node_count=position;
	}
out:
	f2fs_free(raw,F2FS_BLOCK_SIZE);f2fs_free(fraw,F2FS_BLOCK_SIZE);
	return r;
}

static int recovery_replay_chain(recovery_plan*plan){
	f2fs_volume*v=plan->v;
	uint32_t block=plan->chain_start;
	uint64_t position=0,version=plan->version;
	uint64_t main_end=recovery_main_end(v);
	uint8_t*raw=NULL;
	int r=0;
	if(!plan->max_last_marked)return 0;
	if(!(raw=malloc(F2FS_BLOCK_SIZE)))return ENOMEM;
	while(position<plan->max_last_marked){
		uint32_t nid,ino,flags,ofs,next;
		recovery_inode*inode;
		plan->failed_block=block;
		if(block<v->main_blkaddr||(uint64_t)block>=main_end){r=EUCLEAN;break;}
		if((r=recovery_read(plan->super,block,raw)))break;
		if(!recovery_node_ok(v,version,raw)){r=EUCLEAN;break;}
		nid=optical_le32(raw+F2FS_NODE_FOOTER_OFFSET);
		ino=optical_le32(raw+F2FS_NODE_FOOTER_OFFSET+4U);
		flags=optical_le32(raw+F2FS_NODE_FOOTER_OFFSET+8U);
		ofs=flags>>3;
		next=optical_le32(raw+F2FS_NODE_FOOTER_OFFSET+20U);
		if(!nid||nid>=v->max_nid||!ino||ino>=v->max_nid){r=EUCLEAN;break;}
		plan->failed_ino=ino;
		position++;
		inode=recovery_inode_find(plan,ino);
		if(inode&&position<=inode->last_marked){
			if(!ofs){
				if(nid!=ino){r=EUCLEAN;break;}
				inode->block=block;
				inode->inode_pos=position;
				inode->new_size=optical_le64(raw+16U);
				inode->keep_size=(raw[2]&F2FS_FADVISE_KEEP_SIZE)!=0;
				if((flags&(F2FS_NODE_FSYNC|F2FS_NODE_DENT))==
					(F2FS_NODE_FSYNC|F2FS_NODE_DENT)){
					inode->dentry_block=block;
					inode->dentry_pos=position;
					inode->dentry=true;
				}
			}else if(ofs==F2FS_XATTR_OFFSET){
				inode->xattr_block=block;
			}else if(recovery_direct_noffset(ofs)){
				if((r=recovery_dnode_set(plan,ino,ofs,block,position)))break;
			}else if(recovery_indirect_noffset(ofs)){
				/* Indirect node pages carry no direct data addresses. */
			}else{
				r=EUCLEAN;break;
			}
		}
		if(position==plan->max_last_marked)break;
		block=next;
	}
	f2fs_free(raw,F2FS_BLOCK_SIZE);
	return r;
}

static int recovery_load_committed(optical_super*super,uint32_t nid,uint32_t ino,
	uint32_t noffset,uint8_t**out){
	uint8_t*raw=malloc(F2FS_BLOCK_SIZE);
	int r;
	if(!raw)return ENOMEM;
	if((r=f2fs_node_read(super,nid,raw)))goto fail;
	if((r=recovery_footer(raw,nid,ino,noffset)))goto fail;
	*out=raw;
	return 0;
fail:
	f2fs_free(raw,F2FS_BLOCK_SIZE);
	return r;
}

static int recovery_current_dnode(optical_super*super,uint32_t ino,
	const uint8_t*inode,uint32_t noffset,uint8_t**out){
	const uint32_t n=F2FS_ADDRS_PER_BLOCK;
	uint32_t root_nid=0,indirect_nid=0,direct_nid=0,index=0;
	uint32_t root_ofs=0,indirect_ofs=0;
	uint8_t*root=NULL,*indirect=NULL;
	int r=0;
	*out=NULL;
	if(noffset==1U||noffset==2U){
		direct_nid=optical_le32(inode+F2FS_INODE_NID_OFFSET+
			(noffset-1U)*sizeof(uint32_t));
		if(!direct_nid)return 0;
		return recovery_load_committed(super,direct_nid,ino,noffset,out);
	}
	if(noffset>=4U&&noffset<4U+n){
		root_nid=optical_le32(inode+F2FS_INODE_NID_OFFSET+2U*sizeof(uint32_t));
		root_ofs=3U;index=noffset-4U;indirect_ofs=noffset;
	}else if(noffset>=5U+n&&noffset<5U+2U*n){
		root_nid=optical_le32(inode+F2FS_INODE_NID_OFFSET+3U*sizeof(uint32_t));
		root_ofs=4U+n;index=noffset-(5U+n);indirect_ofs=noffset;
	}else if(noffset>=7U+2U*n){
		uint64_t value=noffset-(7U+2U*n);
		uint64_t group=value/(n+1U),slot=value%(n+1U);
		if(group>=n||slot>=n)return EUCLEAN;
		root_nid=optical_le32(inode+F2FS_INODE_NID_OFFSET+4U*sizeof(uint32_t));
		root_ofs=5U+2U*n;
		if(!root_nid)goto out;
		if((r=recovery_load_committed(super,root_nid,ino,root_ofs,&root)))goto out;
		indirect_nid=optical_le32(root+(uint32_t)group*4U);
		if(!indirect_nid)goto out;
		indirect_ofs=6U+2U*n+(uint32_t)group*(n+1U);
		if((r=recovery_load_committed(super,indirect_nid,ino,indirect_ofs,&indirect)))goto out;
		direct_nid=optical_le32(indirect+(uint32_t)slot*4U);
		if(!direct_nid)goto out;
		r=recovery_load_committed(super,direct_nid,ino,noffset,out);
		goto out;
	}else{
		return EUCLEAN;
	}
	if(!root_nid)goto out;
	if((r=recovery_load_committed(super,root_nid,ino,root_ofs,&root)))goto out;
	direct_nid=optical_le32(root+index*4U);
	if(!direct_nid)goto out;
	r=recovery_load_committed(super,direct_nid,ino,indirect_ofs,out);
out:
	f2fs_free(root,F2FS_BLOCK_SIZE);f2fs_free(indirect,F2FS_BLOCK_SIZE);
	return r;
}

static int recovery_plan_inode(recovery_plan*plan,recovery_inode*inode){
	f2fs_volume*v=plan->v;
	uint8_t*cur=NULL,*fs=NULL,*dentry=NULL;
	f2fs_nat_entry nat;
	uint32_t cextra=0,cxattrs=0,cdirect=0;
	uint64_t csize=0;
	bool cur_inline=false;
	int r;
	if(recovery_is_orphan(plan,inode->ino)){
		inode->orphan=true;inode->skip=true;return 0;
	}
	if((r=f2fs_nat_lookup(plan->super,inode->ino,&nat)))return r;
	if(nat.block){
		if(!(cur=malloc(F2FS_BLOCK_SIZE)))return ENOMEM;
		if((r=f2fs_node_read(plan->super,inode->ino,cur)))goto out;
		if((r=recovery_footer(cur,inode->ino,inode->ino,0)))goto out;
		if(!recovery_supported_mode(optical_le16(cur))){
			r=inode->block?ENOTSUP:0;
			if(!r)inode->skip=true;
			goto out;
		}
		if((r=recovery_layout(v,cur,&cextra,&cxattrs,&cdirect)))goto out;
		cur_inline=(cur[3]&F2FS_INLINE_DATA)!=0;csize=optical_le64(cur+16);
		inode->exists=true;inode->old_inline=cur_inline;inode->old_size=csize;
		inode->old_extra=cextra;inode->old_direct=cdirect;
		inode->cur_raw=cur;cur=NULL;
	}
	if(!inode->block){
		if(!inode->exists||(cur_inline&&!inode->xattr_block)||
			(optical_le32(inode->cur_raw+80U)&F2FS_COMPR_FL)){
			inode->skip=true;goto out;
		}
		inode->extra=cextra;inode->xattrs=cxattrs;inode->direct=cdirect;
		inode->new_size=csize;inode->inline_data=cur_inline;
		inode->keep_size=(inode->cur_raw[2]&F2FS_FADVISE_KEEP_SIZE)!=0;
		inode->dentry=false;inode->dentry_block=0;
		goto out;
	}
	if(!(fs=malloc(F2FS_BLOCK_SIZE))){r=ENOMEM;goto out;}
	if((r=recovery_read(plan->super,inode->block,fs)))goto out;
	if((r=recovery_footer(fs,inode->ino,inode->ino,0)))goto out;
	if((r=f2fs_inode_verify_checksum(plan->super,fs)))goto out;
	uint16_t fs_mode=optical_le16(fs);
	if(!recovery_supported_mode(fs_mode)||(fs[3]&F2FS_INLINE_DENTRY)||
		(S_ISDIR(fs_mode)&&(fs[3]&F2FS_INLINE_DATA))){r=ENOTSUP;goto out;}
	if(!optical_le32(fs+12U)){r=EUCLEAN;goto out;}
	if(optical_le32(fs+80U)&F2FS_COMPR_FL){r=ENOTSUP;goto out;}
	if(inode->exists&&(optical_le32(inode->cur_raw+80U)&F2FS_COMPR_FL)){
		r=ENOTSUP;goto out;
	}
	if(inode->dentry_block){
		if(!(dentry=malloc(F2FS_BLOCK_SIZE))){r=ENOMEM;goto out;}
		if((r=recovery_read(plan->super,inode->dentry_block,dentry)))goto out;
		if((r=recovery_footer(dentry,inode->ino,inode->ino,0)))goto out;
		if((r=f2fs_inode_verify_checksum(plan->super,dentry)))goto out;
		uint16_t dentry_mode=optical_le16(dentry);
		if(!recovery_supported_mode(dentry_mode)||(dentry[3]&F2FS_INLINE_DENTRY)){
			r=ENOTSUP;goto out;
		}
		if((dentry_mode&S_IFMT)!=(fs_mode&S_IFMT)){r=EUCLEAN;goto out;}
		inode->dentry_raw=dentry;dentry=NULL;
		inode->dentry=true;
	}else{
		inode->dentry=false;
	}
	if(!optical_le32(fs+76U))inode->xattr_block=0;
	{
		uint32_t fextra,fxattrs,fdirect;
		if((r=recovery_layout(v,fs,&fextra,&fxattrs,&fdirect)))goto out;
		if(inode->exists&&!cur_inline){
			if((inode->cur_raw[3]&F2FS_INLINE_DENTRY)||
				(optical_le16(inode->cur_raw)&S_IFMT)!=(fs_mode&S_IFMT)){
				r=EUCLEAN;goto out;
			}
			if(cextra!=fextra||cxattrs!=fxattrs){r=ENOTSUP;goto out;}
		}
		inode->extra=fextra;inode->xattrs=fxattrs;inode->direct=fdirect;
		inode->new_size=optical_le64(fs+16U);
		inode->keep_size=(fs[2]&F2FS_FADVISE_KEEP_SIZE)!=0;
		inode->inline_data=(fs[3]&F2FS_INLINE_DATA)!=0;
		if(inode->inline_data&&
			inode->new_size>(uint64_t)(fdirect-1U)*sizeof(uint32_t)){
			r=EUCLEAN;goto out;
		}
		if(!inode->exists&&!inode->dentry){inode->skip=true;goto out;}
		if(!inode->inline_data){
			for(uint32_t slot=0;slot<fdirect;slot++){
				uint32_t dest=optical_le32(fs+F2FS_INODE_ADDR_OFFSET+fextra+
					slot*sizeof(uint32_t));
				uint32_t previous=0;
				if(inode->exists&&!cur_inline)
					previous=optical_le32(inode->cur_raw+F2FS_INODE_ADDR_OFFSET+
						cextra+slot*sizeof(uint32_t));
				if(dest==previous){
					if(dest==F2FS_NEW_ADDR&&
						(r=recovery_intent_add(plan,inode,slot,dest,inode->inode_pos)))
						goto out;
					continue;
				}
				if((r=recovery_dest_check(v,dest)))goto out;
				if((r=recovery_intent_add(plan,inode,slot,dest,inode->inode_pos)))goto out;
			}
		}
	}
	inode->fs_raw=fs;fs=NULL;inode->has_fsync=true;
out:
	f2fs_free(cur,F2FS_BLOCK_SIZE);f2fs_free(fs,F2FS_BLOCK_SIZE);
	f2fs_free(dentry,F2FS_BLOCK_SIZE);
	return r;
}

static int recovery_plan_dnodes(recovery_plan*plan){
	f2fs_volume*v=plan->v;
	for(recovery_dnode*dnode=plan->dnodes;dnode;dnode=dnode->next){
		recovery_inode*inode=recovery_inode_find(plan,dnode->ino);
		uint8_t*raw=NULL,*current=NULL;
		uint32_t start;
		int r;
		plan->failed_ino=dnode->ino;
		plan->failed_block=dnode->block;
		if(!inode||inode->skip||inode->orphan||inode->inline_data)continue;
		if(!recovery_direct_noffset(dnode->noffset))return ENOTSUP;
		if((r=recovery_logical_start(dnode->noffset,inode->direct,&start)))return r;
		if(!(raw=malloc(F2FS_BLOCK_SIZE)))return ENOMEM;
		if((r=recovery_read(plan->super,dnode->block,raw)))goto out;
		if((r=recovery_footer(raw,0,dnode->ino,dnode->noffset)))goto out;
		if(inode->exists&&inode->cur_raw&&!inode->old_inline){
			r=recovery_current_dnode(plan->super,inode->ino,inode->cur_raw,
				dnode->noffset,&current);
			if(r)goto out;
		}
		for(unsigned i=0;i<F2FS_ADDRS_PER_BLOCK;i++){
			uint32_t dest=optical_le32(raw+i*sizeof(uint32_t));
			uint32_t previous=current?optical_le32(current+i*sizeof(uint32_t)):0;
			if(dest==previous){
				if(dest==F2FS_NEW_ADDR&&dnode->position>=inode->inode_pos){
					if(start>UINT32_MAX-i){r=EFBIG;goto out;}
					if((r=recovery_intent_add(plan,inode,start+i,dest,dnode->position)))
						goto out;
				}
				continue;
			}
			if((r=recovery_dest_check(v,dest)))goto out;
			if(start>UINT32_MAX-i){r=EFBIG;goto out;}
			if(dest&&dnode->position>inode->inode_pos&&!inode->keep_size){
				uint64_t size=((uint64_t)start+i+1U)*F2FS_BLOCK_SIZE;
				if(size>inode->new_size)inode->new_size=size;
			}
			if((r=recovery_intent_add(plan,inode,start+i,dest,dnode->position)))goto out;
		}
out:
		f2fs_free(raw,F2FS_BLOCK_SIZE);f2fs_free(current,F2FS_BLOCK_SIZE);
		if(r)return r;
	}
	return 0;
}

static int recovery_tail_direct(recovery_plan*plan,recovery_inode*inode,
	const uint8_t*raw,uint64_t base,uint32_t first){
	for(unsigned i=0;i<F2FS_ADDRS_PER_BLOCK;i++){
		uint32_t addr=optical_le32(raw+i*sizeof(uint32_t));
		uint64_t logical=base+i;
		if(!addr||logical<first)continue;
		if(addr==F2FS_COMPRESS_ADDR)return ENOTSUP;
		if(logical>UINT32_MAX)return EFBIG;
		if(recovery_tail_protected(inode,(uint32_t)logical))continue;
		int r=recovery_intent_add(plan,inode,(uint32_t)logical,0,0);
		if(r)return r;
	}
	return 0;
}

static int recovery_tail_dnode(recovery_plan*plan,recovery_inode*inode,uint32_t nid,
	uint32_t noffset,uint64_t base,uint32_t first){
	uint8_t*raw=NULL;
	int r=recovery_load_committed(plan->super,nid,inode->ino,noffset,&raw);
	if(!r)r=recovery_tail_direct(plan,inode,raw,base,first);
	f2fs_free(raw,F2FS_BLOCK_SIZE);
	return r;
}

static int recovery_tail_punches(recovery_plan*plan,recovery_inode*inode,
	uint32_t first){
	const uint32_t n=F2FS_ADDRS_PER_BLOCK;
	const uint8_t*inode_raw=inode->cur_raw;
	uint32_t direct=inode->old_direct,entries[5];
	uint8_t*root=NULL,*indirect=NULL;
	int r=0;
	for(uint32_t slot=first;slot<direct;slot++){
		uint32_t addr=optical_le32(inode_raw+F2FS_INODE_ADDR_OFFSET+
			inode->old_extra+slot*sizeof(uint32_t));
		if(!addr)continue;
		if(addr==F2FS_COMPRESS_ADDR)return ENOTSUP;
		if(recovery_tail_protected(inode,slot))continue;
		if((r=recovery_intent_add(plan,inode,slot,0,0)))return r;
	}
	for(unsigned i=0;i<5;i++)entries[i]=optical_le32(inode_raw+
		F2FS_INODE_NID_OFFSET+i*sizeof(uint32_t));
	for(unsigned i=0;i<2;i++)if(entries[i]){
		uint64_t base=(uint64_t)direct+i*n;
		if((r=recovery_tail_dnode(plan,inode,entries[i],1+i,base,first)))return r;
	}
	if(entries[2]){
		if((r=recovery_load_committed(plan->super,entries[2],inode->ino,3,&root)))goto out;
		for(unsigned j=0;j<n;j++){
			uint32_t child=optical_le32(root+j*sizeof(uint32_t));
			uint64_t base=(uint64_t)direct+(2U+j)*n;
			if(!child)continue;
			if((r=recovery_tail_dnode(plan,inode,child,4U+j,base,first)))goto out;
		}
		f2fs_free(root,F2FS_BLOCK_SIZE);root=NULL;
	}
	if(entries[3]){
		if((r=recovery_load_committed(plan->super,entries[3],inode->ino,4U+n,&root)))goto out;
		for(unsigned j=0;j<n;j++){
			uint32_t child=optical_le32(root+j*sizeof(uint32_t));
			uint64_t base=(uint64_t)direct+(2U+n+j)*n;
			if(!child)continue;
			if((r=recovery_tail_dnode(plan,inode,child,5U+n+j,base,first)))goto out;
		}
		f2fs_free(root,F2FS_BLOCK_SIZE);root=NULL;
	}
	if(entries[4]){
		if((r=recovery_load_committed(plan->super,entries[4],inode->ino,5U+2U*n,
			&root)))goto out;
		for(unsigned j=0;j<n;j++){
			uint32_t child=optical_le32(root+j*sizeof(uint32_t));
			if(!child)continue;
			if((r=recovery_load_committed(plan->super,child,inode->ino,
				6U+2U*n+j*(n+1U),&indirect)))goto out;
			for(unsigned k=0;k<n;k++){
				uint32_t direct_nid=optical_le32(indirect+k*sizeof(uint32_t));
				uint64_t base=(uint64_t)direct+
					(2ULL+2ULL*n+(uint64_t)j*n+k)*n;
				if(!direct_nid)continue;
				if((r=recovery_tail_dnode(plan,inode,direct_nid,
					7U+2U*n+j*(n+1U)+k,base,first)))goto out;
			}
			f2fs_free(indirect,F2FS_BLOCK_SIZE);indirect=NULL;
		}
	}
out:
	f2fs_free(root,F2FS_BLOCK_SIZE);f2fs_free(indirect,F2FS_BLOCK_SIZE);
	return r;
}

static int recovery_plan_tail(recovery_plan*plan){
	for(recovery_inode*inode=plan->inodes;inode;inode=inode->next){
		uint64_t first;
		int r;
		plan->failed_ino=inode->ino;
		plan->failed_block=inode->block;
		if(inode->skip||inode->orphan||!inode->has_fsync||inode->inline_data||
			!inode->exists||inode->old_inline||inode->new_size>=inode->old_size)continue;
		first=(inode->new_size+F2FS_BLOCK_SIZE-1U)/F2FS_BLOCK_SIZE;
		if(first>UINT32_MAX)continue;
		if((r=recovery_tail_punches(plan,inode,(uint32_t)first)))return r;
	}
	return 0;
}

static void recovery_dentry_sift(recovery_inode**order,size_t start,size_t count){
	recovery_inode*root=order[start];
	size_t child=start*2U+1U;
	while(child<count){
		if(child+1U<count&&order[child]->dentry_pos<order[child+1U]->dentry_pos)
			child++;
		if(root->dentry_pos>=order[child]->dentry_pos)break;
		order[start]=order[child];
		start=child;
		child=start*2U+1U;
	}
	order[start]=root;
}

static void recovery_dentry_sort(recovery_inode**order,size_t count){
	if(count<2U)return;
	for(size_t i=count/2U;i>0U;i--)recovery_dentry_sift(order,i-1U,count);
	for(size_t end=count-1U;end>0U;end--){
		recovery_inode*last=order[end];
		order[end]=order[0];
		order[0]=last;
		recovery_dentry_sift(order,0,end);
	}
}

static int recovery_plan_dentry_order(recovery_plan*plan){
	size_t count=0,at=0;
	for(recovery_inode*inode=plan->inodes;inode;inode=inode->next)
		if(inode->dentry&&inode->dentry_raw&&!inode->skip&&!inode->orphan)count++;
	if(!count)return 0;
	recovery_inode**order=malloc(count*sizeof(*order));
	if(!order)return ENOMEM;
	for(recovery_inode*inode=plan->inodes;inode;inode=inode->next)
		if(inode->dentry&&inode->dentry_raw&&!inode->skip&&!inode->orphan)
			order[at++]=inode;
	recovery_dentry_sort(order,count);
	plan->dentry_order=order;plan->dentry_count=count;
	return 0;
}

static int recovery_plan_data(recovery_plan*plan){
	int r;
	for(recovery_inode*inode=plan->inodes;inode;inode=inode->next){
		plan->failed_ino=inode->ino;
		plan->failed_block=inode->block;
		if((r=recovery_plan_inode(plan,inode)))return r;
	}
	plan->failed_ino=0;
	plan->failed_block=0;
	if((r=recovery_plan_dnodes(plan)))return r;
	if((r=recovery_plan_tail(plan)))return r;
	return recovery_plan_dentry_order(plan);
}

static int recovery_estimate_add(uint64_t*total,uint64_t add){
	if(add>UINT64_MAX-*total)return EOVERFLOW;
	*total+=add;
	return 0;
}

static int recovery_estimate_blocks(recovery_plan*plan){
	f2fs_volume*v=plan->v;
	uint64_t needed=0,usable=v->user_block_count;
	int r;
	for(recovery_inode*inode=plan->inodes;inode;inode=inode->next){
		if(inode->skip||inode->orphan)continue;
		plan->failed_ino=inode->ino;
		plan->failed_block=inode->block;
		if(inode->exists||inode->fs_raw)
			if((r=recovery_estimate_add(&needed,1U)))return r;
		if(inode->xattr_block)
			if((r=recovery_estimate_add(&needed,1U)))return r;
		for(recovery_intent*intent=inode->intent_head;intent;intent=intent->next)
			if(intent->dest)
				if((r=recovery_estimate_add(&needed,1U)))return r;
	}
	for(recovery_dnode*dnode=plan->dnodes;dnode;dnode=dnode->next){
		plan->failed_ino=dnode->ino;
		plan->failed_block=dnode->block;
		if((r=recovery_estimate_add(&needed,4U)))return r;
	}
	if(plan->dentry_count){
		if(plan->dentry_order){
			plan->failed_ino=plan->dentry_order[0]->ino;
			plan->failed_block=plan->dentry_order[0]->dentry_block;
		}
		if(plan->dentry_count>UINT64_MAX/5U)return EOVERFLOW;
		if((r=recovery_estimate_add(&needed,plan->dentry_count*5U)))return r;
	}
	if(v->root_reserved&&task_current()&&task_current()->euid)
		usable-=MIN(usable,v->root_reserved);
	uint64_t available=usable>v->valid_block_count?
		usable-v->valid_block_count:0;
	plan->allocation_estimate=needed;
	return needed>available?ENOSPC:0;
}

static int recovery_tx_node(f2fs_tx*tx,uint32_t nid,uint32_t ino,uint32_t noffset,
	uint8_t**raw){
	int r;
	if(!tx||!raw)return EINVAL;
	if((r=f2fs_tx_node(tx,nid,raw)))return r;
	return recovery_footer(*raw,nid,ino,noffset);
}

static int recovery_release_block(f2fs_tx*tx,uint32_t ino,uint32_t block,
	bool compressed,bool check_owner){
	f2fs_volume*v=tx->v;
	if(!block)return 0;
	if(block==F2FS_NEW_ADDR){
		uint64_t valid=optical_le64(tx->cp+16U);
		if(!valid)return EUCLEAN;
		f2fs_put64(tx->cp+16U,valid-1U);
		return 0;
	}
	if(block==F2FS_COMPRESS_ADDR)return 0;
	if(block<v->main_blkaddr||block>=v->block_count)return EUCLEAN;
	if(check_owner&&!compressed){
		f2fs_block_owner owner;
		int r=f2fs_tx_owner(tx,block,&owner);
		if(r)return r;
		if(owner.ino!=ino||owner.log>=F2FS_HOT_NODE)return EUCLEAN;
	}
	int r=f2fs_tx_invalidate(tx,block);
	if(!r){
		f2fs_write_page*p=f2fs_tx_page(tx,F2FS_TX_DATA,block,false);
		if(p)p->removed=true;
	}
	return r;
}

static int recovery_free_direct(f2fs_tx*tx,uint32_t ino,uint32_t nid,
	uint32_t noffset,bool compressed,bool check_owner){
	uint8_t*raw;
	int r=recovery_tx_node(tx,nid,ino,noffset,&raw);
	if(r)return r;
	for(unsigned i=0;i<F2FS_ADDRS_PER_BLOCK;i++){
		if((r=recovery_release_block(tx,ino,optical_le32(raw+i*sizeof(uint32_t)),
			compressed,check_owner)))return r;
	}
	return f2fs_tx_drop_node(tx,nid);
}

static int recovery_free_indirect(f2fs_tx*tx,uint32_t ino,uint32_t nid,
	uint32_t noffset,unsigned depth,bool compressed,bool check_owner){
	uint8_t*raw;
	int r=recovery_tx_node(tx,nid,ino,noffset,&raw);
	if(r)return r;
	for(unsigned i=0;i<F2FS_ADDRS_PER_BLOCK;i++){
		uint32_t child=optical_le32(raw+i*sizeof(uint32_t));
		if(!child)continue;
		if(depth>1U)r=recovery_free_indirect(tx,ino,child,
			noffset+1U+i*(F2FS_ADDRS_PER_BLOCK+1U),depth-1U,compressed,check_owner);
		else r=recovery_free_direct(tx,ino,child,noffset+1U+i,compressed,check_owner);
		if(r)return r;
	}
	return f2fs_tx_drop_node(tx,nid);
}

static int recovery_release_tree(f2fs_tx*tx,uint32_t ino,const uint8_t*raw,
	bool compressed,bool inline_data,bool check_owner){
	uint32_t extra,xattrs,direct,entries[5];
	f2fs_volume*v=tx->v;
	int r;
	if((r=recovery_layout(v,raw,&extra,&xattrs,&direct)))return r;
	if(!inline_data)for(uint32_t slot=0;slot<direct;slot++){
		uint32_t block=optical_le32(raw+F2FS_INODE_ADDR_OFFSET+extra+
			slot*sizeof(uint32_t));
		if((r=recovery_release_block(tx,ino,block,compressed,check_owner)))return r;
	}
	for(unsigned i=0;i<5;i++)entries[i]=optical_le32(raw+F2FS_INODE_NID_OFFSET+
		i*sizeof(uint32_t));
	for(unsigned i=0;i<5;i++){
		if(!entries[i])continue;
		if(i<2)r=recovery_free_direct(tx,ino,entries[i],1U+i,compressed,check_owner);
		else if(i==2)r=recovery_free_indirect(tx,ino,entries[i],3U,1U,compressed,check_owner);
		else if(i==3)r=recovery_free_indirect(tx,ino,entries[i],
			4U+F2FS_ADDRS_PER_BLOCK,1U,compressed,check_owner);
		else r=recovery_free_indirect(tx,ino,entries[i],
			5U+2U*F2FS_ADDRS_PER_BLOCK,2U,compressed,check_owner);
		if(r)return r;
	}
	return 0;
}

static int recovery_remove_inode(f2fs_tx*tx,uint32_t ino){
	uint8_t*raw,*xraw;
	uint32_t xnid;
	bool compressed,inline_data;
	int r;
	if(ino<=tx->v->root_ino||ino>=tx->v->max_nid)return EINVAL;
	if((r=f2fs_tx_node(tx,ino,&raw)))return r;
	if((r=recovery_footer(raw,ino,ino,0)))return r;
	f2fs_write_page*page=f2fs_tx_page(tx,F2FS_TX_NODE,ino,false);
	bool check_owner=!(page&&page->new_node);
	compressed=(optical_le32(raw+80U)&F2FS_COMPR_FL)!=0;
	inline_data=(raw[3]&(F2FS_INLINE_DATA|F2FS_INLINE_DENTRY))!=0;
	if((r=recovery_release_tree(tx,ino,raw,compressed,inline_data,check_owner)))return r;
	xnid=optical_le32(raw+76U);
	if(xnid){
		if((r=f2fs_tx_node(tx,xnid,&xraw)))return r;
		if((r=recovery_footer(xraw,xnid,ino,F2FS_XATTR_OFFSET)))return r;
		if((r=f2fs_tx_drop_node(tx,xnid)))return r;
	}
	return f2fs_tx_drop_node(tx,ino);
}

int f2fs_tx_remove_inode(f2fs_tx*tx,uint32_t ino){
	return recovery_remove_inode(tx,ino);
}

static int recovery_zero_data(f2fs_tx*tx,recovery_inode*inode,uint8_t*raw){
	uint32_t extra,xattrs,direct;
	size_t start,end;
	int r;
	if((r=recovery_layout(tx->v,raw,&extra,&xattrs,&direct)))return r;
	if(!(raw[3]&F2FS_INLINE_DATA)){
		bool compressed=(optical_le32(raw+80U)&F2FS_COMPR_FL)!=0;
		if((r=recovery_release_tree(tx,inode->ino,raw,compressed,false,true)))return r;
	}
	start=F2FS_INODE_ADDR_OFFSET+extra;
	end=F2FS_INODE_NID_OFFSET-(size_t)xattrs*sizeof(uint32_t);
	if(end<start)return EUCLEAN;
	memzero(raw+start,end-start);
	memzero(raw+F2FS_INODE_NID_OFFSET,20);
	memzero(raw+348,12);
	return 0;
}

static int recovery_drop_xattr(f2fs_tx*tx,uint32_t ino,uint32_t xnid){
	uint8_t*raw;
	int r=f2fs_tx_node(tx,xnid,&raw);
	if(r)return r;
	if((r=recovery_footer(raw,xnid,ino,F2FS_XATTR_OFFSET)))return r;
	return f2fs_tx_drop_node(tx,xnid);
}

static int recovery_claim_inode(f2fs_tx*tx,recovery_inode*inode){
	uint8_t*raw;
	int r;
	if(inode->skip||inode->orphan||inode->exists)return 0;
	if(inode->claimed)return 0;
	if(!inode->fs_raw)return EUCLEAN;
	if((r=f2fs_tx_new_inode_at(tx,inode->ino,&raw)))return r;
	memzero(raw,F2FS_NODE_FOOTER_OFFSET);
	f2fs_put64(raw+24U,1);
	memcpy(raw,inode->fs_raw,4);
	if(inode->extra)memcpy(raw+360,inode->fs_raw+360,inode->extra);
	if(inode->inline_data)raw[3]=inode->fs_raw[3];
	else raw[3]=inode->fs_raw[3]&~(F2FS_INLINE_DATA|F2FS_DATA_EXIST|F2FS_INLINE_DENTRY);
	inode->tx_raw=raw;
	inode->claimed=true;
	return 0;
}

static int recovery_prepare_xattr(f2fs_tx*tx,recovery_inode*inode){
	uint8_t*raw=inode->tx_raw,*source=NULL,*xraw;
	const uint8_t*baseline=inode->fs_raw?inode->fs_raw:inode->cur_raw;
	uint32_t old_nid=optical_le32(raw+76U),target_nid;
	uint32_t xattr_block=inode->xattr_block;
	int r=0;
	if(!baseline)return EUCLEAN;
	target_nid=optical_le32(baseline+76U);
	if(xattr_block){
		uint32_t source_nid;
		if(!(source=malloc(F2FS_BLOCK_SIZE))){r=ENOMEM;goto out;}
		if((r=recovery_read(tx->super,xattr_block,source)))goto out;
		if((r=recovery_footer(source,0,inode->ino,F2FS_XATTR_OFFSET)))goto out;
		source_nid=optical_le32(source+F2FS_NODE_FOOTER_OFFSET);
		if(!source_nid||source_nid>=tx->v->max_nid||
			!target_nid||source_nid!=target_nid){r=EUCLEAN;goto out;}
		if(old_nid&&(r=recovery_drop_xattr(tx,inode->ino,old_nid)))goto out;
		if((r=f2fs_tx_new_node(tx,inode->ino,F2FS_XATTR_OFFSET,&target_nid,&xraw)))
			goto out;
		memcpy(xraw,source,F2FS_NODE_FOOTER_OFFSET);
		f2fs_put32(raw+76U,target_nid);
	}else if(!target_nid){
		if(old_nid&&(r=recovery_drop_xattr(tx,inode->ino,old_nid)))goto out;
		f2fs_put32(raw+76U,0);
	}else if(old_nid!=target_nid){
		if(old_nid&&(r=recovery_drop_xattr(tx,inode->ino,old_nid)))goto out;
		if((r=f2fs_tx_node(tx,target_nid,&xraw)))goto out;
		if((r=recovery_footer(xraw,target_nid,inode->ino,F2FS_XATTR_OFFSET)))goto out;
		f2fs_put32(raw+76U,target_nid);
	}
out:
	f2fs_free(source,F2FS_BLOCK_SIZE);
	return r;
}

static int recovery_prepare_inode(f2fs_tx*tx,recovery_inode*inode){
	uint8_t*raw=NULL;
	int r;
	if(inode->skip||inode->orphan)return 0;
	if(!inode->exists){
		if(inode->claimed)raw=inode->tx_raw;
		else{
			if(!inode->fs_raw)return EUCLEAN;
			if((r=f2fs_tx_new_inode_at(tx,inode->ino,&raw)))return r;
			memzero(raw,F2FS_NODE_FOOTER_OFFSET);
			f2fs_put64(raw+24U,1);
			memcpy(raw,inode->fs_raw,4);
			if(inode->extra)memcpy(raw+360,inode->fs_raw+360,inode->extra);
			if(inode->inline_data)raw[3]=inode->fs_raw[3];
			else raw[3]=inode->fs_raw[3]&~(F2FS_INLINE_DATA|F2FS_DATA_EXIST|F2FS_INLINE_DENTRY);
		}
	}else{
		if((r=f2fs_tx_node(tx,inode->ino,&raw)))return r;
		if(inode->fs_raw){
			if(inode->inline_data&&!inode->old_inline){
				if((r=recovery_zero_data(tx,inode,raw)))return r;
			}else if(!inode->inline_data&&inode->old_inline){
				uint32_t extra,xattrs,direct;
				raw[3]&=~(F2FS_INLINE_DATA|F2FS_DATA_EXIST|F2FS_INLINE_DENTRY);
				if((r=recovery_layout(tx->v,raw,&extra,&xattrs,&direct)))return r;
				size_t start=F2FS_INODE_ADDR_OFFSET+extra;
				size_t end=F2FS_INODE_NID_OFFSET-(size_t)xattrs*sizeof(uint32_t);
				if(end<start)return EUCLEAN;
				memzero(raw+start,end-start);
				memzero(raw+F2FS_INODE_NID_OFFSET,20);
				memzero(raw+348,12);
				memcpy(raw,inode->fs_raw,4);
				if(inode->extra)memcpy(raw+360,inode->fs_raw+360,inode->extra);
				raw[3]=inode->fs_raw[3]&~(F2FS_INLINE_DATA|F2FS_DATA_EXIST|F2FS_INLINE_DENTRY);
			}
		}
	}
	inode->tx_raw=raw;
	if(inode->fs_raw||inode->xattr_block){
		if((r=recovery_prepare_xattr(tx,inode)))return r;
		if(inode->fs_raw&&inode->xattrs){
			size_t offset=F2FS_INODE_ADDR_OFFSET+
				(F2FS_DEF_ADDRS_PER_INODE-inode->xattrs)*sizeof(uint32_t);
			size_t bytes=(size_t)inode->xattrs*sizeof(uint32_t);
			if(offset+bytes>F2FS_INODE_NID_OFFSET)return EUCLEAN;
			memcpy(raw+offset,inode->fs_raw+offset,bytes);
		}
	}
	return 0;
}

static void recovery_copy_metadata(recovery_inode*inode){
	uint8_t*dst=inode->tx_raw;
	const uint8_t*src=inode->fs_raw;
	uint32_t xattr_nid=optical_le32(dst+76U);
	uint64_t size=inode->new_size;
	uint8_t inline_flags=src[3]&~(F2FS_INLINE_DATA|F2FS_DATA_EXIST|F2FS_INLINE_DENTRY);
	memcpy(dst,src,348);
	if(!inode->exists)f2fs_put32(dst+12U,S_ISDIR(optical_le16(src))?2U:1U);
	f2fs_put64(dst+16U,size);
	memzero(dst+348,12);
	if(inode->extra)memcpy(dst+360,src+360,inode->extra);
	if(inode->xattrs){
		size_t offset=F2FS_INODE_ADDR_OFFSET+
			(F2FS_DEF_ADDRS_PER_INODE-inode->xattrs)*sizeof(uint32_t);
		size_t bytes=(size_t)inode->xattrs*sizeof(uint32_t);
		memcpy(dst+offset,src+offset,bytes);
	}
	if(inode->inline_data){
		size_t offset=F2FS_INODE_ADDR_OFFSET+inode->extra;
		size_t bytes=(size_t)inode->direct*sizeof(uint32_t);
		memcpy(dst+offset,src+offset,bytes);
		dst[3]=src[3];
	}else{
		dst[3]=inline_flags;
	}
	f2fs_put32(dst+76U,xattr_nid);
}

static int recovery_apply_intents(f2fs_tx*tx,recovery_inode*inode){
	uint8_t*page=NULL;
	int r=0;
	if(!inode->intent_head)return 0;
	if(!(page=malloc(F2FS_BLOCK_SIZE))){r=ENOMEM;goto out;}
	for(recovery_intent*intent=inode->intent_head;intent;intent=intent->next){
		uint32_t current,dest=intent->dest,logical=intent->logical;
		if((r=f2fs_tx_data_block(tx,inode->ino,logical,&current)))break;
		if(dest==current)continue;
		if(!dest){
			r=f2fs_tx_punch_raw_data(tx,inode->ino,logical);
		}else if(dest==F2FS_NEW_ADDR){
			r=f2fs_tx_reserve_raw_data(tx,inode->ino,logical);
		}else{
			if((r=f2fs_tx_read_block(tx,dest,page)))break;
			r=f2fs_tx_write_raw_data(tx,inode->ino,logical,page);
		}
		if(r)break;
	}
out:
	f2fs_free(page,F2FS_BLOCK_SIZE);
	return r;
}

static int recovery_count_direct(f2fs_tx*tx,uint32_t ino,uint32_t nid,
	uint32_t noffset,uint64_t*count){
	uint8_t*raw;
	int r=recovery_tx_node(tx,nid,ino,noffset,&raw);
	if(r)return r;
	(*count)++;
	for(unsigned i=0;i<F2FS_ADDRS_PER_BLOCK;i++){
		uint32_t block=optical_le32(raw+i*sizeof(uint32_t));
		if(block&&block!=F2FS_COMPRESS_ADDR)(*count)++;
	}
	return 0;
}

static int recovery_count_indirect(f2fs_tx*tx,uint32_t ino,uint32_t nid,
	uint32_t noffset,unsigned depth,uint64_t*count){
	uint8_t*raw;
	int r=recovery_tx_node(tx,nid,ino,noffset,&raw);
	if(r)return r;
	(*count)++;
	for(unsigned i=0;i<F2FS_ADDRS_PER_BLOCK;i++){
		uint32_t child=optical_le32(raw+i*sizeof(uint32_t));
		if(!child)continue;
		if(depth>1U)r=recovery_count_indirect(tx,ino,child,
			noffset+1U+i*(F2FS_ADDRS_PER_BLOCK+1U),depth-1U,count);
		else r=recovery_count_direct(tx,ino,child,noffset+1U+i,count);
		if(r)return r;
	}
	return 0;
}

static int recovery_recount_blocks(f2fs_tx*tx,recovery_inode*inode){
	uint8_t*raw=inode->tx_raw;
	uint32_t extra,xattrs,direct,entries[5];
	uint64_t count=1;
	int r;
	if(!raw)return 0;
	if((r=recovery_layout(tx->v,raw,&extra,&xattrs,&direct)))return r;
	if(optical_le32(raw+76U))count++;
	if(!(raw[3]&F2FS_INLINE_DATA))for(uint32_t slot=0;slot<direct;slot++){
		uint32_t block=optical_le32(raw+F2FS_INODE_ADDR_OFFSET+extra+
			slot*sizeof(uint32_t));
		if(block&&block!=F2FS_COMPRESS_ADDR)count++;
	}
	for(unsigned i=0;i<5;i++)entries[i]=optical_le32(raw+F2FS_INODE_NID_OFFSET+
		i*sizeof(uint32_t));
	for(unsigned i=0;i<5;i++){
		if(!entries[i])continue;
		if(i<2)r=recovery_count_direct(tx,inode->ino,entries[i],1U+i,&count);
		else if(i==2)r=recovery_count_indirect(tx,inode->ino,entries[i],3U,1U,&count);
		else if(i==3)r=recovery_count_indirect(tx,inode->ino,entries[i],
			4U+F2FS_ADDRS_PER_BLOCK,1U,&count);
		else r=recovery_count_indirect(tx,inode->ino,entries[i],
			5U+2U*F2FS_ADDRS_PER_BLOCK,2U,&count);
		if(r)return r;
	}
	f2fs_put64(raw+24U,count);
	f2fs_tx_refresh_inode_checksum(tx,raw);
	return 0;
}

static int recovery_apply_dentries(f2fs_tx*tx,recovery_plan*plan){
	for(size_t i=0;i<plan->dentry_count;i++){
		recovery_inode*inode=plan->dentry_order[i];
		uint32_t parent,name_length,victim=0;
		bool victim_directory=false;
		int r;
		if(!inode->dentry_raw||inode->skip||inode->orphan)continue;
		plan->failed_ino=inode->ino;
		plan->failed_block=inode->dentry_block;
		parent=optical_le32(inode->dentry_raw+84U);
		name_length=optical_le32(inode->dentry_raw+88U);
		if(!parent||parent>=tx->v->max_nid||!name_length||
			name_length>F2FS_NAME_MAX)return EUCLEAN;
		r=f2fs_ns_recover_dentry(tx->super,tx,parent,inode->dentry_raw+92U,
			name_length,inode->ino,optical_le16(inode->dentry_raw),&victim,
			&victim_directory);
		if(r){
			if(victim){
				f2fs_nat_entry nat;
				plan->failed_ino=victim;
				if(!f2fs_nat_lookup(tx->super,victim,&nat))plan->failed_block=nat.block;
			}
			return r;
		}
		if(victim){
			uint8_t*victim_raw=NULL;
			uint32_t links;
			f2fs_nat_entry victim_nat;
			plan->failed_ino=victim;
			if(!f2fs_nat_lookup(tx->super,victim,&victim_nat))
				plan->failed_block=victim_nat.block;
			if(victim==inode->ino)return EUCLEAN;
			if((r=f2fs_tx_node(tx,victim,&victim_raw)))return r;
			links=optical_le32(victim_raw+12U);
			if(!links)return EUCLEAN;
			if(victim_directory){
				if(!S_ISDIR(optical_le16(victim_raw))||links<2U)return EUCLEAN;
				f2fs_put32(victim_raw+12U,0);
				if((r=recovery_remove_inode(tx,victim)))return r;
			}else{
				if(S_ISDIR(optical_le16(victim_raw)))return EUCLEAN;
				f2fs_put32(victim_raw+12U,links-1U);
				f2fs_tx_refresh_inode_checksum(tx,victim_raw);
				if(links==1U&&(r=recovery_remove_inode(tx,victim)))return r;
			}
		}
	}
	return 0;
}

static int recovery_reserve_sources(f2fs_tx*tx,recovery_plan*plan){
	f2fs_volume*v=tx->v;
	int r;
	if(plan->reserved){
		for(uint32_t seg=0;seg<v->segment_count_main;seg++){
			if(!(plan->reserved[seg/8U]&(1U<<(seg%8U))))continue;
			if((r=f2fs_tx_reserve_block(tx,v->main_blkaddr+
				seg*F2FS_BLOCKS_PER_SEG)))return r;
		}
	}
	return f2fs_tx_rotate_recovery(tx);
}

static int recovery_checkpoint_flags(const f2fs_volume*v){
	uint32_t bad=F2FS_CP_ERROR|F2FS_CP_FSCK|F2FS_CP_QUOTA_NEED_FSCK|
		F2FS_CP_DISABLED|F2FS_CP_DISABLED_QUICK|F2FS_CP_RESIZEFS;
	if(v->cp_flags&~F2FS_CP_KNOWN_FLAGS)return ENOTSUP;
	if(v->cp_flags&bad)return EUCLEAN;
	return 0;
}

static bool recovery_needed(const recovery_plan*plan){
	if(plan->orphan_count||plan->inodes)return true;
	return !(plan->v->cp_flags&F2FS_CP_UMOUNT)||
		(plan->v->cp_flags&F2FS_CP_FASTBOOT);
}

int f2fs_recover_mount(optical_super*super){
	f2fs_volume*v=f2fs_volume_of(super);
	recovery_plan plan={.super=super,.v=v};
	f2fs_tx*tx=NULL;
	const char*stage="checkpoint";
	int r=0;
	if(!super||!v||!v->cp)return EINVAL;
	log_debug("recovery start flags=%#x",v->cp_flags);
	if((r=recovery_checkpoint_flags(v)))goto fail;
	stage="load_orphans";
	if((r=recovery_load_orphans(&plan)))goto fail;
	stage="find_fsync";
	if((r=recovery_find_fsync(&plan)))goto fail;
	stage="replay_chain";
	if((r=recovery_replay_chain(&plan)))goto fail;
	stage="plan_data";
	if((r=recovery_plan_data(&plan)))goto fail;
	stage="estimate_blocks";
	if((r=recovery_estimate_blocks(&plan)))goto fail;
	if(!recovery_needed(&plan))goto out;
	v->write_claim=true;
	stage="tx_begin";
	if((r=f2fs_tx_begin_recovery(super,&tx)))goto fail;
	stage="reserve_sources";
	if((r=recovery_reserve_sources(tx,&plan)))goto fail;
	stage="remove_orphans";
	for(size_t i=0;i<plan.orphan_count;i++){
		plan.failed_ino=plan.orphans[i];
		plan.failed_block=0;
		if((r=recovery_remove_inode(tx,plan.orphans[i])))goto fail;
	}
	stage="claim_inodes";
	for(recovery_inode*inode=plan.inodes;inode;inode=inode->next){
		plan.failed_ino=inode->ino;
		plan.failed_block=inode->block;
		if((r=recovery_claim_inode(tx,inode)))goto fail;
	}
	stage="prepare_inodes";
	for(recovery_inode*inode=plan.inodes;inode;inode=inode->next){
		plan.failed_ino=inode->ino;
		plan.failed_block=inode->block;
		if((r=recovery_prepare_inode(tx,inode)))goto fail;
	}
	for(recovery_inode*inode=plan.inodes;inode;inode=inode->next){
		if(inode->skip||inode->orphan||!inode->tx_raw)continue;
		plan.failed_ino=inode->ino;
		plan.failed_block=inode->block;
		stage="apply_intents";
		if((r=recovery_apply_intents(tx,inode)))goto fail;
		stage="copy_metadata";
		if(inode->fs_raw)recovery_copy_metadata(inode);
		f2fs_put64(inode->tx_raw+16U,inode->new_size);
		stage="recount_blocks";
		if((r=recovery_recount_blocks(tx,inode)))goto fail;
	}
	stage="apply_dentries";
	if((r=recovery_apply_dentries(tx,&plan)))goto fail;
	stage="commit";
	r=f2fs_tx_commit(tx);
	tx=NULL;
	if(r)goto fail;
	log_info("recovery complete nodes=%zu intents=%zu orphans=%zu",
		plan.node_count,plan.intent_count,plan.orphan_count);
out:
	recovery_plan_free(&plan);
	return r;
fail:
	if(tx)f2fs_tx_abort(tx);
	v->write_claim=false;
	if(r==ENOSPC||r==ENOTSUP||r==EUCLEAN)
		log_warn("recovery fallback ro ino=%u blkaddr=%u stage=%s r=%d "
			"estimated_blocks=%"FMT_U64,plan.failed_ino,plan.failed_block,stage,r,
			plan.allocation_estimate);
	else
		log_error("recovery failed ino=%u blkaddr=%u stage=%s r=%d",plan.failed_ino,
			plan.failed_block,stage,r);
	goto out;
}
