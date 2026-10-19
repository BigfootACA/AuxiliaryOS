/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "erofs"
#include"erofs.h"
#include<kernel/core/log.h>

/* erofs_super_block field offsets. */
#define SB_FEATURE_COMPAT 8U
#define SB_BLOCK_BITS 12U
#define SB_ROOT_NID 14U
#define SB_EPOCH 24U
#define SB_FIXED_NSEC 32U
#define SB_BLOCKS 36U
#define SB_META_BLKADDR 40U
#define SB_VOLUME_NAME 64U
#define SB_FEATURE_INCOMPAT 80U
#define SB_COMPR_ALGS 84U
#define SB_DIR_BLOCK_BITS 90U

static int erofs_probe(optical_super*super){
	uint8_t sb[EROFS_SUPER_SIZE];
	erofs_volume*volume;
	uint32_t incompat;
	uint8_t bits,dir_bits;
	int r;
	if((r=optical_read(super,EROFS_SUPER_OFFSET,sb,sizeof(sb))))return r;
	if(optical_le32(sb)!=EROFS_MAGIC)return EINVAL;
	bits=sb[SB_BLOCK_BITS];
	dir_bits=sb[SB_DIR_BLOCK_BITS];
	incompat=optical_le32(sb+SB_FEATURE_INCOMPAT);
	if(bits<9U||bits>16U||dir_bits>4U||bits+dir_bits>16U){
		log_warn("%s: unsupported block size 2^%u",super->disk->name,bits);
		return EINVAL;
	}
	if(incompat&~EROFS_INCOMPAT_SUPPORTED){
		log_warn("%s: unsupported incompatible features 0x%x",super->disk->name,incompat&~EROFS_INCOMPAT_SUPPORTED);
		return ENOTSUP;
	}
	/* With compression configs the bitmap names the algorithms in use; only LZ4 is decoded. */
	if((incompat&EROFS_INCOMPAT_COMPR_CFGS)&&(optical_le16(sb+SB_COMPR_ALGS)&~(1U<<EROFS_COMPRESSION_LZ4))){
		log_warn("%s: unsupported compression algorithms 0x%x",super->disk->name,optical_le16(sb+SB_COMPR_ALGS));
		return ENOTSUP;
	}
	if(!(volume=zalloc(sizeof(*volume))))return ENOMEM;
	super->private=volume;
	volume->block_bits=bits;
	volume->block_size=1U<<bits;
	volume->directory_block_size=volume->block_size<<dir_bits;
	volume->meta_offset=(uint64_t)optical_le32(sb+SB_META_BLKADDR)<<bits;
	volume->epoch=(int64_t)optical_le64(sb+SB_EPOCH);
	volume->fixed_nsec=optical_le32(sb+SB_FIXED_NSEC);
	volume->incompat=incompat;
	super->block_size=volume->block_size;
	super->blocks=optical_le32(sb+SB_BLOCKS);
	if(!super->blocks||super->blocks>super->bytes>>bits||volume->meta_offset>=super->bytes)return EINVAL;
	memcpy(super->label,sb+SB_VOLUME_NAME,16U);
	super->label[16]=0;
	if((r=erofs_load(super,optical_le16(sb+SB_ROOT_NID),&super->root)))return r;
	if(super->root->type!=FILE_FOLDER)return EIO;
	super->root->ino=1;
	return 0;
}

static void erofs_destroy(optical_super*super){
	free(super->private);
	super->private=NULL;
}

static const optical_format erofs_format={
	.probe=erofs_probe,
	.next=erofs_next,
	.load=erofs_load,
	.destroy=erofs_destroy,
	.case_insensitive=false,
};

static int erofs_mount(filesystem*fs,file*root){
	return optical_mount(fs,root,&erofs_format);
}

static int erofs_identify(void*source,bool*match){
	uint8_t magic[4];
	int r;
	if(!match)return EINVAL;
	*match=false;
	if(!(r=optical_probe_read(source,EROFS_SUPER_OFFSET,magic,sizeof(magic))))*match=optical_le32(magic)==EROFS_MAGIC;
	return r;
}

static fs_driver erofs_driver=OPTICAL_DRIVER("erofs",EROFS_MAGIC,erofs_mount,erofs_identify);
REGISTER_FILESYSTEM_DRIVER(erofs_driver);
