/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "mtd-core.h"
#include "mtd-objects.h"

static spinlock mtd_lock=spinlock_initiator;
static mtd_info*mtd_devices;
static int mtd_next_index;

int mtd_get_live(mtd_info*mtd){
	int r=0;
	spinlock_lock(&mtd_lock);
	if(!mtd->registered||mtd->unregistering)r=ENODEV;
	else mtd->users++;
	spinlock_unlock(&mtd_lock);
	return r;
}

void mtd_put_live(mtd_info*mtd){
	spinlock_lock(&mtd_lock);
	if(mtd->users)mtd->users--;
	spinlock_unlock(&mtd_lock);
}

static void mtd_unlink_locked(mtd_info*mtd){
	mtd_info**link=&mtd_devices;
	while(*link&&*link!=mtd)link=&(*link)->next;
	if(*link)*link=mtd->next;
	mtd->next=NULL;
}

mtd_info*mtd_get_by_index(int index){
	mtd_info*mtd;
	spinlock_lock(&mtd_lock);
	for(mtd=mtd_devices;mtd&&mtd->index!=index;mtd=mtd->next);
	spinlock_unlock(&mtd_lock);
	return mtd;
}

mtd_info*mtd_get_by_name(const char*name){
	mtd_info*mtd=NULL;
	if(unlikely(!name))return NULL;
	spinlock_lock(&mtd_lock);
	for(mtd=mtd_devices;mtd&&strcmp(mtd->name,name);mtd=mtd->next);
	spinlock_unlock(&mtd_lock);
	return mtd;
}

bool mtd_partition_overlaps(mtd_info*parent,uint64_t offset,uint64_t size){
	mtd_info*mtd;
	bool found=false;
	if(unlikely(!parent||!size||offset>UINT64_MAX-size))return true;
	spinlock_lock(&mtd_lock);
	for(mtd=mtd_devices;mtd;mtd=mtd->next){
		if(mtd->parent!=parent)continue;
		if(mtd->offset>UINT64_MAX-mtd->size)continue;
		if(offset<mtd->offset+mtd->size&&mtd->offset<offset+size){
			found=true;
			break;
		}
	}
	spinlock_unlock(&mtd_lock);
	return found;
}

mtd_info*get_mtd_device(mtd_info*mtd,int index){
	if(mtd)return mtd;
	return mtd_get_by_index(index);
}

mtd_info*get_mtd_device_nm(const char*name){
	return mtd_get_by_name(name);
}

mtd_info*mtd_get_live_by_name(const char*name){
	mtd_info*mtd=NULL;
	if(unlikely(!name))return NULL;
	spinlock_lock(&mtd_lock);
	for(mtd=mtd_devices;mtd&&strcmp(mtd->name,name);mtd=mtd->next);
	if(mtd&&(!mtd->registered||mtd->unregistering))mtd=NULL;
	else if(mtd)mtd->users++;
	spinlock_unlock(&mtd_lock);
	return mtd;
}

int mtd_register(mtd_info*mtd){
	char devname[32],roname[32];
	mtd_info*cur;
	int index,r;
	mode_t mode;
	if(unlikely(!mtd||!mtd->name||!mtd->name[0]||mtd->size==0))RET(EINVAL);
	if(unlikely(strlen(mtd->name)>=FILE_NAME_MAX))RET(ENAMETOOLONG);
	if(unlikely(!mtd->_read||!mtd->writesize))RET(EINVAL);
	if(unlikely((mtd->flags&MTD_WRITEABLE)&&(!mtd->_write||!mtd->_erase)))RET(EINVAL);
	spinlock_lock(&mtd_lock);
	for(cur=mtd_devices;cur;cur=cur->next)if(!strcmp(cur->name,mtd->name))break;
	if(cur||mtd->registered||mtd->unregistering||mtd->users){
		spinlock_unlock(&mtd_lock);
		RET(cur?EEXIST:EBUSY);
	}
	index=mtd_next_index++;
	mtd->index=index;
	mtd->next=mtd_devices;
	mtd_devices=mtd;
	mtd->registered=true;
	spinlock_unlock(&mtd_lock);
	if(
		snprintf(devname,sizeof(devname),"mtd%d",index)<=0||
		snprintf(roname,sizeof(roname),"mtd%dro",index)<=0
	){
		r=EINVAL;
		goto fail;
	}
	mode=S_IRUSR|S_IRGRP|S_IROTH;
	if(mtd->flags&MTD_WRITEABLE)mode|=S_IWUSR|S_IWGRP;
	r=devfs_register(devname,FILE_CHAR,makedev(MTD_CHAR_MAJOR,index*2),mode,&mtd_file_operations,mtd);
	if(unlikely(r))goto fail;
	r=devfs_register(
		roname,FILE_CHAR,makedev(MTD_CHAR_MAJOR,index*2+1),S_IRUSR|S_IRGRP|S_IROTH,
		&mtd_file_operations,mtd
	);
	if(unlikely(r)){
		(void)devfs_unregister(devname,FILE_CHAR,makedev(MTD_CHAR_MAJOR,index*2));
		goto fail;
	}
	mtd_objects_added(mtd);
	return 0;
fail:
	spinlock_lock(&mtd_lock);
	mtd_unlink_locked(mtd);
	mtd->next=NULL;
	mtd->registered=false;
	spinlock_unlock(&mtd_lock);
	return r;
}

int mtd_unregister(mtd_info*mtd){
	mtd_info*cur;
	char devname[32],roname[32];
	int r;
	if(unlikely(!mtd))RET(EINVAL);
	spinlock_lock(&mtd_lock);
	if(!mtd->registered||mtd->unregistering)r=ENODEV;
	else if(mtd->users)r=EBUSY;
	else{
		r=0;
		for(cur=mtd_devices;cur;cur=cur->next)if(cur->parent==mtd){
			r=EBUSY;
			break;
		}
		if(!r)mtd->unregistering=true;
	}
	spinlock_unlock(&mtd_lock);
	if(unlikely(r))return r;
	if(
		snprintf(devname,sizeof(devname),"mtd%d",mtd->index)<=0||
		snprintf(roname,sizeof(roname),"mtd%dro",mtd->index)<=0
	)r=EINVAL;
	else if((r=devfs_unregister(roname,FILE_CHAR,makedev(MTD_CHAR_MAJOR,mtd->index*2+1)))==0){
		r=devfs_unregister(devname,FILE_CHAR,makedev(MTD_CHAR_MAJOR,mtd->index*2));
		if(r)(void)devfs_register(
			roname,FILE_CHAR,makedev(MTD_CHAR_MAJOR,mtd->index*2+1),S_IRUSR|S_IRGRP|S_IROTH,
			&mtd_file_operations,mtd
		);
	}
	if(unlikely(r)){
		spinlock_lock(&mtd_lock);
		mtd->unregistering=false;
		spinlock_unlock(&mtd_lock);
		return r;
	}
	spinlock_lock(&mtd_lock);
	mtd_unlink_locked(mtd);
	mtd->next=NULL;
	mtd->registered=false;
	mtd->unregistering=false;
	spinlock_unlock(&mtd_lock);
	mtd_objects_removed(mtd);
	return 0;
}

int mtd_del_partitions(mtd_info*parent){
	mtd_info*part;
	int r;
	if(unlikely(!parent))RET(EINVAL);
	for(;;){
		spinlock_lock(&mtd_lock);
		for(part=mtd_devices;part&&part->parent!=parent;part=part->next);
		spinlock_unlock(&mtd_lock);
		if(!part)return 0;
		if(unlikely((r=mtd_unregister(part))!=0))return r;
		free((char*)part->name);
		free(part);
	}
}

int mtd_del_partition(mtd_info*parent,int index){
	mtd_info*part;
	int r;
	if(unlikely(!parent||index<0))RET(EINVAL);
	spinlock_lock(&mtd_lock);
	for(part=mtd_devices;part;part=part->next)if(part->parent==parent&&part->index==index)break;
	spinlock_unlock(&mtd_lock);
	if(unlikely(!part))RET(EINVAL);
	if(unlikely((r=mtd_unregister(part))!=0))return r;
	free((char*)part->name);
	free(part);
	return 0;
}

int add_mtd_device(mtd_info*mtd){
	return mtd_register(mtd);
}
