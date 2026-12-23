#include"../fat.h"

static void dir_fail(fat_super*sb,int r){
	fat_io_error(sb,r);
}

/* Not buffered: the entries must be on the media before anything leads to them. */
static int init_dot_entries(fat_node*parent,uint32_t cluster){
	uint8_t raw[2][FAT_DIRENT_SIZE]={0};
	uint32_t up=parent->root?0:parent->start;
	memset(raw[0],' ',11),raw[0][0]='.',raw[0][11]=FAT_ATTR_DIRECTORY;
	fat_put_le16(raw[0]+20,(uint16_t)(cluster>>16));
	fat_put_le16(raw[0]+26,(uint16_t)cluster);
	memset(raw[1],' ',11),raw[1][0]=raw[1][1]='.',raw[1][11]=FAT_ATTR_DIRECTORY;
	fat_put_le16(raw[1]+20,(uint16_t)(up>>16));
	fat_put_le16(raw[1]+26,(uint16_t)up);
	return fat_raw_write(parent->sb,fat_cluster_offset(parent->sb,cluster),raw,sizeof(raw));
}

int fat_dir_create(fat_node*dir,const char*name,bool directory,fat_dirent*out){
	uint32_t cluster=0;
	int r;
	if(unlikely(!dir||!name||!name[0]||!out))RET(EINVAL);
	if(unlikely(dir->sb->crashed))RET(ECANCELED);
	if(unlikely(dir->sb->failed))RET(EIO);
	if(unlikely(dir->sb->read_only))RET(EROFS);
	if(fat_dir_find(dir,name,out)==0)RET(EEXIST);
	if(directory){
		if(unlikely((r=fat_cluster_alloc(dir->sb,&cluster))!=0))RET(r);
		if(unlikely((r=init_dot_entries(dir,cluster))!=0)){
			int free_r;
			dir_fail(dir->sb,r);
			dir->sb->recovery_depth++;
			if((free_r=fat_chain_free(dir->sb,cluster))!=0)dir_fail(dir->sb,free_r);
			dir->sb->recovery_depth--;
			RET(r);
		}
	}
	r=fat_write_new_entry(
		dir,name,directory?FAT_ATTR_DIRECTORY:FAT_ATTR_ARCHIVE,
		cluster,0,NULL,UINT32_MAX,UINT32_MAX,out
	);
	if(r==EIO)dir_fail(dir->sb,r);
	if(r&&cluster){
		dir->sb->recovery_depth++;
		if(fat_chain_free(dir->sb,cluster)!=0)dir_fail(dir->sb,r);
		dir->sb->recovery_depth--;
	}
	return r;
}

int fat_dir_delete(fat_node*dir,const fat_dirent*de){
	uint8_t raw[32];
	uint32_t first,i;
	int r,first_error=0;
	if(unlikely(!dir||!de||de->index<de->lfn_count))RET(EINVAL);
	first=de->index-de->lfn_count;
	/* Delete the short entry first so a partial failure cannot expose debris. */
	if(unlikely((r=fat_dir_slot_read(dir->sb,dir,de->index,raw))!=0)){
		dir_fail(dir->sb,r);
		RET(r);
	}
	raw[0]=0xe5;
	if(unlikely((r=fat_dir_slot_write(dir->sb,dir,de->index,raw))!=0)){
		dir_fail(dir->sb,r);
		log_warn("FAT directory delete failed at slot %u; volume is read-only",de->index);
		RET(r);
	}
	for(i=first;i<de->index;i++){
		if((r=fat_dir_slot_read(dir->sb,dir,i,raw))!=0){
			first_error=r;
			dir_fail(dir->sb,r);
			break;
		}
		raw[0]=0xe5;
		if((r=fat_dir_slot_write(dir->sb,dir,i,raw))!=0){
			first_error=r;
			dir_fail(dir->sb,r);
			break;
		}
	}
	if(first_error)
		log_warn("FAT directory delete stopped; volume is read-only");
	return first_error;
}

static int node_parent(fat_node*node,fat_node*fake){
	memzero(fake,sizeof(*fake));
	fake->sb=node->sb,fake->directory=true,fake->start=node->parent_cluster;
	if(!node->parent_cluster&&node->sb->kind!=FAT_KIND_32)fake->root=true;
	return 0;
}

int fat_dir_update(fat_node*node){
	fat_node parent;
	uint8_t raw[32];
	int r;
	if(unlikely(!node||node->root))RET(EINVAL);
	if(node->unlinked)return 0;
	if(unlikely(node->sb->crashed))RET(ECANCELED);
	if(unlikely(node->sb->failed))RET(EIO);
	node_parent(node,&parent);
	if(unlikely((r=fat_dir_slot_read(node->sb,&parent,node->dir_index,raw))!=0))RET(r);
	if(unlikely(raw[0]==0||raw[0]==0xe5||raw[11]==FAT_ATTR_LFN))RET(ESTALE);
	fat_put_le16(raw+20,(uint16_t)(node->start>>16));
	fat_put_le16(raw+26,(uint16_t)node->start);
	fat_put_le32(raw+28,node->directory?0:node->size);
	return fat_dir_slot_write(node->sb,&parent,node->dir_index,raw);
}

int fat_dir_empty(fat_node*dir){
	fat_dirent de;
	size_t i;
	int r;
	for(i=0;;i++){
		r=fat_dir_nth(dir,i,&de);
		if(r==ENOENT)return 0;
		if(r)RET(r);
		if(strcmp(de.name,".")&&strcmp(de.name,".."))RET(ENOTEMPTY);
	}
}

static int snapshot_slots(
	fat_node*dir,uint32_t first,uint8_t count,uint8_t slots[21][32]
){
	uint32_t i;
	int r;
	for(i=0;i<count;i++)
		if(unlikely((r=fat_dir_slot_read(dir->sb,dir,first+i,slots[i]))!=0))RET(r);
	return 0;
}

static void restore_slots(
	fat_node*dir,uint32_t first,uint8_t count,uint8_t slots[21][32]
){
	uint32_t i;
	int r;
	for(i=0;i<count;i++)if((r=fat_dir_slot_write_recovery(dir->sb,dir,first+i,slots[i]))!=0)
		dir_fail(dir->sb,r);
}

/*
 * The new entry carries the transaction marker while old names remain. Each
 * flush is a state recovery can tell apart, so none of them may be dropped:
 * the marker before the parent link and the removals, and the removals before
 * the marker goes with the next writeback.
 */
int fat_dir_relocate(fat_node*node,fat_node*dir,const char*name,bool replace){
	fat_node old_parent;
	fat_dirent old,newde,existing;
	uint8_t dotdot[32],metadata[32],old_saved[21][32],victim_saved[21][32];
	uint32_t old_up,new_up,old_first=0,victim_first=0,replace_index=UINT32_MAX;
	uint8_t old_count=0,victim_count=0;
	bool moved_dir,has_victim=false,victim_deleted=false,dotdot_changed=false;
	int r;
	if(unlikely(!node||!dir||!name||!name[0]||node->root))RET(EINVAL);
	if(unlikely(node->sb->crashed))RET(ECANCELED);
	if(unlikely(node->sb->failed))RET(EIO);
	if(unlikely(node->sb->read_only))RET(EROFS);
	r=fat_dir_find(dir,name,&existing);
	if(r!=ENOENT&&r)RET(r);
	if(!r&&(
		existing.parent_cluster!=node->parent_cluster||
		existing.index!=node->dir_index
	)){
		if(!replace)RET(EEXIST);
		has_victim=true;
		replace_index=existing.index;
		victim_first=existing.index-existing.lfn_count;
		victim_count=(uint8_t)(existing.lfn_count+1);
		if(unlikely((r=snapshot_slots(
			dir,victim_first,victim_count,victim_saved
		))!=0))RET(r);
	}
	node_parent(node,&old_parent);
	if(unlikely((r=fat_dir_slot_read(node->sb,&old_parent,node->dir_index,metadata))!=0))RET(r);
	old_up=old_parent.start==node->sb->root_cluster?0:old_parent.start;
	new_up=dir->root?0:dir->start;
	moved_dir=node->directory&&old_up!=new_up;
	memzero(&old,sizeof(old));
	old.parent_cluster=node->parent_cluster,old.index=node->dir_index;
	old.lfn_count=node->lfn_count;
	old_first=old.index-old.lfn_count,old_count=(uint8_t)(old.lfn_count+1);
	if(unlikely((r=snapshot_slots(
		&old_parent,old_first,old_count,old_saved
	))!=0))RET(r);
	if(unlikely((r=fat_write_new_entry(
		dir,name,(uint8_t)(node->attr|FAT_ATTR_TRANSACTION),
		node->start,node->size,
		metadata,
		dir->start==node->parent_cluster?node->dir_index:UINT32_MAX,
		replace_index,
		&newde
	))!=0))RET(r);
	if(unlikely((r=fat_flush_media(node->sb))!=0))goto rollback;
	if(unlikely(node->sb->rename_crash_stage==1)){
		fat_mark_crashed(node->sb);
		return ECANCELED;
	}
	if(moved_dir){
		if(unlikely((r=fat_dir_slot_read(node->sb,node,1,dotdot))!=0))goto rollback;
		if(!fat_dotdot_valid(dotdot)){
			r=EIO;
			goto rollback;
		}
		fat_put_le16(dotdot+20,(uint16_t)(new_up>>16));
		fat_put_le16(dotdot+26,(uint16_t)new_up);
		if(unlikely((r=fat_dir_slot_write(node->sb,node,1,dotdot))!=0))goto rollback;
		dotdot_changed=true;
		if(unlikely((r=fat_flush_media(node->sb))!=0))goto rollback;
	}
	if(has_victim){
		victim_deleted=true;
		if(unlikely((r=fat_dir_delete(dir,&existing))!=0))goto rollback;
		/* Without a chain to name the source, a victim means nothing is gone yet. */
		if(!node->start&&unlikely((r=fat_flush_media(node->sb))!=0))goto rollback;
	}
	if(unlikely((r=fat_dir_delete(&old_parent,&old))!=0))goto rollback;
	if(unlikely((r=fat_flush_media(node->sb))!=0))goto rollback;
	if(unlikely(node->sb->rename_crash_stage==2)){
		fat_mark_crashed(node->sb);
		return ECANCELED;
	}
	fat_node_relocate_locked(node,newde.parent_cluster,newde.index);
	node->lfn_count=newde.lfn_count;
	memcpy(node->short_name,newde.short_name,sizeof(node->short_name));
	if(fat_dir_slot_read(node->sb,dir,newde.index,metadata)==0){
		metadata[11]&=(uint8_t)~FAT_ATTR_TRANSACTION;
		fat_put_le16(metadata+20,(uint16_t)(node->start>>16));
		fat_put_le16(metadata+26,(uint16_t)node->start);
		fat_put_le32(metadata+28,node->size);
		if((r=fat_dir_slot_write(node->sb,dir,newde.index,metadata))!=0){
			dir_fail(node->sb,r);
			return r;
		}
	}else{
		dir_fail(node->sb,EIO);
		return EIO;
	}
	return 0;
rollback:
	if(node->sb->crashed)return r;
	node->sb->recovery_depth++;
	if(victim_deleted)restore_slots(dir,victim_first,victim_count,victim_saved);
	if(dotdot_changed){
		fat_put_le16(dotdot+20,(uint16_t)(old_up>>16));
		fat_put_le16(dotdot+26,(uint16_t)old_up);
		{
			int write_r=fat_dir_slot_write_recovery(node->sb,node,1,dotdot);
			if(write_r)fat_io_error(node->sb,write_r);
		}
	}
	restore_slots(&old_parent,old_first,old_count,old_saved);
	{
		int delete_r=fat_dir_delete(dir,&newde);
		if(delete_r)dir_fail(node->sb,delete_r);
	}
	node->sb->recovery_depth--;
	return r;
}

int fat_dir_exchange(fat_node*a,fat_node*b){
	fat_node*node[2]={a,b},parent[2];
	uint8_t entry[2][32],dotdot[2][32],raw[32];
	bool update[2];
	int r;
	for(unsigned i=0;i<2;i++){
		node_parent(node[i],&parent[i]);
		r=fat_dir_slot_read(a->sb,&parent[i],node[i]->dir_index,entry[i]);
		if(r)return r;
		update[i]=node[i]->directory&&a->parent_cluster!=b->parent_cluster;
		if(update[i]){
			if((r=fat_dir_slot_read(a->sb,node[i],1,dotdot[i])))return r;
			if(!fat_dotdot_valid(dotdot[i]))return EIO;
		}
	}
	for(unsigned i=0;i<2;i++){
		/* Keep the name and its case bits with the directory slot. */
		memcpy(raw,entry[i],sizeof(raw));
		raw[11]=entry[1-i][11];
		memcpy(raw+13,entry[1-i]+13,sizeof(raw)-13);
		if((r=fat_dir_slot_write(a->sb,&parent[i],node[i]->dir_index,raw)))goto rollback;
		if(update[i]){
			uint32_t up=parent[1-i].start;
			if(up==a->sb->root_cluster)up=0;
			memcpy(raw,dotdot[i],sizeof(raw));
			fat_put_le16(raw+20,(uint16_t)(up>>16));
			fat_put_le16(raw+26,(uint16_t)up);
			if((r=fat_dir_slot_write(a->sb,node[i],1,raw)))goto rollback;
		}
	}
	uint32_t index=a->dir_index,cluster=a->parent_cluster;
	uint8_t count=a->lfn_count,name[11];
	fat_node_relocate_locked(a,b->parent_cluster,b->dir_index);
	fat_node_relocate_locked(b,cluster,index);
	a->lfn_count=b->lfn_count,b->lfn_count=count;
	memcpy(name,a->short_name,sizeof(name));
	memcpy(a->short_name,b->short_name,sizeof(name));
	memcpy(b->short_name,name,sizeof(name));
	return 0;
rollback:
	a->sb->recovery_depth++;
	for(unsigned i=0;i<2;i++){
		int restore=fat_dir_slot_write_recovery(a->sb,&parent[i],node[i]->dir_index,entry[i]);
		if(restore)dir_fail(a->sb,restore);
		if(update[i]&&(restore=fat_dir_slot_write_recovery(a->sb,node[i],1,dotdot[i])))
			dir_fail(a->sb,restore);
	}
	a->sb->recovery_depth--;
	return r;
}
