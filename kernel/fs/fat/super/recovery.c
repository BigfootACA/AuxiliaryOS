// SPDX-License-Identifier: LGPL-3.0-or-later

#include"../fat.h"

/*
 * Recovery reads the whole tree into a plan before it writes anything. A
 * volume holding something this driver does not leave behind is not repaired:
 * the plan is dropped and the caller mounts the volume read-only, unchanged.
 * Every step of a plan leaves a volume which the next mount can plan again.
 */

#define FAT_RECOVER_MAX_DEPTH 128U
#define FAT_RECOVER_MIN_NODES 65536U
#define FAT_RECOVER_MAX_MOVES 16U
#define FAT_RECOVER_MAX_VICTIMS 2U
#define FAT_RECOVER_MAX_REMOVED (FAT_RECOVER_MAX_MOVES*(FAT_RECOVER_MAX_VICTIMS+1U))

typedef enum fat_recover_kind{
	FAT_RECOVER_DOTDOT,
	FAT_RECOVER_EMPTY,
	FAT_RECOVER_LFN,
	FAT_RECOVER_TRIM,
}fat_recover_kind;

/* A directory slot to change, or for DOTDOT and TRIM a cluster. */
typedef struct fat_recover_edit{
	fat_recover_kind kind;
	uint32_t cluster;
	uint32_t value;
}fat_recover_edit;

/* An entry published by an interrupted rename, and what it was to replace. */
typedef struct fat_recover_move{
	fat_dirent de;
	fat_dirent source;
	fat_dirent victim[FAT_RECOVER_MAX_VICTIMS];
	unsigned sources;
	unsigned victims;
}fat_recover_move;

typedef struct fat_recover_plan{
	fat_super*sb;
	uint8_t*used;
	uint8_t*visited;
	size_t bitmap;
	fat_recover_move*moves;
	unsigned move_count;
	fat_dirent*removed;
	unsigned removed_count;
	fat_recover_edit*edits;
	size_t edit_count;
	size_t edit_capacity;
}fat_recover_plan;

typedef struct fat_recover_frame{
	fat_node dir;
	uint32_t index;
}fat_recover_frame;

typedef int fat_recover_visit(fat_recover_plan*plan,const fat_node*dir,const fat_dirent*de,bool*descend);

static bool recover_bit(const uint8_t*bits,uint32_t bit){
	return bits[bit/8U]&(uint8_t)(1U<<(bit%8U));
}

static void recover_set(uint8_t*bits,uint32_t bit){
	bits[bit/8U]|=(uint8_t)(1U<<(bit%8U));
}

static uint32_t recover_eoc(fat_super*sb){
	switch(sb->kind){
		case FAT_KIND_12:return 0x0fffU;
		case FAT_KIND_16:return 0xffffU;
		default:return 0x0fffffffU;
	}
}

static uint32_t recover_node_limit(fat_super*sb){
	uint64_t per=(uint64_t)sb->bytes_per_sector*sb->sectors_per_cluster/FAT_DIRENT_SIZE;
	uint64_t limit=(uint64_t)sb->data_clusters*per+sb->root_entries;
	if(limit<FAT_RECOVER_MIN_NODES)limit=FAT_RECOVER_MIN_NODES;
	if(limit>UINT32_MAX)limit=UINT32_MAX;
	return (uint32_t)limit;
}

static void recover_dir(fat_node*dir,fat_super*sb,uint32_t cluster){
	memzero(dir,sizeof(*dir));
	dir->sb=sb,dir->directory=true,dir->start=cluster;
	dir->root=sb->kind!=FAT_KIND_32&&!cluster;
}

static int recover_add_edit(fat_recover_plan*plan,fat_recover_kind kind,uint32_t cluster,uint32_t value){
	if(plan->edit_count==plan->edit_capacity){
		size_t want=plan->edit_capacity?plan->edit_capacity*2U:64U;
		fat_recover_edit*next=realloc(plan->edits,want*sizeof(*next));
		if(unlikely(!next))RET(ENOMEM);
		plan->edits=next,plan->edit_capacity=want;
	}
	plan->edits[plan->edit_count++]=(fat_recover_edit){kind,cluster,value};
	return 0;
}

static int recover_add_orphan(void*context,uint32_t parent,uint32_t index){
	return recover_add_edit(context,FAT_RECOVER_LFN,parent,index);
}

static bool recover_same_slot(const fat_dirent*a,const fat_dirent*b){
	return a->parent_cluster==b->parent_cluster&&a->index==b->index;
}

static bool recover_removed(const fat_recover_plan*plan,const fat_dirent*de){
	for(unsigned i=0;i<plan->removed_count;i++)
		if(recover_same_slot(&plan->removed[i],de))return true;
	return false;
}

static int recover_walk(fat_recover_plan*plan,fat_recover_visit*visit){
	fat_super*sb=plan->sb;
	fat_recover_frame*stack;
	uint32_t limit=recover_node_limit(sb),nodes=0;
	size_t top=1;
	int r=0;
	if(unlikely(!(stack=malloc((FAT_RECOVER_MAX_DEPTH+1U)*sizeof(*stack)))))RET(ENOMEM);
	memzero(plan->visited,plan->bitmap);
	recover_dir(&stack[0].dir,sb,sb->root_cluster);
	stack[0].index=0;
	if(sb->kind==FAT_KIND_32)recover_set(plan->visited,sb->root_cluster);
	while(top){
		fat_recover_frame*frame=&stack[top-1];
		fat_dirent de;
		bool descend;
		r=fat_dir_nth(&frame->dir,frame->index++,&de);
		if(r==ENOENT){
			r=0,top--;
			continue;
		}
		if(r)break;
		if(unlikely(++nodes>limit)){
			log_warn("FAT recovery stopped: node count exceeds %u",limit);
			r=EUCLEAN;
			break;
		}
		descend=has_bit(de.attr,FAT_ATTR_DIRECTORY);
		if((r=visit(plan,&frame->dir,&de,&descend)))break;
		if(!descend)continue;
		if(!fat_cluster_valid(sb,de.start)){r=EUCLEAN;break;}
		/* Both names of an interrupted directory rename lead here. */
		if(recover_bit(plan->visited,de.start))continue;
		if(top>FAT_RECOVER_MAX_DEPTH){
			log_warn("FAT recovery stopped: directory depth exceeds %u",FAT_RECOVER_MAX_DEPTH);
			r=EUCLEAN;
			break;
		}
		recover_set(plan->visited,de.start);
		recover_dir(&stack[top].dir,sb,de.start);
		stack[top++].index=0;
	}
	free(stack);
	return r;
}

static int recover_find_move(fat_recover_plan*plan,const fat_node*dir,const fat_dirent*de,bool*descend){
	(void)dir;
	(void)descend;
	if(!has_bit(de->attr,FAT_ATTR_TRANSACTION))return 0;
	if(plan->move_count==FAT_RECOVER_MAX_MOVES)RET(EUCLEAN);
	plan->moves[plan->move_count++].de=*de;
	return 0;
}

static int recover_match_move(fat_recover_plan*plan,const fat_node*dir,const fat_dirent*de,bool*descend){
	(void)dir;
	(void)descend;
	for(unsigned i=0;i<plan->move_count;i++){
		fat_recover_move*move=&plan->moves[i];
		if(recover_same_slot(&move->de,de))continue;
		if(de->start&&de->start==move->de.start){
			if(move->sources||((de->attr^move->de.attr)&FAT_ATTR_DIRECTORY))RET(EUCLEAN);
			move->source=*de,move->sources++;
		}else if(
			de->parent_cluster==move->de.parent_cluster&&
			(!memcmp(de->short_name,move->de.short_name,11)||fat_name_equal(de->name,move->de.name))
		){
			if(move->victims==FAT_RECOVER_MAX_VICTIMS)RET(EUCLEAN);
			move->victim[move->victims++]=*de;
		}
	}
	return 0;
}

static int recover_remove(fat_recover_plan*plan,const fat_dirent*de){
	fat_node dir;
	int r;
	if(recover_removed(plan,de))return 0;
	if(plan->removed_count==FAT_RECOVER_MAX_REMOVED)RET(EUCLEAN);
	plan->removed[plan->removed_count++]=*de;
	if(!has_bit(de->attr,FAT_ATTR_DIRECTORY))return 0;
	/* Another entry leads to the contents unless the directory is empty. */
	for(unsigned i=0;i<plan->move_count;i++){
		fat_recover_move*move=&plan->moves[i];
		if(move->sources&&move->de.start==de->start)return 0;
	}
	if(!fat_cluster_valid(plan->sb,de->start))RET(EUCLEAN);
	recover_dir(&dir,plan->sb,de->start);
	r=fat_dir_empty(&dir);
	return r==ENOTEMPTY?EUCLEAN:r;
}

/*
 * A rename makes the marked entry durable before it removes the victim and
 * then the source. A source next to a victim, or next to a marked entry which
 * lost its long name, has therefore seen no removal, and the rename is undone.
 * Otherwise the marked entry may be the only owner left and always stays. An
 * empty file has no chain to tell its source by, so there a victim decides.
 */
static int recover_decide_moves(fat_recover_plan*plan){
	int r;
	for(unsigned i=0;i<plan->move_count;i++){
		fat_recover_move*move=&plan->moves[i];
		bool source=move->sources&&!recover_removed(plan,&move->source);
		bool torn=!move->de.lfn_count&&memchr(move->de.short_name,'~',8)!=NULL;
		bool victim=false,undo;
		if(recover_removed(plan,&move->de))continue;
		for(unsigned v=0;v<move->victims;v++)if(!recover_removed(plan,&move->victim[v]))victim=true;
		undo=victim?source||!move->de.start:source&&torn;
		if(undo){
			if((r=recover_remove(plan,&move->de)))return r;
			continue;
		}
		if(source&&(r=recover_remove(plan,&move->source)))return r;
		for(unsigned v=0;v<move->victims;v++)
			if((r=recover_remove(plan,&move->victim[v])))return r;
	}
	return 0;
}

/* Claim a chain. A file owns need clusters, a directory (need 0) all of them. */
static int recover_plan_chain(fat_recover_plan*plan,uint32_t start,uint32_t need){
	fat_super*sb=plan->sb;
	uint32_t cluster=start,value,per=(uint32_t)sb->bytes_per_sector*sb->sectors_per_cluster/FAT_DIRENT_SIZE;
	int r;
	for(uint32_t count=1;;count++){
		if(!fat_cluster_valid(sb,cluster)||recover_bit(plan->used,cluster))RET(EUCLEAN);
		/* Entries past the directory limit are never read, so their owners are unknown. */
		if(!need&&count>FAT_DIRECTORY_ENTRIES_MAX/per)RET(EUCLEAN);
		recover_set(plan->used,cluster);
		if((r=fat_entry_get(sb,cluster,&value)))return r;
		if(need&&count==need)return fat_value_eoc(sb,value)?0:recover_add_edit(plan,FAT_RECOVER_TRIM,cluster,0);
		if(fat_value_eoc(sb,value))return need?EUCLEAN:0;
		cluster=value;
	}
}

static int recover_plan_dir(fat_recover_plan*plan,const fat_node*dir,const fat_dirent*de){
	fat_super*sb=plan->sb;
	uint8_t raw[FAT_DIRENT_SIZE];
	bool in_root=dir->start==sb->root_cluster;
	uint32_t want=in_root?0:dir->start,found;
	fat_node child;
	int r;
	if((r=recover_plan_chain(plan,de->start,0)))return r;
	recover_dir(&child,sb,de->start);
	if((r=fat_dir_orphan_slots(&child,recover_add_orphan,plan)))return r;
	if((r=fat_raw_read(sb,fat_cluster_offset(sb,de->start)+FAT_DIRENT_SIZE,raw,sizeof(raw))))return r;
	if(!fat_dotdot_valid(raw))RET(EUCLEAN);
	found=fat_dirent_start(sb,raw);
	/* Some systems name the root by its cluster instead of zero. */
	if(found==want||(in_root&&found==sb->root_cluster))return 0;
	for(unsigned i=0;i<plan->move_count;i++)
		if(plan->moves[i].de.start==de->start)return recover_add_edit(plan,FAT_RECOVER_DOTDOT,de->start,want);
	RET(EUCLEAN);
}

static int recover_plan_entry(fat_recover_plan*plan,const fat_node*dir,const fat_dirent*de,bool*descend){
	uint32_t bytes=(uint32_t)plan->sb->bytes_per_sector*plan->sb->sectors_per_cluster;
	if(recover_removed(plan,de)){
		*descend=false;
		return 0;
	}
	if(*descend)return recover_plan_dir(plan,dir,de);
	if(!de->size)return de->start?recover_add_edit(plan,FAT_RECOVER_EMPTY,de->parent_cluster,de->index):0;
	return recover_plan_chain(plan,de->start,(uint32_t)(((uint64_t)de->size+bytes-1U)/bytes));
}

static int recover_make_plan(fat_recover_plan*plan){
	fat_super*sb=plan->sb;
	fat_node root;
	int r;
	if((r=recover_walk(plan,recover_find_move)))return r;
	if(plan->move_count){
		if((r=recover_walk(plan,recover_match_move)))return r;
		if((r=recover_decide_moves(plan)))return r;
	}
	if(sb->kind==FAT_KIND_32&&(r=recover_plan_chain(plan,sb->root_cluster,0)))return r;
	recover_dir(&root,sb,sb->root_cluster);
	if((r=fat_dir_orphan_slots(&root,recover_add_orphan,plan)))return r;
	return recover_walk(plan,recover_plan_entry);
}

static int recover_apply_edit(fat_super*sb,const fat_recover_edit*edit){
	uint8_t raw[FAT_DIRENT_SIZE];
	fat_node dir;
	uint32_t slot=edit->kind==FAT_RECOVER_DOTDOT?1U:edit->value,start=0;
	int r;
	if(edit->kind==FAT_RECOVER_TRIM)return fat_entry_set(sb,edit->cluster,recover_eoc(sb));
	recover_dir(&dir,sb,edit->cluster);
	if((r=fat_dir_slot_read(sb,&dir,slot,raw)))return r;
	if(edit->kind==FAT_RECOVER_LFN)raw[0]=0xe5;
	else{
		if(edit->kind==FAT_RECOVER_DOTDOT)start=edit->value;
		fat_put_le16(raw+20,(uint16_t)(start>>16));
		fat_put_le16(raw+26,(uint16_t)start);
	}
	return fat_dir_slot_write(sb,&dir,slot,raw);
}

static int recover_apply_edits(fat_recover_plan*plan,fat_recover_kind kind){
	int r;
	for(size_t i=0;i<plan->edit_count;i++)
		if(plan->edits[i].kind==kind&&(r=recover_apply_edit(plan->sb,&plan->edits[i])))return r;
	return 0;
}

/* Only the active table is cleared; the mirrors are copied from it last. */
static int recover_free_orphans32(fat_super*sb,const uint8_t*used){
	uint64_t table=((uint64_t)sb->first_fat_sector+(uint64_t)sb->active_fat*sb->sectors_per_fat)*sb->bytes_per_sector;
	uint64_t end=(uint64_t)(sb->max_cluster+1U)*4U;
	const size_t chunk=16384;
	uint8_t*buffer;
	int r=0;
	if(unlikely(!(buffer=malloc(chunk))))RET(ENOMEM);
	for(uint64_t entry=0;entry<end;entry+=chunk){
		size_t want=(size_t)MIN((uint64_t)chunk,end-entry);
		bool changed=false;
		if((r=fat_raw_read(sb,table+entry,buffer,want)))break;
		for(size_t at=0;at<want;at+=4U){
			uint32_t cluster=(uint32_t)((entry+at)/4U),value=fat_get_le32(buffer+at);
			if(
				cluster<2U||recover_bit(used,cluster)||!(value&0x0fffffffU)||
				fat_value_bad(sb,value)||fat_value_reserved(sb,value)
			)continue;
			fat_put_le32(buffer+at,value&0xf0000000U);
			changed=true;
		}
		if(changed&&(r=fat_raw_write(sb,table+entry,buffer,want)))break;
	}
	free(buffer);
	sb->chains++;
	return r;
}

static int recover_free_orphans(fat_super*sb,const uint8_t*used){
	uint32_t value;
	int r;
	if(sb->kind==FAT_KIND_32)return recover_free_orphans32(sb,used);
	for(uint32_t cluster=2;cluster<=sb->max_cluster;cluster++){
		if(recover_bit(used,cluster))continue;
		if((r=fat_entry_get(sb,cluster,&value)))return r;
		if(!value||fat_value_bad(sb,value)||fat_value_reserved(sb,value))continue;
		if((r=fat_entry_set(sb,cluster,0)))return r;
	}
	return 0;
}

static int recover_clear_marker(fat_super*sb,const fat_dirent*de){
	uint8_t raw[FAT_DIRENT_SIZE];
	fat_node dir;
	int r;
	recover_dir(&dir,sb,de->parent_cluster);
	if((r=fat_dir_slot_read(sb,&dir,de->index,raw)))return r;
	raw[11]&=(uint8_t)~FAT_ATTR_TRANSACTION;
	return fat_dir_slot_write(sb,&dir,de->index,raw);
}

/*
 * The marker explains everything a rename leaves behind, so the parent of a
 * moved directory is settled before an entry goes and the marker goes last.
 * Clusters are freed only after the entries which named them are durable.
 */
static int recover_apply(fat_recover_plan*plan){
	fat_super*sb=plan->sb;
	fat_node dir;
	int r;
	if((r=recover_apply_edits(plan,FAT_RECOVER_DOTDOT))||(r=fat_flush_media(sb)))return r;
	for(unsigned i=0;i<plan->removed_count;i++){
		recover_dir(&dir,sb,plan->removed[i].parent_cluster);
		if((r=fat_dir_delete(&dir,&plan->removed[i])))return r;
	}
	if((r=recover_apply_edits(plan,FAT_RECOVER_EMPTY)))return r;
	if((r=recover_apply_edits(plan,FAT_RECOVER_LFN))||(r=fat_flush_media(sb)))return r;
	if((r=recover_apply_edits(plan,FAT_RECOVER_TRIM)))return r;
	if((r=recover_free_orphans(sb,plan->used))||(r=fat_flush_media(sb)))return r;
	for(unsigned i=0;i<plan->move_count;i++)
		if(!recover_removed(plan,&plan->moves[i].de)&&(r=recover_clear_marker(sb,&plan->moves[i].de)))return r;
	if((r=fat_mirror_repair(sb))||(r=fat_flush_media(sb)))return r;
	if((r=fat_recount_free(sb,&sb->free_clusters)))return r;
	sb->free_count_valid=true;
	sb->free_count_recounted=true;
	return 0;
}

static bool recover_mount_fatal(fat_super*sb,int r){
	return sb->crashed||r==ENOMEDIUM||r==ESTALE;
}

/*
 * A FAT12 entry may straddle two sectors, so a power cut can tear one. The
 * tables are written one after the other: then the second is still whole, and
 * it is taken only if the whole volume fits it.
 */
static int recover_choose_plan(fat_recover_plan*plan){
	fat_super*sb=plan->sb;
	int r=recover_make_plan(plan),first=r;
	if(!r||r==ENOMEM||recover_mount_fatal(sb,r)||sb->kind!=FAT_KIND_12||sb->fat_count<2)return r;
	memzero(plan->used,plan->bitmap);
	memzero(plan->moves,FAT_RECOVER_MAX_MOVES*sizeof(*plan->moves));
	plan->move_count=plan->removed_count=0;
	plan->edit_count=0;
	sb->active_fat=1;
	sb->chains++;
	if((r=recover_make_plan(plan))){
		sb->active_fat=0;
		sb->chains++;
		return recover_mount_fatal(sb,r)?r:first;
	}
	log_warn("the first allocation table is torn; recovering from the second");
	return 0;
}

/* EROFS leaves the volume to be mounted read-only. */
int fat_recover_dirty(fat_super*sb){
	fat_recover_plan plan={.sb=sb};
	int r=ENOMEM;
	if(unlikely(!sb))RET(EINVAL);
	if(sb->read_only)return 0;
	plan.bitmap=sb->max_cluster/8U+1U;
	plan.used=calloc(plan.bitmap,1);
	plan.visited=calloc(plan.bitmap,1);
	plan.moves=calloc(FAT_RECOVER_MAX_MOVES,sizeof(*plan.moves));
	plan.removed=calloc(FAT_RECOVER_MAX_REMOVED,sizeof(*plan.removed));
	if(plan.used&&plan.visited&&plan.moves&&plan.removed)r=recover_choose_plan(&plan);
	if(r){
		log_warn("dirty FAT volume cannot be repaired safely: %s; it is left unchanged and read-only",strerror(r));
		if(!recover_mount_fatal(sb,r))r=EROFS;
		goto out;
	}
	if((r=fat_state_mark(sb,true))||(r=fat_flush_media(sb))||(r=recover_apply(&plan))){
		fat_io_error(sb,r);
		log_warn("FAT recovery was interrupted: %s; the next writable mount starts it again",strerror(r));
		if(!recover_mount_fatal(sb,r))r=EROFS;
	}else if(sb->mirror_fats&&sb->active_fat){
		/* The tables are equal again. */
		sb->active_fat=0;
		sb->chains++;
	}
out:
	free(plan.edits);
	free(plan.removed);
	free(plan.moves);
	free(plan.visited);
	free(plan.used);
	return r;
}
