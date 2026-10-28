/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "f2fs"
#include"f2fs.h"
#include<kernel/core/log.h>
#include<kernel/fs/f2fs.h>
#include<kernel/crypt/crypto.h>

#define F2FS_FEATURE_SB_CHKSUM 0x00000800U

static int f2fs_read_super(optical_super*super,uint64_t offset,uint8_t*raw){
	uint32_t feature,checksum;
	int r;
	if((r=optical_read(super,offset,raw,F2FS_SUPER_SIZE)))return r;
	if(optical_le32(raw)!=F2FS_MAGIC)return EINVAL;
	if(optical_le32(raw+16)!=12U||optical_le32(raw+20)!=9U)return EINVAL;
	feature=optical_le32(raw+2180);
	if(feature&F2FS_FEATURE_SB_CHKSUM){
		checksum=optical_le32(raw+32);
		if(checksum!=F2FS_SUPER_CRC_OFFSET||
			optical_le32(raw+checksum)!=f2fs_crc32(F2FS_MAGIC,raw,checksum))return EINVAL;
	}
	return 0;
}

static int f2fs_parse_super(optical_super*super,const uint8_t*raw,f2fs_volume*volume){
	uint64_t main_end,seg_end,disk_blocks;
	uint32_t segment_count,segment_count_ckpt,segment_count_ssa;
	uint32_t log_blocks_per_seg=optical_le32(raw+20);
	uint64_t block_count=optical_le64(raw+36);
	uint32_t segment0=optical_le32(raw+72),cp=optical_le32(raw+76);
	uint32_t sit=optical_le32(raw+80),nat=optical_le32(raw+84);
	uint32_t ssa=optical_le32(raw+88),main=optical_le32(raw+92);
	volume->feature=optical_le32(raw+2180);
	if(volume->feature&(F2FS_FEATURE_BLKZONED|F2FS_FEATURE_DEVICE_ALIAS|F2FS_FEATURE_PACKED_SSA))return ENOTSUP;
	volume->root_ino=optical_le32(raw+96);
	volume->segment_count_sit=optical_le32(raw+56);
	volume->segment_count_nat=optical_le32(raw+60);
	volume->segment_count_main=optical_le32(raw+68);
	volume->segment0_blkaddr=segment0;
	volume->cp_blkaddr=cp;
	volume->sit_blkaddr=sit;
	volume->nat_blkaddr=nat;
	volume->ssa_blkaddr=ssa;
	volume->main_blkaddr=main;
	volume->cp_payload=optical_le32(raw+1664);
	volume->block_count=block_count;
	memcpy(volume->uuid,raw+108,sizeof(volume->uuid));
	segment_count=optical_le32(raw+48);
	segment_count_ckpt=optical_le32(raw+52);
	segment_count_ssa=optical_le32(raw+64);
	if(!volume->root_ino||!volume->segment_count_sit||!volume->segment_count_nat||
		!volume->segment_count_main||segment_count_ckpt!=2U||log_blocks_per_seg!=9U)return EINVAL;
	if(segment0!=cp||cp+(uint64_t)segment_count_ckpt*F2FS_BLOCKS_PER_SEG!=sit||
		sit+(uint64_t)volume->segment_count_sit*F2FS_BLOCKS_PER_SEG!=nat||
		nat+(uint64_t)volume->segment_count_nat*F2FS_BLOCKS_PER_SEG!=ssa||
		ssa+(uint64_t)segment_count_ssa*F2FS_BLOCKS_PER_SEG!=main)return EINVAL;
	main_end=(uint64_t)main+(uint64_t)volume->segment_count_main*F2FS_BLOCKS_PER_SEG;
	seg_end=(uint64_t)segment0+(uint64_t)segment_count*F2FS_BLOCKS_PER_SEG;
	disk_blocks=super->bytes/F2FS_BLOCK_SIZE;
	if(main_end>seg_end||seg_end>block_count||block_count>disk_blocks)return EINVAL;
	volume->sit_blocks=volume->segment_count_sit/2U*F2FS_BLOCKS_PER_SEG;
	volume->nat_blocks=volume->segment_count_nat/2U*F2FS_BLOCKS_PER_SEG;
	volume->max_nid=(uint64_t)volume->nat_blocks*F2FS_NAT_ENTRY_PER_BLOCK>UINT32_MAX?
		UINT32_MAX:(uint32_t)(volume->nat_blocks*F2FS_NAT_ENTRY_PER_BLOCK);
	if(!volume->sit_blocks||!volume->nat_blocks||(volume->segment_count_sit&1U)||
		(volume->segment_count_nat&1U)||volume->root_ino>=volume->max_nid)return EINVAL;
	return 0;
}

static int f2fs_probe(optical_super*super){
	uint8_t*raw=NULL,*second=NULL;
	f2fs_volume*volume;
	uint32_t units;
	size_t used=0;
	int r;
	if(!(raw=malloc(F2FS_SUPER_SIZE)))return ENOMEM;
	r=f2fs_read_super(super,F2FS_SUPER_OFFSET,raw);
	if(optical_option(super->mount_options,"clean_checkpoint")){
		if(r)goto out;
		if(!(second=malloc(F2FS_SUPER_SIZE))){r=ENOMEM;goto out;}
		r=f2fs_read_super(super,F2FS_BLOCK_SIZE+F2FS_SUPER_OFFSET,second);
		if(!r&&memcmp(raw,second,F2FS_SUPER_SIZE))r=EBADMSG;
		/* The strict probe supports a single device only. */
		for(size_t i=2201;i<2745&&!r;i++)if(raw[i])r=ENOTSUP;
		if(r)goto out;
	}else if(r&&(r=f2fs_read_super(super,F2FS_BLOCK_SIZE+F2FS_SUPER_OFFSET,raw)))goto out;
	if(!(volume=zalloc(sizeof(*volume)))){
		r=ENOMEM;
		goto out;
	}
	super->private=volume;
	if((r=f2fs_parse_super(super,raw,volume)))goto fail;
	for(units=0;units<512U&&optical_le16(raw+124U+units*2U);units++);
	units=MIN(units,(uint32_t)F2FS_NAME_MAX-1U);
	if(!optical_utf16_to_utf8((const uint16_t*)(raw+124),units,super->label,sizeof(super->label),&used))super->label[used]=0;
	if(!super->label[0])strlcpy(super->label,"f2fs",sizeof(super->label));
	if((r=f2fs_load_checkpoint(super)))goto fail;
	if((r=f2fs_load_root(super)))goto fail;
	super->block_size=F2FS_BLOCK_SIZE;
	super->blocks=volume->block_count>volume->segment0_blkaddr?volume->block_count-volume->segment0_blkaddr:0;
	super->free_blocks=volume->user_block_count>volume->valid_block_count?volume->user_block_count-volume->valid_block_count:0;
	super->free_files=volume->max_nid>volume->valid_node_count?volume->max_nid-volume->valid_node_count:0;
out:
	if(second){crypto_memzero(second,F2FS_SUPER_SIZE);free(second);}
	crypto_memzero(raw,F2FS_SUPER_SIZE);
	free(raw);
	return r;
fail:
	optical_node_put(super->root);
	super->root=NULL;
	f2fs_free(volume->cp,volume->cp_size);
	f2fs_free(volume->nat_journal,volume->nat_journal_count*sizeof(*volume->nat_journal));
	f2fs_free(volume->sit_journal,volume->sit_journal_count*sizeof(*volume->sit_journal));
	f2fs_free(volume,sizeof(*volume));
	super->private=NULL;
	goto out;
}

static void f2fs_destroy(optical_super*super){
	f2fs_volume*volume=f2fs_volume_of(super);
	if(!volume)return;
	f2fs_free(volume->cp,volume->cp_size);
	f2fs_free(volume->nat_journal,volume->nat_journal_count*sizeof(*volume->nat_journal));
	f2fs_free(volume->sit_journal,volume->sit_journal_count*sizeof(*volume->sit_journal));
	f2fs_free(volume,sizeof(*volume));
	super->private=NULL;
}

static const optical_format f2fs_format={
	.probe=f2fs_probe,
	.next=f2fs_next,
	.load=f2fs_load,
	.destroy=f2fs_destroy,
	.case_insensitive=false,
};

static int f2fs_identify(void*source,bool*match){
	uint8_t magic[4];
	int r;
	if(!match)return EINVAL;
	*match=false;
	if((r=optical_probe_read(source,F2FS_SUPER_OFFSET,magic,sizeof(magic))))return r;
	*match=optical_le32(magic)==F2FS_MAGIC;
	return 0;
}

static int f2fs_mount(filesystem*fs,file*root){
	if(!fs)return EINVAL;
	if(optical_option(fs->mount_options,"rw"))return EROFS;
	return optical_mount(fs,root,&f2fs_format);
}

static fs_driver f2fs_driver=OPTICAL_DRIVER_OPTIONS("f2fs",F2FS_MAGIC,f2fs_mount,f2fs_identify,true);
REGISTER_FILESYSTEM_DRIVER(f2fs_driver);

int f2fs_readonly_probe(gendisk*disk){
	filesystem*fs=zalloc(sizeof(*fs));
	file*root=zalloc(sizeof(*root));
	size_t bytes=0;
	int r=ENOMEM,cleanup;
	if(!fs||!root)goto out;
	fs->source=disk,fs->drv=&f2fs_driver,fs->anonymous=true,fs->mount_flags=MS_RDONLY;
	memcpy(fs->mount_options,"ro,clean_checkpoint",sizeof("ro,clean_checkpoint"));
	r=f2fs_mount(fs,root);
	log_info("strict metadata mount r=%d",r);
	if(!r){
		optical_node*node=root->userdata;
		f2fs_inode*inode=node->private;
		if(inode->encrypted)r=ENOKEY;
		for(size_t i=0;!r&&i<MIN(inode->entry_count,64U);i++){
			f2fs_dirent*e=&inode->entries[i];
			size_t n=strlen(e->name);
			if(n>16384U-bytes){r=EFBIG;break;}
			bytes+=n;
			/* Escape controls so disk names cannot forge audit records. */
			char name[FILE_NAME_MAX*4U];
			size_t at=0;
			static const char hex[]="0123456789abcdef";
			for(size_t j=0;j<n;j++){
				unsigned char c=e->name[j];
				if(c<32U||c>=127U||c=='\\'){
					name[at++]='\\';name[at++]='x';name[at++]=hex[c>>4];name[at++]=hex[c&15U];
				}else name[at++]=c;
			}
			name[at]=0;
			log_info("metadata root entry=%zu ino=%u type=%u name=%s",i,e->ino,e->type,name);
			crypto_memzero(name,sizeof(name));
		}
		if(!r)log_info("metadata root listed=%zu truncated=%u",MIN(inode->entry_count,64U),inode->truncated);
		optical_close(root);
		cleanup=optical_umount(fs);
		if(!r)r=cleanup;
	}
out:
	if(root)crypto_memzero(root,sizeof(*root));
	if(fs)crypto_memzero(fs,sizeof(*fs));
	free(root);free(fs);
	return r;
}
