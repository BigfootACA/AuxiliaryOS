#include"../fat.h"

static int init_dot_entries(fat_node*parent,uint32_t cluster){
	uint8_t raw[32];
	uint32_t up=parent->root?0:parent->start;
	uint64_t off=fat_cluster_offset(parent->sb,cluster);
	int r;
	memzero(raw,sizeof(raw));
	memset(raw,' ',11),raw[0]='.',raw[11]=FAT_ATTR_DIRECTORY;
	fat_put_le16(raw+20,(uint16_t)(cluster>>16));
	fat_put_le16(raw+26,(uint16_t)cluster);
	if(unlikely((r=fat_meta_write(parent->sb,off,raw,sizeof(raw)))!=0))RET(r);
	memzero(raw,sizeof(raw));
	memset(raw,' ',11),raw[0]='.',raw[1]='.',raw[11]=FAT_ATTR_DIRECTORY;
	fat_put_le16(raw+20,(uint16_t)(up>>16));
	fat_put_le16(raw+26,(uint16_t)up);
	return fat_meta_write(parent->sb,off+32,raw,sizeof(raw));
}

int fat_dir_create(fat_node*dir,const char*name,bool directory,fat_dirent*out){
	uint32_t cluster=0;
	int r;
	if(unlikely(!dir||!name||!name[0]||!out))RET(EINVAL);
	if(unlikely(dir->sb->read_only))RET(EROFS);
	if(fat_dir_find(dir,name,out)==0)RET(EEXIST);
	if(directory){
		if(unlikely((r=fat_cluster_alloc(dir->sb,&cluster))!=0))RET(r);
		if(unlikely((r=init_dot_entries(dir,cluster))!=0)){
			dir->sb->read_only=true;
			dir->sb->recovery_depth++;
			if(fat_chain_free(dir->sb,cluster)!=0)dir->sb->read_only=true;
			dir->sb->recovery_depth--;
			RET(r);
		}
	}
	r=fat_write_new_entry(dir,name,directory?FAT_ATTR_DIRECTORY:FAT_ATTR_ARCHIVE,cluster,0,NULL,out);
	if(r==EIO)dir->sb->read_only=true;
	if(r&&cluster){
		dir->sb->recovery_depth++;
		if(fat_chain_free(dir->sb,cluster)!=0)dir->sb->read_only=true;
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
		dir->sb->read_only=true;
		RET(r);
	}
	raw[0]=0xe5;
	if(unlikely((r=fat_dir_slot_write(dir->sb,dir,de->index,raw))!=0)){
		dir->sb->read_only=true;
		log_warn("FAT directory delete failed at slot %u; volume is read-only",de->index);
		RET(r);
	}
	for(i=first;i<de->index;i++){
		if((r=fat_dir_slot_read(dir->sb,dir,i,raw))!=0){
			if(!first_error)first_error=r;
			dir->sb->read_only=true;
			continue;
		}
		raw[0]=0xe5;
		if((r=fat_dir_slot_write_recovery(dir->sb,dir,i,raw))!=0){
			if(!first_error)first_error=r;
			dir->sb->read_only=true;
		}
	}
	if(first_error)
		log_warn("FAT directory delete rollback failed; volume is read-only");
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
	for(i=0;i<count;i++)if(fat_dir_slot_write_recovery(dir->sb,dir,first+i,slots[i])!=0)
		dir->sb->read_only=true;
}

int fat_dir_relocate(fat_node*node,fat_node*dir,const char*name,bool replace){
	fat_node old_parent;
	fat_dirent old,newde,existing;
	uint8_t dotdot[32],metadata[32],old_saved[21][32],victim_saved[21][32];
	uint32_t old_up,new_up,old_first=0,victim_first=0;
	uint8_t old_count=0,victim_count=0;
	bool moved_dir,victim_deleted=false,dotdot_changed=false;
	int r;
	if(unlikely(!node||!dir||!name||!name[0]||node->root))RET(EINVAL);
	if(
		!fat_dir_find(dir,name,&existing)&&
		(existing.parent_cluster!=node->parent_cluster||existing.index!=node->dir_index)
	){
		if(!replace)RET(EEXIST);
		victim_first=existing.index-existing.lfn_count;
		victim_count=(uint8_t)(existing.lfn_count+1);
		if(unlikely((r=snapshot_slots(
			dir,victim_first,victim_count,victim_saved
		))!=0))RET(r);
	}
	node_parent(node,&old_parent);
	if(unlikely((r=fat_dir_slot_read(node->sb,&old_parent,node->dir_index,metadata))!=0))RET(r);
	old_up=old_parent.root?0:old_parent.start;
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
		dir,name,(uint8_t)(node->attr|0x40),node->start,node->size,
		metadata,&newde
	))!=0))RET(r);
	if(unlikely(node->sb->rename_crash_stage==1))return ECANCELED;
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
	}
	if(replace){
		victim_deleted=true;
		if(unlikely((r=fat_dir_delete(dir,&existing))!=0))goto rollback;
	}
	if(unlikely((r=fat_dir_delete(&old_parent,&old))!=0))goto rollback;
	if(unlikely(node->sb->rename_crash_stage==2))return ECANCELED;
	fat_node_relocate_locked(node,newde.parent_cluster,newde.index);
	node->lfn_count=newde.lfn_count;
	if(fat_dir_slot_read(node->sb,dir,newde.index,metadata)==0){
		metadata[11]&=(uint8_t)~0x40;
		if(fat_dir_slot_write(node->sb,dir,newde.index,metadata)!=0)
			node->sb->read_only=true;
	}else node->sb->read_only=true;
	return 0;
rollback:
	node->sb->recovery_depth++;
	if(victim_deleted)restore_slots(dir,victim_first,victim_count,victim_saved);
	if(dotdot_changed){
		fat_put_le16(dotdot+20,(uint16_t)(old_up>>16));
		fat_put_le16(dotdot+26,(uint16_t)old_up);
		if(fat_dir_slot_write_recovery(node->sb,node,1,dotdot)!=0)
			node->sb->read_only=true;
	}
	restore_slots(&old_parent,old_first,old_count,old_saved);
	if(fat_dir_delete(dir,&newde)!=0)node->sb->read_only=true;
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
			if(parent[1-i].root||(a->sb->kind==FAT_KIND_32&&up==a->sb->root_cluster))up=0;
			memcpy(raw,dotdot[i],sizeof(raw));
			fat_put_le16(raw+20,up>>16);
			fat_put_le16(raw+26,up);
			if((r=fat_dir_slot_write(a->sb,node[i],1,raw)))goto rollback;
		}
	}
	uint32_t index=a->dir_index,cluster=a->parent_cluster;
	uint8_t count=a->lfn_count;
	a->dir_index=b->dir_index,a->parent_cluster=b->parent_cluster,a->lfn_count=b->lfn_count;
	b->dir_index=index,b->parent_cluster=cluster,b->lfn_count=count;
	return 0;
rollback:
	for(unsigned i=0;i<2;i++){
		if(fat_dir_slot_write(a->sb,&parent[i],node[i]->dir_index,entry[i]))a->sb->read_only=true;
		if(update[i]&&fat_dir_slot_write(a->sb,node[i],1,dotdot[i]))a->sb->read_only=true;
	}
	return r;
}
