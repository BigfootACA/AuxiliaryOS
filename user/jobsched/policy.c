/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<time.h>
#include<sys/random.h>
#include<jobsched/policy.h>

static const char hex_digits[]="0123456789abcdef";

#define JOBSCHED_RANDOM_RETRIES 8U

#ifdef JOBSCHED_SELFTEST
extern ssize_t jobsched_test_getrandom(void*buffer,size_t length,
	unsigned flags);
#define jobsched_getrandom jobsched_test_getrandom
#else
#define jobsched_getrandom getrandom
#endif

bool jobsched_policy_ready(uint8_t requires,uint8_t known,uint8_t met){
	if(requires&~JOBSCHED_CONDITION_ALL)return false;
	if(known&~JOBSCHED_CONDITION_ALL)return false;
	if(met&~known)return false;
	return (known&requires)==requires&&(met&requires)==requires;
}

static uint64_t default_clock(void*context,int*error){
	struct timespec now;
	(void)context;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0){
		if(error)*error=errno;
		return 0;
	}
	if(error)*error=0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

static int default_random(void*context,void*buffer,size_t length){
	unsigned char*bytes=buffer;
	size_t offset=0;
	unsigned attempts=0;
	(void)context;
	while(offset<length&&attempts<JOBSCHED_RANDOM_RETRIES){
		int error;
		errno=0;
		ssize_t result=jobsched_getrandom(bytes+offset,length-offset,0);
		attempts++;
		if(result<0){
			error=errno;
			if(error==EINTR)continue;
			return error?error:EIO;
		}
		if(!result||(size_t)result>length-offset)return EIO;
		offset+=(size_t)result;
	}
	return offset==length?0:EIO;
}

static uint64_t table_now(const jobsched_table*table,int*error){
	if(table->driver.clock)return table->driver.clock(table->driver.context,error);
	return default_clock(NULL,error);
}

static int table_random(const jobsched_table*table,void*buffer,size_t length){
	int error;
	if(table->driver.random)
		error=table->driver.random(table->driver.context,buffer,length);
	else error=default_random(NULL,buffer,length);
	return error<0?-error:error;
}

static int uid_find(jobsched_table*table,uint32_t uid,bool create,size_t*index){
	size_t free_index=JOBSCHED_TICKETS_MAX;
	for(size_t i=0;i<JOBSCHED_TICKETS_MAX;i++){
		if(table->uids[i].used&&table->uids[i].uid==uid){
			*index=i;
			return 0;
		}
		if(!table->uids[i].used&&free_index==JOBSCHED_TICKETS_MAX)
			free_index=i;
	}
	if(!create)return ENOENT;
	if(free_index==JOBSCHED_TICKETS_MAX)return ENOSPC;
	table->uids[free_index]=(jobsched_uid_slot){.uid=uid,.used=true};
	*index=free_index;
	return 0;
}

static void uid_release(jobsched_table*table,size_t index){
	jobsched_uid_slot*slot=&table->uids[index];
	if(slot->tickets||slot->waiters)return;
	*slot=(jobsched_uid_slot){0};
}

static int token_check(const char*token,size_t length){
	if(!token||length!=JOBSCHED_TICKET_HEX)return EINVAL;
	for(size_t i=0;i<JOBSCHED_TICKET_HEX;i++){
		char c=token[i];
		if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')))return EINVAL;
	}
	return 0;
}

static jobsched_ticket*find_ticket(jobsched_table*table,const char*token){
	for(size_t i=0;i<JOBSCHED_TICKETS_MAX;i++)
		if(table->tickets[i].used&&
			!memcmp(table->tickets[i].token,token,JOBSCHED_TICKET_HEX))
			return &table->tickets[i];
	return NULL;
}

static jobsched_ticket*free_ticket(jobsched_table*table){
	for(size_t i=0;i<JOBSCHED_TICKETS_MAX;i++)
		if(!table->tickets[i].used)return &table->tickets[i];
	return NULL;
}

static void remove_ticket(jobsched_table*table,jobsched_ticket*ticket){
	size_t uid_index;
	if(!ticket||!ticket->used)return;
	if(!uid_find(table,ticket->uid,false,&uid_index)){
		jobsched_uid_slot*slot=&table->uids[uid_index];
		if(slot->tickets)slot->tickets--;
		if(ticket->waiting){
			if(slot->waiters)slot->waiters--;
			if(table->waiter_count)table->waiter_count--;
		}
		uid_release(table,uid_index);
	}
	if(table->ticket_count)table->ticket_count--;
	*ticket=(jobsched_ticket){0};
}

static bool token_taken(const jobsched_table*table,const char*token){
	for(size_t i=0;i<JOBSCHED_TICKETS_MAX;i++)
		if(table->tickets[i].used&&
			!memcmp(table->tickets[i].token,token,JOBSCHED_TICKET_HEX))return true;
	return false;
}

static void format_token(char*token,const uint8_t bytes[JOBSCHED_TICKET_BYTES]){
	for(size_t i=0;i<JOBSCHED_TICKET_BYTES;i++){
		token[i*2]=hex_digits[bytes[i]>>4];
		token[i*2+1]=hex_digits[bytes[i]&0xf];
	}
	token[JOBSCHED_TICKET_HEX]=0;
}

void jobsched_table_init(jobsched_table*table,const jobsched_driver*driver){
	if(!table)return;
	memset(table,0,sizeof(*table));
	if(driver)table->driver=*driver;
}

int jobsched_table_set_conditions(jobsched_table*table,uint8_t known,uint8_t met){
	if(!table||known&~JOBSCHED_CONDITION_ALL||met&~known)return EINVAL;
	table->known=known;
	table->met=met;
	return 0;
}

int jobsched_table_schedule(jobsched_table*table,uint32_t uid,uint8_t requires,
	char token[JOBSCHED_TICKET_HEX+1]){
	jobsched_uid_slot*slot;
	jobsched_ticket*ticket;
	size_t uid_index;
	uint64_t now;
	int error;
	bool created=false;
	uint8_t bytes[JOBSCHED_TICKET_BYTES];
	if(!table||!token||requires&~JOBSCHED_CONDITION_ALL)return EINVAL;
	error=uid_find(table,uid,false,&uid_index);
	if(error==ENOENT){
		error=uid_find(table,uid,true,&uid_index);
		created=!error;
	}
	if(error)return error;
	slot=&table->uids[uid_index];
	if(slot->tickets>=JOBSCHED_TICKETS_PER_UID){
		if(created)uid_release(table,uid_index);
		return EDQUOT;
	}
	if(table->ticket_count>=JOBSCHED_TICKETS_MAX){
		if(created)uid_release(table,uid_index);
		return ENOSPC;
	}
	now=table_now(table,&error);
	if(error){
		if(created)uid_release(table,uid_index);
		return error;
	}
	ticket=free_ticket(table);
	if(!ticket){
		if(created)uid_release(table,uid_index);
		return ENOSPC;
	}
	for(unsigned attempt=0;attempt<3;attempt++){
		error=table_random(table,bytes,sizeof(bytes));
		if(error){
			if(created)uid_release(table,uid_index);
			return error;
		}
		format_token(token,bytes);
		if(!token_taken(table,token))break;
		if(attempt==2){
			if(created)uid_release(table,uid_index);
			return EAGAIN;
		}
	}
	*ticket=(jobsched_ticket){.uid=uid,.requires=requires,.created_at=now,.used=true};
	memcpy(ticket->token,token,sizeof(ticket->token));
	slot->tickets++;
	table->ticket_count++;
	return 0;
}

static int ticket_expired(uint64_t now,const jobsched_ticket*ticket,
	bool*expired){
	if(now<ticket->created_at){
		*expired=true;
		return EOVERFLOW;
	}
	*expired=now-ticket->created_at>=JOBSCHED_TICKET_TTL_MS;
	return 0;
}

static int valid_ticket(jobsched_table*table,uint32_t uid,const char*token,
	size_t length,jobsched_ticket**result){
	jobsched_ticket*ticket;
	uint64_t now;
	bool expired;
	int error;
	if((error=token_check(token,length)))return error;
	if(!(ticket=find_ticket(table,token)))return ENOENT;
	now=table_now(table,&error);
	if(error)return error;
	error=ticket_expired(now,ticket,&expired);
	if(error||expired){
		remove_ticket(table,ticket);
		return error?error:ENOENT;
	}
	if(ticket->uid!=uid)return ENOENT;
	*result=ticket;
	return 0;
}

int jobsched_table_wait(jobsched_table*table,uint32_t uid,const char*token,
	size_t length){
	jobsched_ticket*ticket;
	jobsched_uid_slot*slot;
	size_t uid_index;
	int error;
	if(!table)return EINVAL;
	if((error=valid_ticket(table,uid,token,length,&ticket)))return error;
	if(ticket->waiting)return EBUSY;
	if((error=uid_find(table,uid,false,&uid_index)))return error;
	slot=&table->uids[uid_index];
	if(slot->waiters>=JOBSCHED_WAITERS_PER_UID)return EDQUOT;
	if(table->waiter_count>=JOBSCHED_WAITERS_MAX)return ENOSPC;
	ticket->waiting=1;
	slot->waiters++;
	table->waiter_count++;
	return 0;
}

int jobsched_table_unwait(jobsched_table*table,uint32_t uid,const char*token,
	size_t length){
	jobsched_ticket*ticket;
	size_t uid_index;
	int error;
	if(!table)return EINVAL;
	if((error=valid_ticket(table,uid,token,length,&ticket)))return error;
	if(!ticket->waiting)return ENOENT;
	if(!uid_find(table,uid,false,&uid_index)){
		jobsched_uid_slot*slot=&table->uids[uid_index];
		if(slot->waiters)slot->waiters--;
		uid_release(table,uid_index);
	}
	ticket->waiting=0;
	if(table->waiter_count)table->waiter_count--;
	return 0;
}

int jobsched_table_claim(jobsched_table*table,uint32_t uid,const char*token,
	size_t length){
	jobsched_ticket*ticket;
	int error;
	if(!table)return EINVAL;
	if((error=valid_ticket(table,uid,token,length,&ticket)))return error;
	if(!jobsched_policy_ready(ticket->requires,table->known,table->met))return EAGAIN;
	remove_ticket(table,ticket);
	return 0;
}

int jobsched_table_cancel(jobsched_table*table,uint32_t uid,const char*token,
	size_t length){
	jobsched_ticket*ticket;
	int error;
	if(!table)return EINVAL;
	if((error=valid_ticket(table,uid,token,length,&ticket)))return error;
	remove_ticket(table,ticket);
	return 0;
}

int jobsched_table_expire(jobsched_table*table,size_t*expired){
	uint64_t now;
	int error;
	size_t count=0;
	int expiry_error=0;
	bool ticket_is_expired;
	if(!table||!expired)return EINVAL;
	now=table_now(table,&error);
	if(error)return error;
	for(size_t i=0;i<JOBSCHED_TICKETS_MAX;i++){
		if(!table->tickets[i].used)continue;
		error=ticket_expired(now,&table->tickets[i],&ticket_is_expired);
		if(error||ticket_is_expired){
			remove_ticket(table,&table->tickets[i]);
			count++;
			if(error&&!expiry_error)expiry_error=error;
		}
	}
	*expired=count;
	return expiry_error;
}

void jobsched_table_counts(const jobsched_table*table,size_t*tickets,size_t*waiters){
	if(tickets)*tickets=table?table->ticket_count:0;
	if(waiters)*waiters=table?table->waiter_count:0;
}
