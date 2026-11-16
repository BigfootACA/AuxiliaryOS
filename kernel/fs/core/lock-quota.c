/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"fs.h"
#include"lock-quota.h"

#define LOCK_QUOTA_USERS 1024

static spinlock quota_guard=spinlock_initiator;
static struct{
	uint32_t uid,count;
}quota_users[LOCK_QUOTA_USERS];
static uint32_t quota_total;

bool file_lock_quota_acquire(uint32_t uid,uint64_t limit){
	uintn_t flags=spinlock_lock_irqsave(&quota_guard);
	int found=-1,free_slot=-1;
	for(unsigned index=0;index<LOCK_QUOTA_USERS;index++){
		if(quota_users[index].count&&quota_users[index].uid==uid){
			found=(int)index;
			break;
		}
		if(!quota_users[index].count&&free_slot<0)
			free_slot=(int)index;
	}
	if(found<0)found=free_slot;
	bool allowed=found>=0&&quota_total<LOCK_QUOTA_GLOBAL&&
		quota_users[found].count<LOCK_QUOTA_PER_USER&&
		quota_users[found].count<limit;
	if(allowed){
		quota_users[found].uid=uid;
		quota_users[found].count++;
		quota_total++;
	}
	spinlock_unlock_irqrestore(&quota_guard,flags);
	return allowed;
}

void file_lock_quota_release(uint32_t uid){
	uintn_t flags=spinlock_lock_irqsave(&quota_guard);
	for(unsigned index=0;index<LOCK_QUOTA_USERS;index++){
		if(!quota_users[index].count||quota_users[index].uid!=uid)
			continue;
		quota_users[index].count--;
		quota_total--;
		break;
	}
	spinlock_unlock_irqrestore(&quota_guard,flags);
}
