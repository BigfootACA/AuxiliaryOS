/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/storage/block.h>

void blk_readonly_init(blk_readonly_policy*policy){
	memzero(policy,sizeof(*policy));
	spinlock_init(&policy->lock);
	policy->enabled=true;
}

int blk_readonly_check(blk_readonly_policy*policy,bio_op op){
	int r=0;
	if(!policy)return 0;
	spinlock_lock(&policy->lock);
	if(policy->enabled){
		if(policy->stopped)r=EROFS;
		else if(op!=BIO_READ){
			policy->stopped=true,policy->refused++;
			r=EROFS;
		}
	}
	spinlock_unlock(&policy->lock);
	return r;
}

int blk_readonly_refuse(blk_readonly_policy*policy){
	return blk_readonly_check(policy,BIO_WRITE);
}

bool blk_readonly_stopped(blk_readonly_policy*policy){
	bool stopped;
	if(!policy)return false;
	spinlock_lock(&policy->lock);
	stopped=policy->enabled&&policy->stopped;
	spinlock_unlock(&policy->lock);
	return stopped;
}
