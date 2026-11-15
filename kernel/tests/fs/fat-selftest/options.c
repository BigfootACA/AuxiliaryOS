/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * The options a FAT mount takes, and the permissions the files on the
 * media end up with: the owner the mount names, and the mode the media
 * would otherwise hand to everybody.
 */

#include"../../../fs/fat/fat.h"
#include<stdio.h>
#include"fat-selftest-private.h"

/*
 * Mount the synthetic image with the given options. The options are
 * read before the media is touched, so a refused option is refused
 * whatever the media holds.
 */
static int fat_test_mount_options(
	fat_test_disk*td,const char*options,fat_test_mount*mount
){
	return fat_test_mount_open_options(td,mount,options);
}

/* A malformed owner option is refused rather than read as a number. */
static bool fat_test_option_refused(const char*options){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	bool refused=false;
	int r;
	if(!td)return false;
	if((r=fat_test_disk_init(td,FAT_KIND_16))!=0)goto out;
	if((r=fat_test_mount_options(td,options,&mount))==EINVAL)refused=true;
	if(mount.fs)fat_test_mount_close(&mount);
out:
	fat_test_disk_destroy(td);
	free(td);
	return refused;
}

/* The owner and the mode a file on the media ends up with. */
static bool fat_test_perm(file*fo,uid_t uid,gid_t gid,mode_t mode){
	file_perm perm={0};
	bool ok;
	if(file_get_perm(fo,&perm)!=0){
		file_perm_fini(&perm);
		return false;
	}
	ok=perm.uid==uid&&perm.gid==gid&&perm.mode==mode;
	file_perm_fini(&perm);
	return ok;
}

/*
 * The owner the mount names is the owner of the files on the media,
 * and the mode is the media's own bits narrowed by the mask.
 */
static int fat_test_owner_mode(const char*options,mode_t file_mode,mode_t dir_mode){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	file*fo=NULL,*folder=NULL;
	bool file_ok=false,dir_ok=false;
	int r;
	if(!td){r=ENOMEM;goto out;}
	if((r=fat_test_disk_init(td,FAT_KIND_16))!=0)goto out;
	if((r=fat_test_mount_options(td,options,&mount))!=0)goto out;
	if((r=fat_test_create(mount.root,"owned.bin",&fo))!=0)goto mounted_out;
	file_ok=fat_test_perm(fo,1000,1001,file_mode);
	if((r=file_mkdir(mount.root,&folder,"owned-dir",S_IRWXU))!=0)goto mounted_out;
	dir_ok=fat_test_perm(folder,1000,1001,dir_mode);
mounted_out:
	if(fo)file_unref(fo),fo=NULL;
	if(folder)file_unref(folder),folder=NULL;
	if(mount.fs)fat_test_mount_close(&mount);
out:
	fat_test_disk_destroy(td);
	free(td);
	if(r)return r;
	if(!file_ok)return EIO;
	if(!dir_ok)return EIO;
	return 0;
}

int fat_test_options(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	bool mounted=false;
	int r;
	/*
	 * A number that is not a number is refused: nothing at all is not
	 * zero, and zero is the root owner.
	 */
	fat_test_check(fat_test_option_refused("uid="),"refuse an owner option with no number");
	fat_test_check(fat_test_option_refused("gid="),"refuse a group option with no number");
	fat_test_check(fat_test_option_refused("uid= 7"),"refuse an owner option with a leading space");
	fat_test_check(fat_test_option_refused("gid= 7"),"refuse a group option with a leading space");
	fat_test_check(fat_test_option_refused("uid=+7"),"refuse an owner option with a sign");
	fat_test_check(fat_test_option_refused("gid=+7"),"refuse a group option with a sign");
	fat_test_check(fat_test_option_refused("uid=-1"),"refuse a negative owner option");
	fat_test_check(fat_test_option_refused("gid=-1"),"refuse a negative group option");
	fat_test_check(
		fat_test_option_refused("uid=4294967296"),
		"refuse an owner option beyond the range of a number"
	);
	fat_test_check(
		fat_test_option_refused("gid=4294967296"),
		"refuse a group option beyond the range of a number"
	);
	fat_test_check(fat_test_option_refused("fmask="),"refuse a file mask with no number");
	fat_test_check(fat_test_option_refused("dmask=+2"),"refuse a directory mask with a sign");
	/* A number that is a number is taken. */
	if(!td)return ENOMEM;
	if((r=fat_test_disk_init(td,FAT_KIND_16))!=0)goto out;
	r=fat_test_mount_options(td,"uid=1000,gid=1001",&mount);
	fat_test_check(r==0,"take an owner and a group that are numbers");
	mounted=!r;
	if(mounted){
		fat_super*sb=mount.fs->userdata;
		fat_test_check(sb&&sb->uid==1000&&sb->gid==1001,
			"the mount names the owner of the files on the media");
	}
	if(mount.fs)fat_test_mount_close(&mount),mount.fs=NULL;
out:
	fat_test_disk_destroy(td);
	free(td);
	/*
	 * The media's own bits say everybody may write; the mask narrows
	 * that to the owner the mount named.
	 */
	fat_test_check(
		fat_test_owner_mode("uid=1000,gid=1001",0644,0755)==0,
		"the files on the media are not everybody's to write"
	);
	fat_test_check(
		fat_test_owner_mode("uid=1000,gid=1001,fmask=0077,dmask=0077",0600,0700)==0,
		"the mount may narrow the media's own bits further"
	);
	fat_test_check(
	fat_test_owner_mode("uid=1000,gid=1001,fmask=0022,dmask=0022",0644,0755)==0,
		"the masks the service sends are read the way a shell writes them"
	);
	return 0;
}
