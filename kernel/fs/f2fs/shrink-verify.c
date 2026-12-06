/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "shrink-guard.h"
#include "writer-private.h"

typedef struct shrink_scan{
	optical_super*super;
	f2fs_volume*v;
	f2fs_tx*logs;
	uint8_t*live,*seen,*types,*nat,*node,*summary,*owner;
	uint32_t summary_seg,owner_nid,end;
	uint64_t blocks,physical,sit_blocks,nodes,inodes;
}shrink_scan;

int f2fs_guard_open_view(gendisk*view,f2fs_guard_open*mount){
	mount->fs=zalloc(sizeof(*mount->fs));
	mount->root=zalloc(sizeof(*mount->root));
	if(!mount->fs||!mount->root)return ENOMEM;
	filesystem*fs=mount->fs;
	fs->drv=fs_driver_lookup("f2fs");
	if(!fs->drv)return ENODEV;
	fs->source=view;
	fs->anonymous=true;
	memcpy(fs->mount_options,"rw,clean_checkpoint",sizeof("rw,clean_checkpoint"));
	int r=fs->drv->fs_mount(fs,mount->root);
	if(!r)mount->super=fs->userdata;
	return r;
}

void f2fs_guard_close(f2fs_guard_open*mount){
	if(mount->super){
		optical_close(mount->root);
		optical_umount(mount->fs);
	}
	free(mount->root);
	free(mount->fs);
}

static int read_block(optical_super*super,uint32_t block,uint8_t*page){
	return optical_read(super,(uint64_t)block*F2FS_BLOCK_SIZE,page,F2FS_BLOCK_SIZE);
}

int f2fs_guard_sit(optical_super*super,f2fs_sit_cursor*cursor,uint32_t seg,f2fs_sit_entry*entry){
	f2fs_volume*v=f2fs_volume_of(super);
	uint32_t index=seg/F2FS_SIT_ENTRY_PER_BLOCK;
	if(index>=v->sit_blocks)return EUCLEAN;
	bool journal=false;
	for(size_t i=0;i<v->sit_journal_count;i++)if(v->sit_journal[i].segno==seg){
		if(journal)return EUCLEAN;
		*entry=v->sit_journal[i].entry;
		journal=true;
	}
	if(!journal){
		uint32_t block=v->sit_blkaddr+index;
		if(f2fs_test_bit(index,v->sit_bitmap))block+=v->sit_blocks;
		if(block!=cursor->address){
			int r=read_block(super,block,cursor->page);
			if(r)return r;
			cursor->address=block;
		}
		const uint8_t*p=cursor->page+(seg%F2FS_SIT_ENTRY_PER_BLOCK)*F2FS_SIT_ENTRY_SIZE;
		entry->vblocks=optical_le16(p);
		memcpy(entry->valid,p+2,sizeof(entry->valid));
	}
	unsigned valid=0;
	for(unsigned i=0;i<sizeof(entry->valid);i++)valid+=__builtin_popcount(entry->valid[i]);
	if(valid!=(entry->vblocks&F2FS_SIT_VBLOCKS_MASK)||entry->vblocks>>10>=F2FS_LOG_COUNT)return EUCLEAN;
	return 0;
}

static int scan_sit(shrink_scan*s){
	f2fs_sit_cursor cursor={.address=UINT32_MAX,.page=s->node};
	f2fs_volume*v=s->v;
	uint64_t slots=(uint64_t)v->sit_blocks*F2FS_SIT_ENTRY_PER_BLOCK;
	if(slots>UINT32_MAX||slots<v->segment_count_main)return EUCLEAN;
	for(uint32_t seg=0;seg<slots;seg++){
		f2fs_sit_entry entry;
		int r=f2fs_guard_sit(s->super,&cursor,seg,&entry);
		if(r)return r;
		unsigned count=entry.vblocks&F2FS_SIT_VBLOCKS_MASK;
		if(seg>=v->segment_count_main){
			if(count)return EUCLEAN;
			continue;
		}
		memcpy(s->live+(size_t)seg*sizeof(entry.valid),entry.valid,sizeof(entry.valid));
		s->types[seg]=entry.vblocks>>10;
		s->sit_blocks+=count;
	}
	return 0;
}

static int check_summary(shrink_scan*s,uint32_t block,uint32_t nid,uint32_t slot,uint8_t version,bool node){
	if(block<s->v->main_blkaddr||block>=s->end)return EUCLEAN;
	uint32_t index=block-s->v->main_blkaddr;
	uint32_t seg=index/F2FS_BLOCKS_PER_SEG,off=index%F2FS_BLOCKS_PER_SEG;
	unsigned type=s->types[seg];
	if(!f2fs_test_bit(index,s->live)||f2fs_test_bit(index,s->seen)||(type>=F2FS_HOT_NODE)!=node)return EUCLEAN;
	const uint8_t*summary=NULL;
	for(unsigned i=0;i<F2FS_LOG_COUNT;i++)if(seg==s->logs->logs[i].segno){
		if(i!=type)return EUCLEAN;
		summary=s->logs->logs[i].summary;
	}
	if(!summary){
		if(s->summary_seg!=seg){
			int r=read_block(s->super,s->v->ssa_blkaddr+seg,s->summary);
			if(r)return r;
			s->summary_seg=seg;
		}
		summary=s->summary;
	}
	const uint8_t*owner=summary+off*F2FS_SUMMARY_SIZE;
	if(summary[F2FS_SUM_TYPE]!=node||optical_le32(owner)!=nid)return EUCLEAN;
	if(!node&&(owner[4]!=version||optical_le16(owner+5)!=slot))return EUCLEAN;
	s->seen[index/8]|=0x80U>>(index%8);
	s->physical++;
	s->blocks++;
	return 0;
}

static bool inode_compressed(const uint8_t*node){
	return S_ISREG(optical_le16(node))&&(optical_le32(node+80)&F2FS_COMPR_FL);
}

static bool direct_node(uint32_t offset){
	uint32_t n=F2FS_ADDRS_PER_BLOCK;
	if(offset==3||offset==4+n||offset==5+2*n)return false;
	return offset<6+2*n||(offset-6-2*n)%(n+1)!=0;
}

static int inode_slots(shrink_scan*s,const uint8_t*node,uint32_t*start,uint32_t*count,unsigned*cluster){
	unsigned extra=(node[3]&F2FS_EXTRA_ATTR)?optical_le16(node+F2FS_INODE_ADDR_OFFSET):0,xattr=0;
	if(extra>36||extra%4||((node[3]&F2FS_EXTRA_ATTR)&&extra<4))return EUCLEAN;
	if(s->v->feature&F2FS_FEATURE_FLEXIBLE_INLINE_XATTR){
		if(extra)xattr=optical_le16(node+362);
	}else if(node[3]&(F2FS_INLINE_XATTR|F2FS_INLINE_DENTRY))xattr=F2FS_DEFAULT_INLINE_XATTR_ADDRS;
	if(extra/4+xattr>=F2FS_DEF_ADDRS_PER_INODE)return EUCLEAN;
	*count=F2FS_DEF_ADDRS_PER_INODE-extra/4-xattr;
	*start=F2FS_INODE_ADDR_OFFSET+extra;
	*cluster=1;
	if(S_ISREG(optical_le16(node))&&(optical_le32(node+80)&F2FS_COMPR_FL)){
		if(!(s->v->feature&F2FS_FEATURE_COMPRESSION)||extra<36||!node[393]||node[393]>4)return EUCLEAN;
		*cluster=1U<<node[393];
	}
	*count-=*count%*cluster;
	return 0;
}

static int check_node(shrink_scan*s,uint32_t nid,uint32_t ino,uint32_t block,uint8_t version){
	if(ino<s->v->root_ino||ino>=s->v->max_nid)return EUCLEAN;
	int r=check_summary(s,block,nid,0,0,true);
	if(r||(r=read_block(s->super,block,s->node)))return r;
	uint8_t*node=s->node;
	const uint8_t*footer=node+F2FS_NODE_FOOTER_OFFSET;
	if(optical_le32(footer)!=nid||optical_le32(footer+4)!=ino)return EUCLEAN;
	uint32_t offset=optical_le32(footer+8)>>3,start=0,count=F2FS_ADDRS_PER_BLOCK;
	unsigned cluster=1;
	bool compressed=false,released=false;
	s->nodes++;
	if(nid==ino){
		if(offset)return EUCLEAN;
		s->inodes++;
		uint16_t mode=optical_le16(node);
		if((node[3]&(F2FS_INLINE_DATA|F2FS_INLINE_DENTRY))||
			(!S_ISREG(mode)&&!S_ISDIR(mode)&&!S_ISLNK(mode)))return 0;
		if((r=inode_slots(s,node,&start,&count,&cluster)))return r;
		compressed=inode_compressed(node);
		released=node[3]&0x80U;
	}else{
		/* The xattr node offset is the all-ones value of the 29-bit field. */
		if(!offset)return EUCLEAN;
		if(offset==(UINT32_MAX>>3)||!direct_node(offset))return 0;
		if(s->owner_nid!=ino){
			if((r=f2fs_node_read(s->super,ino,s->owner)))return r;
			s->owner_nid=ino;
		}
		uint32_t ignored_start,ignored_count;
		if((r=inode_slots(s,s->owner,&ignored_start,&ignored_count,&cluster)))return r;
		compressed=inode_compressed(s->owner);
		released=s->owner[3]&0x80U;
		count-=count%cluster;
	}
	for(uint32_t slot=0;slot<count;slot++){
		uint32_t addr=optical_le32(node+start+slot*4);
		if(addr==F2FS_NULL_ADDR)continue;
		/* fsck counts compressed placeholders that have no SIT bit. */
		if(addr==F2FS_NEW_ADDR){s->blocks++;continue;}
		if(addr==F2FS_COMPRESS_ADDR){
			if(compressed&&!released&&cluster>1&&!((offset+slot)%cluster))s->blocks++;
			continue;
		}
		if((r=check_summary(s,addr,nid,slot,version,false)))return r;
	}
	return 0;
}

static int scan_nat(shrink_scan*s,const uint8_t*sb){
	f2fs_volume*v=s->v;
	uint32_t reserved_node=optical_le32(sb+100),reserved_meta=optical_le32(sb+104);
	if(reserved_node!=1||reserved_meta!=2||v->root_ino!=F2FS_ROOT_INO_DEFAULT)return EUCLEAN;
	for(uint32_t idx=0;idx<v->nat_blocks;idx++){
		uint32_t address=v->nat_blkaddr+idx+idx/F2FS_BLOCKS_PER_SEG*F2FS_BLOCKS_PER_SEG;
		if(f2fs_test_bit(idx,v->nat_bitmap))address+=F2FS_BLOCKS_PER_SEG;
		int r=read_block(s->super,address,s->nat);
		if(r)return r;
		for(uint32_t j=0;j<F2FS_NAT_ENTRY_PER_BLOCK;j++){
			uint32_t nid=idx*F2FS_NAT_ENTRY_PER_BLOCK+j;
			const uint8_t*p=s->nat+j*F2FS_NAT_ENTRY_SIZE;
			f2fs_nat_entry e={.version=p[0],.ino=optical_le32(p+1),.block=optical_le32(p+5)};
			bool journal=false;
			for(size_t k=0;k<v->nat_journal_count;k++)if(v->nat_journal[k].nid==nid){
				if(journal)return EUCLEAN;
				e=v->nat_journal[k].entry;
				journal=true;
			}
			if(nid==reserved_node||nid==reserved_meta){
				if(e.block!=1||e.ino!=nid)return EUCLEAN;
			}else if(e.block){
				if(nid<v->root_ino)return EUCLEAN;
				if((r=check_node(s,nid,e.ino,e.block,e.version)))return r;
			}
		}
	}
	if(s->physical!=s->sit_blocks||s->blocks!=v->valid_block_count||
		s->nodes!=v->valid_node_count||s->inodes!=v->valid_inode_count)return EUCLEAN;
	for(unsigned i=0;i<3;i++){
		uint32_t nid=optical_le32(sb+F2FS_SUPER_QUOTA_OFFSET+i*4);
		if(!nid)continue;
		int r=f2fs_node_read(s->super,nid,s->node);
		if(r)return r;
		if(!S_ISREG(optical_le16(s->node))||
			optical_le32(s->node+F2FS_NODE_FOOTER_OFFSET+4)!=nid)return EUCLEAN;
		uint32_t start,count;
		unsigned cluster;
		if((r=inode_slots(s,s->node,&start,&count,&cluster)))return r;
		if(!count||cluster!=1||!optical_le64(s->node+16))return EUCLEAN;
	}
	return 0;
}

int f2fs_shrink_guard_verify(gendisk*view,uint64_t expected_blocks){
	if(!view||!expected_blocks)return EINVAL;
	f2fs_guard_open mount={0};
	uint8_t*pages=NULL,*sb=NULL,*maps=NULL;
	shrink_scan s={.summary_seg=UINT32_MAX};
	int r=f2fs_guard_open_view(view,&mount);
	if(r)goto out;
	s.super=mount.super;
	s.v=f2fs_volume_of(s.super);
	f2fs_volume*v=s.v;
	size_t map_size=(size_t)v->segment_count_main*(F2FS_BLOCKS_PER_SEG/8U);
	pages=malloc(4U*F2FS_BLOCK_SIZE);
	sb=malloc(F2FS_SUPER_SIZE);
	maps=zalloc(map_size*2+v->segment_count_main);
	s.logs=zalloc(sizeof(*s.logs));
	if(!pages||!sb||!maps||!s.logs){r=ENOMEM;goto out;}
	r=optical_read(s.super,F2FS_SUPER_OFFSET,sb,F2FS_SUPER_SIZE);
	if(r)goto out;
	uint64_t blocks=(uint64_t)v->segment_count_main*F2FS_BLOCKS_PER_SEG;
	uint64_t reserved=(uint64_t)optical_le32(v->cp+F2FS_CP_OVERPROVISION_SEGS)*F2FS_BLOCKS_PER_SEG;
	if(v->block_count!=expected_blocks||blocks+v->main_blkaddr!=expected_blocks||v->orphan_count||
		optical_le32(sb+48)!=(expected_blocks-v->segment0_blkaddr)/F2FS_BLOCKS_PER_SEG||
		reserved>=blocks||v->user_block_count!=blocks-reserved){r=EUCLEAN;goto out;}
	for(unsigned i=2762;i<2810;i++)if(sb[i]){r=EUCLEAN;goto out;}
	s.end=expected_blocks;
	s.live=maps;
	s.seen=s.live+map_size;
	s.types=s.seen+map_size;
	s.nat=pages;
	s.node=pages+F2FS_BLOCK_SIZE;
	s.summary=pages+2U*F2FS_BLOCK_SIZE;
	s.owner=pages+3U*F2FS_BLOCK_SIZE;
	s.logs->super=s.super;
	s.logs->v=v;
	s.logs->cp=v->cp;
	if(!(r=f2fs_tx_load_logs(s.logs))&&!(r=scan_sit(&s)))r=scan_nat(&s,sb);
out:
	free(s.logs);
	free(maps);
	f2fs_free(sb,F2FS_SUPER_SIZE);
	f2fs_free(pages,4U*F2FS_BLOCK_SIZE);
	f2fs_guard_close(&mount);
	return r==EIO||r==EBADMSG?EUCLEAN:r;
}
