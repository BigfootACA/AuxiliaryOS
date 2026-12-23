/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include"fat-selftest-private.h"
#include<stdio.h>
#include<kernel/core/driver.h>
#include<kernel/firmware/firmware.h>
#include<kernel/mm/vma.h>
#include<kernel/ns/capable.h>
#include<kernel/remoteproc/remoteproc.h>
#include<kernel/storage/block-registry.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/fixture-alloc.h>

static __attribute__((noinline)) bool fat_test_label_link(const char*label,const char*name){
	char path[FILE_PATH_MAX],target[FILE_PATH_MAX],value[FILE_PATH_MAX];
	size_t used=0;
	snprintf(path,sizeof(path),"disk/by-label/%s",label);
	snprintf(target,sizeof(target),"/dev/%s",name);
	selftest_wait_loop_state("FAT label symlink matches its disk","path=%s target=%s matches=0",path,target){
		if(!devfs_readlink(path,value,sizeof(value),&used)&&used<sizeof(value)){
			value[used]=0;
			if(!strcmp(value,target))return true;
		}
		task_msleep(50);
	}
}

static bool fat_test_node_index(fat_super*sb){
	size_t locations=0,inodes=0;
	for(size_t bucket=0;bucket<sb->node_buckets;bucket++){
		for(fat_node*node=sb->location_index[bucket];node;node=node->location_next)
			if(++locations>sb->node_count)return false;
		for(fat_node*node=sb->inode_index[bucket];node;node=node->inode_next)
			if(++inodes>sb->node_count)return false;
	}
	if(locations!=sb->node_count||inodes!=sb->node_count)return false;
	for(fat_node*node=sb->nodes;node;node=node->next){
		if(node->root)continue;
		size_t seen=0;
		for(size_t bucket=0;bucket<sb->node_buckets;bucket++)
			for(fat_node*entry=sb->location_index[bucket];entry;entry=entry->location_next)
				if(entry==node)seen++;
		if(seen!=1)return false;
		if(!node->unlinked){
			fat_dirent de={0};
			de.parent_cluster=node->parent_cluster,de.index=node->dir_index;
			if(fat_dirent_ino_locked(sb,&de)!=node->ino)return false;
		}
	}
	return true;
}

static int fat_test_relocate_index(fat_kind kind){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super*sb;
	file*source=NULL,*folder=NULL,*lookup=NULL,*temporary=NULL;
	file_dirent_info info;
	char name[FILE_NAME_MAX];
	bool found=false;
	int r=ENOMEM;
	if(!td)return r;
	if((r=fat_test_disk_init(td,kind)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=fat_test_create(mount.root,"SOURCE.TXT",&source)))goto out;
	if((r=file_create(mount.root,&folder,"DEST",FILE_RW|FILE_DIR,0700)))goto out;
	fat_test_check(fat_file_node(source)->parent_cluster==0,"FAT fixed root records parent cluster zero");
	if((r=file_rename(source,folder,"MOVED.TXT")))goto out;
	if((r=file_lookup(folder,&lookup,"MOVED.TXT",FILE_READ)))goto out;
	fat_test_check(fat_file_node(source)==fat_file_node(lookup)&&source->ino==lookup->ino,
		"FAT relocation and lookup preserve the open node and inode");
	for(size_t index=0;!file_readdir_info(folder,index,name,sizeof(name),&info);index++)
		if(!strcmp(name,"MOVED.TXT")){found=info.ino==source->ino;break;}
	fat_test_check(found,"FAT relocated directory entry reports the open inode");
	for(unsigned index=0;index<140;index++){
		snprintf(name,sizeof(name),"F%07u.TXT",index);
		if((r=fat_test_create(folder,name,&temporary)))goto out;
		file_unref(temporary),temporary=NULL;
	}
	mutex_lock(&sb->lock);
	found=sb->node_buckets>64&&fat_test_node_index(sb);
	mutex_unlock(&sb->lock);
	fat_test_check(found,"FAT relocation index remains consistent after rehash");
	if((r=file_remove(lookup)))goto out;
	file_unref(lookup),lookup=NULL;
	file_unref(source),source=NULL;
	mutex_lock(&sb->lock);
	found=fat_test_node_index(sb);
	mutex_unlock(&sb->lock);
	fat_test_check(found,"FAT relocation index remains consistent after unlink and final close");
out:
	if(temporary)file_unref(temporary);
	if(lookup)file_unref(lookup);
	if(source)file_unref(source);
	if(folder)file_unref(folder);
	if(mount.fs){int close_r=fat_test_mount_close(&mount);if(!r)r=close_r;}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int fat_test_large_directory(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_super view={0},*sb;
	file_dirent_info info;
	file*opened=NULL;
	char name[FILE_NAME_MAX],expected[16],raw_name[12];
	uint8_t sector[BLOCK_SECTOR_SIZE];
	size_t count=0;
	unsigned reads;
	int r=ENOMEM;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	view.disk=&td->disk;
	for(uint32_t cluster=2;cluster<66;cluster++){
		if((r=fat_test_image_entry(td,FAT_KIND_32,cluster,cluster==65?0x0fffffff:cluster+1)))goto out;
		memzero(sector,sizeof(sector));
		for(unsigned slot=0;slot<16;slot++){
			snprintf(raw_name,sizeof(raw_name),"F%07uTXT",(cluster-2)*16+slot);
			memcpy(sector+slot*32,raw_name,11);
			sector[slot*32+11]=FAT_ATTR_ARCHIVE;
		}
		if((r=fat_raw_write(&view,(1072U+cluster-2U)*BLOCK_SECTOR_SIZE,sector,sizeof(sector))))goto out;
	}
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	reads=td->reads;
	for(size_t index=0;index<1024;index++){
		if((r=file_readdir_info(mount.root,index,name,sizeof(name),&info)))goto out;
		snprintf(expected,sizeof(expected),"F%07u.TXT",(unsigned)index);
		if(strcmp(name,expected)||info.type!=FILE_DT_REG){r=EIO;goto out;}
	}
	for(fat_node*node=sb->nodes;node;node=node->next)count++;
	fat_test_check(count==1,"large FAT directory enumeration does not cache children");
	fat_test_check(td->reads-reads<256,"large FAT directory enumeration reads a bounded number of sectors");
	fat_test_check(!file_readdir_info(mount.root,10,name,sizeof(name),&info)&&!strcmp(name,"F0000010.TXT")&&
		!file_readdir_info(mount.root,0,name,sizeof(name),&info)&&!strcmp(name,"F0000000.TXT")&&
		!file_readdir_info(mount.root,1,name,sizeof(name),&info)&&!strcmp(name,"F0000001.TXT"),
		"FAT directory cursor supports nonsequential and resumed reads");
	if((r=file_readdir_info(mount.root,1023,name,sizeof(name),&info)))goto out;
	if((r=file_lookup(mount.root,&opened,name,FILE_READ)))goto out;
	fat_test_check(opened->ino==info.ino,"FAT directory inode matches lookup after enumeration");
	file_unref(opened),opened=NULL;
	for(size_t index=0;index<140;index++){
		if((r=file_readdir_info(mount.root,index,name,sizeof(name),&info)))goto out;
		if((r=file_lookup(mount.root,&opened,name,FILE_READ)))goto out;
		if(opened->ino!=info.ino){r=EIO;goto out;}
		file_unref(opened),opened=NULL;
	}
	fat_test_check(sb->node_count==141,"FAT node index grows while preserving directory inode identities");
	if((r=file_lookup(mount.root,&opened,"F0000000.TXT",FILE_READ)))goto out;
	if((r=file_readdir_info(mount.root,0,name,sizeof(name),&info)))goto out;
	if((r=file_remove(opened)))goto out;
	fat_test_check(!file_readdir_info(mount.root,1,name,sizeof(name),&info)&&!strcmp(name,"F0000002.TXT"),
		"FAT directory mutation invalidates the enumeration cursor");
out:
	if(opened)file_unref(opened);
	if(mount.fs)fat_test_mount_close(&mount);
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int fat_test_metadata32(bool end,bool invalid){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_super view={0};
	fs_volume_metadata metadata;
	uint8_t boot[512],first[512],second[512],next[4];
	bool published=false;
	int r=ENOMEM;
	if(!td)return r;
	if((r=fat_test_disk_init(td,FAT_KIND_32))!=0)goto out;
	view.disk=&td->disk;
	if((r=fat_raw_read(&view,0,boot,sizeof(boot)))!=0)goto out;
	fat_put_le16(boot+40,invalid?0x0082U:0x0081U);
	boot[66]=0x29U,boot[67]=0x34U;
	memcpy(boot+71,end?"BOOTLABEL  ":"NO NAME    ",11U);
	if((r=fat_raw_write(&view,0,boot,sizeof(boot)))!=0)goto out;
	fat_put_le32(next,3U);
	if((r=fat_raw_write(&view,(32U+520U)*512U+8U,next,sizeof(next)))!=0)goto out;
	fat_put_le32(next,0x0fffffffU);
	if((r=fat_raw_write(&view,(32U+520U)*512U+12U,next,sizeof(next)))!=0)goto out;
	memzero(first,sizeof(first));
	if(!end)for(size_t offset=0;offset<sizeof(first);offset+=32U)first[offset]=0xe5U;
	memzero(second,sizeof(second));
	memcpy(second,end?"STALE      ":"ACTIVEFAT  ",11U);
	second[11]=FAT_ATTR_VOLUME;
	if((r=fat_raw_write(&view,1072U*512U,first,sizeof(first)))!=0)goto out;
	if((r=fat_raw_write(&view,1073U*512U,second,sizeof(second)))!=0)goto out;
	r=fat_probe_metadata(&td->disk,&metadata);
	if(invalid){
		fat_test_check(r==ENOENT&&!metadata.label[0],"reject an out-of-range FAT32 active FAT");
		r=0;
		goto out;
	}
	if(r)goto out;
	fat_test_check(!strcmp(metadata.label,end?"BOOTLABEL":"ACTIVEFAT"),
		end?"stop the complete FAT32 directory at its end marker":
		"follow the active FAT past deleted root directory entries");
	strlcpy(td->disk.name,end?"fat32-label-end":"fat32-label-active",sizeof(td->disk.name));
	td->disk.dev=makedev(243,end?64:48);
	td->disk.registered=false,td->disk.no_partition_scan=true;
	if((r=add_disk(&td->disk))!=0)goto out;
	published=true;
	fat_test_check(fat_test_label_link(end?"BOOTLABEL":"ACTIVEFAT",td->disk.name),
		end?"publish the boot-label fallback after a FAT32 directory end":
		"publish by-label from the active FAT32 root cluster chain");
	if(end){
		size_t used;
		char value[64];
		fat_test_check(devfs_readlink("disk/by-label/STALE",value,sizeof(value),&used)==ENOENT,
			"never publish a stale volume label after the FAT32 directory end");
	}
out:
	if(published){
		int removed=del_disk(&td->disk);
		if(removed)return r?:removed;
	}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int fat_test_rename(file*root){
	static const char old_name[]="before rename.txt";
	static const char new_name[]="renamed result.txt";
	static const char payload[]="rename-data";
	file*fo=NULL,*check_file=NULL,*replacement=NULL;
	char data[sizeof(payload)];
	char name[FILE_NAME_MAX];
	file_dirent_info info;
	bool found=false;
	uint32_t old_index;
	size_t done=0;
	int r=0;
	if(unlikely((r=fat_test_create(root,old_name,&fo))!=0))goto out;
	old_index=fat_file_node(fo)->dir_index;
	if(unlikely((r=file_write(fo,payload,sizeof(payload),&done))!=0)||done!=sizeof(payload))goto out;
	fat_test_check(file_rename(fo,root,new_name)==0,"rename publishes the destination before deleting the source");
	fat_test_check(file_lookup(root,&check_file,old_name,FILE_READ)==ENOENT,"rename removes the old long name");
	if(check_file)file_unref(check_file),check_file=NULL;
	fat_test_check(file_lookup(root,&check_file,new_name,FILE_READ)==0,"rename creates the new long name");
	if(check_file){
		memzero(data,sizeof(data));
		fat_test_check(check_file->ino==fo->ino,"FAT rename preserves the inode identity");
		fat_test_check(
			file_read(check_file,data,sizeof(data),&done)==0&&done==sizeof(data)&&!memcmp(data,payload,sizeof(data)),
			"rename preserves file contents"
		);
	}
	for(size_t index=0;!file_readdir_info(root,index,name,sizeof(name),&info);index++)
		if(!strcmp(name,new_name)){
			found=info.ino==fo->ino;
			break;
		}
	fat_test_check(found,"FAT enumeration preserves the renamed inode identity");
	if(unlikely((r=fat_test_create(root,old_name,&replacement))!=0))goto out;
	fat_test_check(fat_file_node(replacement)->dir_index==old_index,"FAT test reuses the renamed directory slot");
	fat_test_check(replacement->ino!=fo->ino,"reusing a renamed FAT slot assigns a distinct inode");
	found=false;
	for(size_t index=0;!file_readdir_info(root,index,name,sizeof(name),&info);index++)
		if(!strcmp(name,old_name)){
			found=info.ino==replacement->ino;
			break;
		}
	fat_test_check(found,"FAT enumeration reports the reused slot inode");
	if((r=file_remove(replacement)))goto out;
out:
	if(replacement)file_unref(replacement);
	if(check_file)file_unref(check_file);
	if(fo)file_unref(fo);
	return r;
}

static int fat_test_verify_persistence(file*root){
	static const char lfn[]="A long VFAT filename spanning several slots.txt";
	static const char renamed[]="renamed result.txt";
	static const char lfn_data[]="long-name-data";
	static const char renamed_data[]="rename-data";
	static const uint8_t sparse_tail[]={0xde,0xad,0xbe,0xef,0x5a};
	const size_t sparse_offset=2*BLOCK_SECTOR_SIZE+17;
	file*fo=NULL;
	uint8_t*data=NULL;
	size_t i,size,done;
	int r=0;
	if(unlikely(!(data=malloc(1400))))RET(ENOMEM);
	if(unlikely((r=file_lookup(root,&fo,"cross.bin",FILE_READ))!=0))goto out;
	fat_test_check(file_get_size(fo,&size)==0&&size==900,"remount keeps the truncated file size");
	memset(data,0xa5,900),done=0;
	fat_test_check(file_read(fo,data,900,&done)==0&&done==900,"remount reads the cross-cluster file");
	for(i=0;i<600&&data[i]==fat_test_pattern(i);i++);
	fat_test_check(i==600,"remount keeps cross-cluster payload bytes");
	fat_test_check(fat_test_is_zero(data+600,300),"remount keeps the zero-filled truncate tail");
	file_unref(fo),fo=NULL;
	if(unlikely((r=file_lookup(root,&fo,"sparse.bin",FILE_READ))!=0))goto out;
	memset(data,0xa5,sparse_offset+sizeof(sparse_tail)),done=0;
	fat_test_check(
		file_read(fo,data,sparse_offset+sizeof(sparse_tail),&done)==0&&done==sparse_offset+sizeof(sparse_tail)&&
		fat_test_is_zero(data,sparse_offset)&&!memcmp(data+sparse_offset,sparse_tail,sizeof(sparse_tail)),
		"remount keeps sparse zero filling and tail data"
	);
	file_unref(fo),fo=NULL;
	if(unlikely((r=file_lookup(root,&fo,lfn,FILE_READ))!=0))goto out;
	memzero(data,sizeof(lfn_data)),done=0;
	fat_test_check(
		file_read(fo,data,sizeof(lfn_data),&done)==0&&done==sizeof(lfn_data)&&!memcmp(data,lfn_data,sizeof(lfn_data)),
		"remount reconstructs and reads the VFAT long name"
	);
	file_unref(fo),fo=NULL;
	if(unlikely((r=file_lookup(root,&fo,renamed,FILE_READ))!=0))goto out;
	memzero(data,sizeof(renamed_data)),done=0;
	fat_test_check(
		file_read(fo,data,sizeof(renamed_data),&done)==0&&done==sizeof(renamed_data)&&!memcmp(data,renamed_data,sizeof(renamed_data)),
		"remount keeps renamed file metadata and contents"
	);
	file_unref(fo),fo=NULL;
	fat_test_check(file_lookup(root,&fo,"before rename.txt",FILE_READ)==ENOENT,"remount does not resurrect the rename source");
	if(fo)file_unref(fo),fo=NULL;
	fat_test_check(file_lookup(root,&fo,"held-open.bin",FILE_READ)==ENOENT,"remount does not resurrect an unlinked file");
out:
	if(fo)file_unref(fo);
	free(data);
	return r;
}

static int fat_test_repeated_claim(fat_test_disk*td,fat_test_mount*mount){
	fat_test_mount other;
	file*alias=NULL;
	int r;
	r=fat_test_mount_open(td,&other);
	fat_test_check(r==EBUSY,"a second FAT mount cannot claim the same disk");
	if(!r)fat_test_mount_close(&other);
	fat_test_check(blk_claimed(&td->disk)&&
		blk_write_protected_range(&td->disk,0,td->disk.capacity)&&
		!blk_write_protected_range_owner(&td->disk,0,td->disk.capacity,mount->fs->userdata),
		"a rejected duplicate claim leaves the original claim intact");
	if(unlikely(!(alias=file_new())))RET(ENOMEM);
	alias->fs=filesystem_ref(mount->fs),alias->type=FILE_FOLDER;
	r=fat_super_mount(mount->fs,alias);
	fat_test_check(r==0&&alias->userdata==mount->root->userdata&&
		!blk_write_protected_range_owner(&td->disk,0,td->disk.capacity,mount->fs->userdata),
		"mounting another root handle reuses the existing superblock claim");
	file_unref(alias);
	return r;
}

static int fat_test_fat12_suite(unsigned fail_after){
	fat_test_disk*td=fixture_alloc(sizeof(*td),&fail_after);
	fat_test_mount*mount=fixture_alloc(sizeof(*mount),&fail_after);
	fat_test_mount*remount=fixture_alloc(sizeof(*remount),&fail_after);
	struct statfs*st=fixture_alloc(sizeof(*st),&fail_after);
	unsigned flushes=0;
	int r=0,close_r;
	if(!td||!mount||!remount||!st){r=ENOMEM;goto out;}
	if(unlikely((r=fat_test_disk_init(td,FAT_KIND_12))!=0))goto out;
	if(unlikely((r=fat_test_mount_open(td,mount))!=0))goto out;
	fat_test_check(((fat_super*)mount->fs->userdata)->kind==FAT_KIND_12,"mount a synthetic FAT12 BPB");
	fat_test_check(
		file_statfs(mount->root,st)==0&&st->f_type==0x4d44&&
		st->f_bsize==BLOCK_SECTOR_SIZE&&st->f_blocks>0&&
		st->f_bfree<=st->f_blocks&&mount->root->ino==1,
		"FAT statfs and root inode expose Linux-compatible identities"
	);
	if(unlikely((r=fat_test_repeated_claim(td,mount))!=0))goto mounted_out;
	if(unlikely((r=fat_test_fat12_entries(mount))!=0))goto mounted_out;
	if(unlikely((r=fat_test_cross_cluster(mount->root))!=0))goto mounted_out;
	if(unlikely((r=fat_test_sparse(mount->root))!=0))goto mounted_out;
	if(unlikely((r=fat_test_lfn(mount->root))!=0))goto mounted_out;
	if(unlikely((r=fat_test_aliases(mount->root))!=0))goto mounted_out;
	if(unlikely((r=fat_test_unlink_open(mount->root))!=0))goto mounted_out;
	if(unlikely((r=fat_test_rename(mount->root))!=0))goto mounted_out;
	flushes=td->flushes;
	fat_test_check(file_sync(mount->root)==0,"sync the synthetic FAT volume");
	fat_test_check(blk_flush(&td->disk)==0&&td->flushes>flushes,"sync reaches the synthetic block backend");
mounted_out:
	close_r=fat_test_mount_close(mount);
	if(!r)r=close_r;
	fat_test_check(!blk_claimed(&td->disk),"unmount releases the FAT disk claim");
	if(r)goto out;
	if(unlikely((r=fat_test_mount_open(td,remount))!=0))goto out;
	fat_test_check(((fat_super*)remount->fs->userdata)->kind==FAT_KIND_12,"remount the persisted synthetic FAT12 image");
	if(unlikely((r=fat_test_verify_persistence(remount->root))!=0))goto remount_out;
remount_out:
	close_r=fat_test_mount_close(remount);
	if(!r)r=close_r;
out:
	if(remount&&remount->fs)fat_test_mount_close(remount);
	if(mount&&mount->fs)fat_test_mount_close(mount);
	if(td)fat_test_disk_destroy(td);
	free(st),free(remount),free(mount),free(td);
	return r;
}

static int fat_test_cycle(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	fat_dirent entry;
	uint8_t deleted[32]={0};
	uint8_t valid[32]={0};
	int r=0,close_r;
	if(!td)return ENOMEM;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_image_entry(td,FAT_KIND_32,2,2)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	memset(deleted,0xe5,16);
	for(unsigned slot=0;slot<16;slot++)
		if((r=fat_dir_slot_write(mount.fs->userdata,mount.root->userdata,slot,deleted))!=0)goto out;
	memset(valid,' ',11),memcpy(valid,"ENTRY      ",11);
	valid[11]=FAT_ATTR_ARCHIVE;
	if((r=fat_dir_slot_write(mount.fs->userdata,mount.root->userdata,0,valid))!=0)goto out;
	r=fat_dir_nth(mount.root->userdata,16,&entry);
	if(r)log_debug("fat cycle scan returned %s",strerror(r));
	fat_test_check(r==ELOOP,
		"cyclic FAT directory chain is rejected while scanning");
	if(r!=ELOOP)r=EIO;
	close_r=fat_test_mount_close(&mount);
	if(!r)r=close_r;
out:
	if(mount.fs)fat_test_mount_close(&mount),mount.fs=NULL;
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int fat_test_bad_dotdot(void){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	file*source=NULL,*target=NULL;
	uint8_t raw[32]={0},before[32]={0},after[32]={0};
	fat_super*sb;
	int r=0,close_r;
	if(!td)return ENOMEM;
	if((r=fat_test_disk_init(td,FAT_KIND_32)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	sb=mount.fs->userdata;
	if((r=file_create(mount.root,&source,"a",FILE_RW|FILE_DIR,0600))!=0)goto out;
	if((r=file_create(mount.root,&target,"target",FILE_RW|FILE_DIR,0600))!=0)goto out;
	if((r=fat_dir_slot_read(sb,fat_file_node(source),1,raw))!=0)goto out;
	raw[0]='.',raw[1]='.',raw[2]='X',raw[11]=FAT_ATTR_DIRECTORY;
	memcpy(before,raw,sizeof(before));
	if((r=fat_dir_slot_write(sb,fat_file_node(source),1,raw))!=0)goto out;
	r=file_rename(source,target,"b");
	if(!r)source=NULL;
	if(r)log_debug("fat bad dotdot rename returned %s",strerror(r));
	fat_test_check(r==EIO,"FAT parent entries must match all 11 short-name bytes");
	if(r==EIO){
		int rr=fat_dir_slot_read(sb,fat_file_node(source),1,after);
		fat_test_check(!rr&&!memcmp(before,after,sizeof(before)),
			"a rejected FAT parent entry keeps its cluster fields unchanged");
	}else r=EIO;
	if(source)file_unref(source),source=NULL;
	if(target)file_unref(target),target=NULL;
	close_r=fat_test_mount_close(&mount);
	if(!r)r=close_r;
out:
	if(source)file_unref(source),source=NULL;
	if(target)file_unref(target),target=NULL;
	if(mount.fs)fat_test_mount_close(&mount),mount.fs=NULL;
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

/* The free count statfs() finds with nothing cached, so from the table itself. */
static int fat_test_recount(file*root,uint64_t*free_count){
	fat_super*sb=root->fs->userdata;
	struct statfs st={0};
	int r;
	mutex_lock_uninterruptible(&sb->lock);
	sb->free_count_valid=false;
	mutex_unlock(&sb->lock);
	if((r=file_statfs(root,&st)))return r;
	*free_count=st.f_bfree;
	return 0;
}

static int fat_test_statfs_dirty(fat_kind kind){
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	file*fo=NULL;
	struct statfs st={0};
	uint64_t before=0,after=0;
	size_t done=0;
	int r=0,close_r;
	if(!td)return ENOMEM;
	if((r=fat_test_disk_init(td,kind)))goto out;
	if((r=fat_test_mount_open(td,&mount)))goto out;
	if((r=fat_test_create(mount.root,"COUNT.BIN",&fo)))goto out;
	if((r=fat_test_recount(mount.root,&before)))goto out;
	if((r=file_write(fo,"x",1,&done)))goto out;
	if((r=fat_test_recount(mount.root,&after)))goto out;
	fat_test_check(done==1&&after+1==before,
		"FAT statfs counts a cluster whose allocation is not written back");
	if((r=file_truncate(fo,0)))goto out;
	if((r=fat_test_recount(mount.root,&after)))goto out;
	fat_test_check(after==before,"FAT statfs counts a freed cluster that is not written back");
	if((r=file_pwrite(fo,0,"y",1)))goto out;
	if((r=file_statfs(mount.root,&st)))goto out;
	fat_test_check(st.f_bfree+1==before,"FAT statfs keeps a recount current across an allocation");
	if((r=fat_test_recount(mount.root,&after)))goto out;
	fat_test_check(after==st.f_bfree,"FAT recount agrees with the maintained free count");
out:
	if(fo)file_unref(fo);
	if(mount.fs){
		close_r=fat_test_mount_close(&mount);
		if(!r)r=close_r;
	}
	fat_test_disk_destroy(td);
	free(td);
	return r;
}

static int fat_test_mount_smoke(
	fat_kind kind,const char*mount_what,const char*remount_what,unsigned fail_after
){
	static const char payload[]="persistent";
	fat_test_disk*td=fixture_alloc(sizeof(*td),&fail_after);
	fat_test_mount*mount=fixture_alloc(sizeof(*mount),&fail_after);
	fat_test_mount*remount=fixture_alloc(sizeof(*remount),&fail_after);
	file*fo=NULL;
	char*data=fixture_alloc(sizeof(payload),&fail_after);
	size_t done=0;
	int r=0,close_r;
	if(!td||!mount||!remount||!data){r=ENOMEM;goto out;}
	if(unlikely((r=fat_test_disk_init(td,kind))!=0))goto out;
	if(unlikely((r=fat_test_mount_open(td,mount))!=0))goto out;
	fat_test_check(((fat_super*)mount->fs->userdata)->kind==kind,mount_what);
	if(unlikely((r=fat_test_create(mount->root,"SMOKE.TXT",&fo))!=0))goto mounted_out;
	if(unlikely((r=file_write(fo,payload,sizeof(payload),&done))!=0)||done!=sizeof(payload))goto mounted_out;
	file_unref(fo),fo=NULL;
mounted_out:
	if(fo)file_unref(fo),fo=NULL;
	close_r=fat_test_mount_close(mount);
	if(!r)r=close_r;
	if(r)goto out;
	if(unlikely((r=fat_test_mount_open(td,remount))!=0))goto out;
	fat_test_check(((fat_super*)remount->fs->userdata)->kind==kind,remount_what);
	if(unlikely((r=file_lookup(remount->root,&fo,"SMOKE.TXT",FILE_READ))!=0))
		goto remounted_out;
	memzero(data,sizeof(payload)),done=0;
	fat_test_check(
		file_read(fo,data,sizeof(payload),&done)==0&&done==sizeof(payload)&&!memcmp(data,payload,sizeof(payload)),
		kind==FAT_KIND_16?"FAT16 fixed-root data survives remount":"FAT32 cluster-root data survives remount"
	);
remounted_out:
	if(fo)file_unref(fo),fo=NULL;
	close_r=fat_test_mount_close(remount);
	if(!r)r=close_r;
out:
	if(fo)file_unref(fo);
	if(remount&&remount->fs)fat_test_mount_close(remount);
	if(mount&&mount->fs)fat_test_mount_close(mount);
	if(td)fat_test_disk_destroy(td);
	free(data),free(remount),free(mount),free(td);
	return r;
}

static void fat_test_init_partition(
	gendisk*partition,fat_test_disk*td,const char*name,const char*label
){
	memzero(partition,sizeof(*partition));
	strlcpy(partition->name,name,sizeof(partition->name));
	strlcpy(partition->part_label,label,sizeof(partition->part_label));
	partition->capacity=td->disk.capacity;
	partition->logical_block_size=td->disk.logical_block_size;
	partition->queue=&td->queue;
	partition->ops=td->disk.ops;
	partition->private=td;
	partition->parent=&td->disk;
}

static int fat_test_rproc_load(remoteproc*rproc,const firmware*fw){
	unsigned*counts=rproc->private;
	if(!fw||!fw->data||!fw->size)return EINVAL;
	counts[0]++;
	return 0;
}

static int fat_test_rproc_start(remoteproc*rproc){
	unsigned*counts=rproc->private;
	counts[1]++;
	return 0;
}

static int fat_test_rproc_stop(remoteproc*rproc){
	unsigned*counts=rproc->private;
	counts[2]++;
	return 0;
}

static int fat_test_firmware_autoboot_failure(void)
{
	static const remoteproc_ops ops = {
		.load = fat_test_rproc_load,
		.start = fat_test_rproc_start,
		.stop = fat_test_rproc_stop,
	};
	device dev = { 0 };
	remoteproc rproc;
	unsigned int counts[3] = { 0 };
	bool registered = false;
	int cleanup, r;

	snprintf(dev.id, sizeof(dev.id), "firmware-autoboot-test");
	r = remoteproc_init(&rproc, &dev, "firmware-autoboot-test", &ops,
			    "qcom/never-present.mdt", counts, true);
	if (r)
		goto out;
	rproc.firmware_fallback = "vfat://[block:partlabel:never-present]/image";
	rproc.firmware_fallback_name = "never-present.mdt";
	r = remoteproc_register(&rproc);
	if (r)
		goto out;
	registered = true;
	r = wait_for_completion(&rproc.autoboot_done);
	if (r)
		goto out;
	if (!fat_test_check(
		remoteproc_get_state(&rproc) == REMOTEPROC_FAILED &&
		rproc.last_error == ENODEV && !counts[0] && !counts[1],
		"autoboot marks missing firmware failed after the storage probe")) {
		r = EIO;
		goto out;
	}
out:
	if (registered) {
		cleanup = remoteproc_unregister(&rproc);
		if (!r)
			r = cleanup;
	}
	return r;
}

static int fat_test_request_firmware_as_unprivileged_process(
	const char*url,const firmware**out
){
	task*t=task_current();
	mm_struct*saved_mm,*test_mm=NULL;
	uint64_t saved_caps;
	int r;
	if(!t)RET(ESRCH);
	saved_mm=t->mm;
	if(!t->mm&&!(test_mm=mm_new()))RET(ENOMEM);
	if(test_mm)t->mm=test_mm;
	saved_caps=t->cap_effective;
	t->cap_effective=0;
	/* usersns: global; this test exercises host firmware authorization. */
	if(!fat_test_check(t->mm&&!task_capable(t,NS_CAP_SYS_ADMIN),
		"exercise an internal firmware open from an unprivileged process context"))
		r=EIO;
	else r=request_firmware(out,url,NULL);
	t->cap_effective=saved_caps;
	if(test_mm){
		t->mm=saved_mm;
		mm_unref(test_mm);
	}
	return r;
}

static int fat_test_firmware_url(void){
	static const char payload[]="firmware-through-unmounted-fat";
	static const remoteproc_ops ops={.load=fat_test_rproc_load,.start=fat_test_rproc_start,.stop=fat_test_rproc_stop};
	device dev={0};
	remoteproc rproc;
	unsigned counts[3]={0};
	fat_test_disk*td=zalloc(sizeof(*td));
	fat_test_mount mount={0};
	gendisk*partition=zalloc(sizeof(*partition));
	const firmware*fw=NULL;
	file*folder=NULL,*fo=NULL;
	size_t done=0;
	bool disk_added=false;
	bool partition_added=false;
	bool registered=false;
	int close_r,r=0;
	if(!td||!partition){
		r=ENOMEM;
		goto out;
	}
	strlcpy(dev.id,"firmware-url-test",sizeof(dev.id));
	if((r=remoteproc_init(&rproc,&dev,"firmware-url-test",&ops,"qcom/selftest-adsp.mdt",counts,false)))goto out;
	rproc.firmware_fallback="vfat://[block:partlabel:modem]/image";
	rproc.firmware_fallback_name="adsp.mdt";
	if((r=remoteproc_register(&rproc)))goto out;
	registered=true;
	r=remoteproc_boot(&rproc);
	if(!fat_test_check(r==EPROBE_DEFER&&rproc.registered&&remoteproc_get_state(&rproc)==REMOTEPROC_OFFLINE&&
		rproc.last_error==EPROBE_DEFER&&!counts[0]&&!counts[1],
		"remoteproc waits for unpublished firmware storage without loading or failing permanently")){
		r=EIO;
		goto out;
	}
	if(unlikely((r=fat_test_disk_init(td,FAT_KIND_12))!=0))goto out;
	if(unlikely((r=fat_test_mount_open(td,&mount))!=0))goto out;
	if(unlikely((r=file_mkdir(mount.root,&folder,"image",S_IRWXU))!=0))goto mounted_out;
	if(unlikely((r=fat_test_create(folder,"adsp.mdt",&fo))!=0))goto mounted_out;
	if(unlikely((r=file_write(fo,payload,sizeof(payload),&done))!=0))goto mounted_out;
	if(unlikely(done!=sizeof(payload))){
		r=EIO;
		goto mounted_out;
	}
mounted_out:
	if(fo)file_unref(fo),fo=NULL;
	if(folder)file_unref(folder),folder=NULL;
	close_r=fat_test_mount_close(&mount);
	if(!r)r=close_r;
	if(r)goto out;
	/* Publish registry entries only; no global VFS mount point is created. */
	td->disk.registered=false;
	if(unlikely((r=add_disk(&td->disk))!=0))goto out;
	disk_added=true;
	fat_test_init_partition(partition,td,"fat-url-modem","modem");
	if(unlikely((r=add_disk(partition))!=0))goto out;
	partition_added=true;
	r=remoteproc_boot(&rproc);
	if(!fat_test_check(!r&&remoteproc_get_state(&rproc)==REMOTEPROC_RUNNING&&counts[0]==1U&&counts[1]==1U,
		"remoteproc retries and boots when its firmware partition appears")){
		r=EIO;
		goto out;
	}
	if((r=remoteproc_shutdown(&rproc)))goto out;
	rproc.firmware_fallback_name="missing.bin";
	r=remoteproc_boot(&rproc);
	if(!fat_test_check(r==ENOENT&&remoteproc_get_state(&rproc)==REMOTEPROC_FAILED&&
		rproc.last_error==ENOENT&&counts[0]==1U&&counts[1]==1U&&counts[2]==1U,
		"an absent image on available storage leaves a clear remoteproc failure")){
		r=EIO;
		goto out;
	}
	r=fat_test_request_firmware_as_unprivileged_process(
		"vfat://[block:partlabel:modem]/image/adsp.mdt",
		&fw
	);
	if(!fat_test_check(
		r==0&&fw&&fw->size==sizeof(payload)&&!memcmp(fw->data,payload,sizeof(payload)),
		"load firmware through an unmounted FAT partition URL"
	))r=EIO;
	if(r)goto out;
	release_firmware(fw),fw=NULL;
	r=request_firmware_in(&fw,"vfat://[block:partlabel:modem]/image/","qcom/adsp.mdt",NULL);
	if(!fat_test_check(
		r==0&&fw&&fw->size==sizeof(payload)&&!memcmp(fw->data,payload,sizeof(payload)),
		"load firmware basename from a partition directory URL"
	))r=EIO;
	if(r)goto out;
	release_firmware(fw),fw=NULL;
	if(!fat_test_check(
		request_firmware_in(&fw,"vfat://[block:partlabel:modem]/image","missing.bin",NULL)==ENOENT&&!fw,
		"missing partition firmware leaves no output reference"
	))r=EIO;
	if(!fat_test_check(
		request_firmware_in(&fw,"vfat://[block:partlabel:modem]/image","..",NULL)==EINVAL&&!fw&&
		request_firmware_in(&fw,"vfat://[block:partlabel:modem]/image","qcom/",NULL)==EINVAL&&!fw,
		"partition firmware rejects directory basenames"
	))r=EIO;
out:
	if(fw)release_firmware(fw);
	if(registered){
		close_r=remoteproc_unregister(&rproc);
		if(close_r)return r?:close_r;
	}
	if(fo)file_unref(fo);
	if(folder)file_unref(folder);
	if(mount.fs){
		close_r=fat_test_mount_close(&mount);
		if(close_r)return r?:close_r;
	}
	if(partition_added){
		for(unsigned attempt=0;;attempt++){
			close_r=del_disk(partition);
			if(close_r!=EBUSY||attempt>=1000U)break;
			task_yield();
		}
		if(close_r)return r?:close_r;
	}
	if(disk_added){
		for(unsigned attempt=0;;attempt++){
			close_r=del_disk(&td->disk);
			if(close_r!=EBUSY||attempt>=1000U)break;
			task_yield();
		}
		if(close_r)return r?:close_r;
	}
	fat_test_disk_destroy(td);
	free(partition);
	free(td);
	return r;
}

int fat_selftest(void){
	int r12,r16,r32,url;
	fat_test_passed=fat_test_failed=0;
	log_info("=== FAT self test start ===");
	for(unsigned fail_after=1;fail_after<=4;fail_after++){
		fat_test_check(fat_test_fat12_suite(fail_after)==ENOMEM,
			"FAT12 fixture allocation failure cleans up and reports ENOMEM");
		fat_test_check(fat_test_mount_smoke(FAT_KIND_16,"","",fail_after)==ENOMEM,
			"FAT smoke fixture allocation failure cleans up and reports ENOMEM");
	}
	r12=fat_test_fat12_suite(0);
	fat_test_check(fat_test_cycle()==EIO||fat_test_cycle()==ELOOP,
		"FAT malformed directory chain cannot loop under the superblock lock");
	fat_test_check(fat_test_bad_dotdot()==EIO||fat_test_bad_dotdot()==ELOOP,
		"FAT malformed parent entries cannot be rewritten during relocation");
	if(r12)log_error("FAT12 regression suite returned %s",strerror(r12));
	fat_test_check(r12==0,"complete FAT12 file and directory regressions");
	r16=fat_test_mount_smoke(FAT_KIND_16,"mount a synthetic FAT16 BPB","remount the persisted FAT16 image",0);
	if(r16)log_error("FAT16 regression suite returned %s",strerror(r16));
	fat_test_check(r16==0,"complete FAT16 fixed-root regression");
	r32=fat_test_mount_smoke(FAT_KIND_32,"mount a synthetic FAT32 BPB","remount the persisted FAT32 image",0);
	if(r32)log_error("FAT32 regression suite returned %s",strerror(r32));
	fat_test_check(r32==0,"complete FAT32 cluster-root regression");
	fat_test_check(fat_test_statfs_dirty(FAT_KIND_12)==0,"complete FAT12 dirty free count regression");
	fat_test_check(fat_test_statfs_dirty(FAT_KIND_16)==0,"complete FAT16 dirty free count regression");
	fat_test_check(fat_test_statfs_dirty(FAT_KIND_32)==0,"complete FAT32 dirty free count regression");
	fat_test_check(fat_test_relocate_index(FAT_KIND_12)==0,"complete FAT12 relocation and rehash regression");
	fat_test_check(fat_test_relocate_index(FAT_KIND_16)==0,"complete FAT16 relocation and rehash regression");
	fat_test_check(fat_test_large_directory()==0,"complete large FAT directory regression");
	url=fat_test_firmware_url();
	for(unsigned iteration=0;!url&&iteration<7U;iteration++)url=fat_test_firmware_url();
	if(url)log_error("FAT firmware URL regression returned %s",strerror(url));
	fat_test_check(url==0,"complete unmounted FAT firmware URL regression");
	fat_test_check(fat_test_metadata32(false,false)==0,"complete active FAT32 label regression");
	fat_test_check(fat_test_metadata32(true,false)==0,"complete FAT32 directory end regression");
	fat_test_check(fat_test_metadata32(false,true)==0,"complete invalid FAT32 active index regression");
	fat_test_check(fat_test_truncated()==0,"complete trimmed read-only FAT image regressions");
	fat_test_check(fat_test_options()==0,"complete FAT mount option regressions");
	fat_test_check(
		fat_test_firmware_autoboot_failure() == 0,
		"complete firmware autoboot failure regression"
	);
	log_info("=== FAT self test: %"FMT_S" passed, %"FMT_S" failed ===",fat_test_passed,fat_test_failed);
	return fat_test_failed?EIO:0;
}
