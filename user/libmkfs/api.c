/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"formatter.h"
#include"internal.h"
#include"ext4-grow.h"
#include<kernel/fs/ext4-profile.h>
#include<fcntl.h>
#include<stdio.h>
#include<sys/ioctl.h>
#include<sys/stat.h>

static uint64_t profile_mask(enum mkfs_fs_type filesystem){
	switch(filesystem){
		case MKFS_FS_EXT4:return MKFS_PROFILE_BIT(MKFS_FS_PROFILE_EXT4_AUTOINSTALL)|
			MKFS_PROFILE_BIT(MKFS_FS_PROFILE_ANDROID_STOCK)|
			MKFS_PROFILE_BIT(MKFS_FS_PROFILE_ANDROID_METADATA_CSUM);
		case MKFS_FS_EXFAT:return MKFS_PROFILE_BIT(MKFS_FS_PROFILE_EXFAT);
		case MKFS_FS_F2FS:return MKFS_PROFILE_BIT(MKFS_FS_PROFILE_F2FS);
		default:return 0;
	}
}

static const ext4_write_profile*ext4_profile(enum mkfs_fs_profile profile){
	switch(profile){
		case MKFS_FS_PROFILE_EXT4_AUTOINSTALL:return ext4_install_profile();
		case MKFS_FS_PROFILE_ANDROID_STOCK:return ext4_android_profile(EXT4_ANDROID_STOCK);
		case MKFS_FS_PROFILE_ANDROID_METADATA_CSUM:
			return ext4_android_profile(EXT4_ANDROID_METADATA_CSUM);
		default:return NULL;
	}
}

int mkfs_query(enum mkfs_fs_type filesystem,enum mkfs_fs_profile profile,
mkfs_format_info*info){
	uint64_t mask=profile_mask(filesystem);
	if(!info||info->struct_size<offsetof(mkfs_format_info,capabilities)||!mask)
		return -EINVAL;
	if(profile<0||profile>=64)return -EINVAL;
	if(profile!=MKFS_FS_PROFILE_UNSPECIFIED&&
	   !(mask&MKFS_PROFILE_BIT(profile)))return -EOPNOTSUPP;
	info->supported_profiles=mask;
	if(info->struct_size>=offsetof(mkfs_format_info,reserved))
		info->capabilities=profile==MKFS_FS_PROFILE_UNSPECIFIED?0:
			(MKFS_SUPPORT_FORMAT|(filesystem==MKFS_FS_EXT4?MKFS_SUPPORT_GROW:0));
	if(info->struct_size>=sizeof(*info))info->reserved=0;
	return 0;
}

int mkfs_mount_policy(enum mkfs_fs_type filesystem,enum mkfs_fs_profile profile,
const char**mount_type,const char**mount_options){
	uint64_t mask=profile_mask(filesystem);
	if(!mount_type||!mount_options||profile<=MKFS_FS_PROFILE_UNSPECIFIED||
	   profile>=64)return -EINVAL;
	if(!(mask&MKFS_PROFILE_BIT(profile)))return -EOPNOTSUPP;
	switch(filesystem){
		case MKFS_FS_EXT4:
			*mount_type="ext4";
			*mount_options=ext4_profile(profile)->mount_options;
			return 0;
		case MKFS_FS_EXFAT:*mount_type="exfat";break;
		case MKFS_FS_F2FS:*mount_type="f2fs";break;
		default:return -EOPNOTSUPP;
	}
	*mount_options="ro";
	return 0;
}

static int validate_options(const mkfs_format_options*options,mkfs_format_options*normalized){
	const uint8_t*bytes=(const uint8_t*)options;
	size_t start=offsetof(mkfs_format_options,reserved);
	if(!options||options->struct_size<offsetof(mkfs_format_options,size_bytes))
		return EINVAL;
	if(options->struct_size>sizeof(*options))return E2BIG;
	for(size_t offset=start;offset<options->struct_size&&offset<sizeof(*options);offset++)
		if(bytes[offset])return EINVAL;
	memset(normalized,0,sizeof(*normalized));
	memcpy(normalized,options,options->struct_size<sizeof(*options)?
		options->struct_size:sizeof(*options));
	if(normalized->profile<=MKFS_FS_PROFILE_UNSPECIFIED||normalized->profile>=64)
		return EINVAL;
	if(!(profile_mask(normalized->filesystem)&MKFS_PROFILE_BIT(normalized->profile)))
		return EOPNOTSUPP;
	return 0;
}

static int open_disk(int fd,const mkfs_format_options*options,mkfs_disk*disk){
	struct stat statbuf;
	int flags,error;
	if(geteuid()!=0)return EPERM;
	if(fstat(fd,&statbuf)<0)return errno;
	if(!S_ISBLK(statbuf.st_mode))return ENOTBLK;
	flags=fcntl(fd,F_GETFL);
	if(flags<0)return errno;
	if((flags&O_ACCMODE)!=O_RDWR)return EBADF;
	disk->fd=fd;
	if(ioctl(fd,MKFS_BLKSSZGET,&disk->sector)<0||
	   ioctl(fd,MKFS_BLKGETSIZE64,&disk->bytes)<0)return errno;
	if((disk->sector!=512&&disk->sector!=4096)||disk->bytes>INT64_MAX||
	   disk->bytes%disk->sector)return EINVAL;
	if(!options->target_size_bytes)return EINVAL;
	if(options->target_size_bytes!=disk->bytes)return EINVAL;
	error=mkfs_target_validate(fd,options->target_start_bytes,
		options->target_size_bytes);
	if(error)return error;
	if(options->size_bytes){
		if(options->size_bytes>disk->bytes||
		   options->size_bytes%disk->sector||
		   (options->filesystem!=MKFS_FS_EXFAT&&options->size_bytes%4096))
			return EINVAL;
		disk->bytes=options->size_bytes;
	}
	if(options->filesystem!=MKFS_FS_EXFAT&&disk->bytes%4096)return EINVAL;
	return 0;
}

static int report_error(int error,char*buffer,size_t size){
	if(buffer&&size){
		if(error)snprintf(buffer,size,"%s",strerror(error));
		else buffer[0]='\0';
	}
	return -error;
}

static int report_cleanup_error(const char*operation,int error,int cleanup,
char*buffer,size_t size){
	if(buffer&&size)
		snprintf(buffer,size,"%s failed (%s); cleanup failed (%s); "
			"target may remain mountable",operation,strerror(error),
			strerror(cleanup));
	return -EUCLEAN;
}

int mkfs_format_fd(int fd,const mkfs_format_options*options,
char*error_buffer,size_t error_buffer_size){
	mkfs_disk disk={0};
	mkfs_format_options normalized;
	const ext4_write_profile*format_profile=NULL;
	bool opened=false;
	int error=validate_options(options,&normalized);
	options=&normalized;
	if(!error)error=open_disk(fd,options,&disk);
	if(!error)opened=true;
	if(!error&&options->filesystem==MKFS_FS_EXT4)
		format_profile=ext4_profile(options->profile);
	if(!error){
		switch(options->filesystem){
			case MKFS_FS_EXT4:error=mkfs_ext4_format(&disk,options->profile);break;
			case MKFS_FS_EXFAT:error=mkfs_exfat_format(&disk,0);break;
			case MKFS_FS_F2FS:error=mkfs_f2fs_format(&disk,0);break;
			default:error=EOPNOTSUPP;break;
		}
	}
	if(!error&&fsync(fd)<0)error=errno;
	if(error&&opened&&disk.dirty){
		int cleanup;
		if(options->filesystem==MKFS_FS_EXT4){
			if(format_profile)cleanup=mkfs_ext4_format_invalidate(&disk,
				!!(format_profile->ro_compat&EXT4_PROFILE_RO_SPARSE_SUPER));
			else cleanup=EINVAL;
		}else cleanup=mkfs_invalidate(&disk,options->filesystem);
		if(cleanup)return report_cleanup_error("format",error,cleanup,
			error_buffer,error_buffer_size);
	}
	return report_error(error,error_buffer,error_buffer_size);
}

int mkfs_grow_fd(int fd,const mkfs_format_options*options,
char*error_buffer,size_t error_buffer_size){
	mkfs_disk disk={0};
	mkfs_format_options normalized;
	ext4_grow_geometry geometry={0};
	const ext4_write_profile*profile=NULL;
	bool opened=false;
	int error=validate_options(options,&normalized);
	options=&normalized;
	if(!error&&options->filesystem!=MKFS_FS_EXT4)error=EOPNOTSUPP;
	if(!error)error=open_disk(fd,options,&disk);
	if(!error)opened=true;
	if(!error)profile=ext4_profile(options->profile);
	if(!error)error=mkfs_ext4_growth_geometry(&disk,&geometry);
	if(!error&&!ext4_write_profile_matches(profile,geometry.compat,
	   geometry.incompat,geometry.ro_compat))error=EOPNOTSUPP;
	if(!error){
		error=mkfs_ext4_grow(&disk);
	}
	if(!error&&fsync(fd)<0)error=errno;
	if(error&&opened&&disk.old_metadata_dirty){
		int cleanup=mkfs_ext4_growth_invalidate(&disk,&geometry);
		if(cleanup)return report_cleanup_error("grow",error,cleanup,
			error_buffer,error_buffer_size);
	}
	if(error==EOPNOTSUPP&&options&&options->filesystem==MKFS_FS_EXT4){
		if(error_buffer&&error_buffer_size)
			snprintf(error_buffer,error_buffer_size,
				"unsupported ext4 profile or growth; shrink and meta_bg are unsupported");
		return -error;
	}
	return report_error(error,error_buffer,error_buffer_size);
}
