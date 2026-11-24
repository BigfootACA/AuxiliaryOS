/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<sys/types.h>
#include<jobsched/policy.h>

typedef struct fake_driver{
	uint64_t now;
	uint8_t seed;
	unsigned random_calls;
	bool collide;
	int clock_error;
	int random_error;
	unsigned random_mode;
	unsigned default_random_calls;
	int observed_errno;
}fake_driver;

static unsigned checks,failures;
static fake_driver*default_random_driver;

ssize_t jobsched_test_getrandom(void*buffer,size_t length,unsigned flags){
	fake_driver*driver=default_random_driver;
	uint8_t*bytes=buffer;
	(void)flags;
	if(!driver){
		errno=EIO;
		return -1;
	}
	driver->default_random_calls++;
	if(driver->random_mode==2){
		errno=EIO;
		return -1;
	}
	if(driver->random_mode==3)return 1;
	if(driver->random_mode==4&&driver->default_random_calls==1){
		errno=EINTR;
		return -1;
	}
	if(driver->random_mode==5&&driver->default_random_calls==1){
		driver->observed_errno=errno;
		errno=EINTR;
		return (ssize_t)(length/2);
	}
	for(size_t i=0;i<length;i++)bytes[i]=(uint8_t)(0x40+i);
	if(driver->random_mode==1&&driver->default_random_calls==1)
		return (ssize_t)(length/2);
	return (ssize_t)length;
}

static void check(bool condition,const char*message){
	checks++;
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static uint64_t fake_clock(void*context,int*error){
	fake_driver*driver=context;
	if(error)*error=driver->clock_error;
	return driver->now;
}

static int fake_random(void*context,void*buffer,size_t length){
	fake_driver*driver=context;
	uint8_t*bytes=buffer;
	if(driver->random_error)return driver->random_error;
	for(size_t i=0;i<length;i++)bytes[i]=driver->collide?0:
		(uint8_t)(driver->seed+driver->random_calls+i);
	driver->random_calls++;
	return 0;
}

static void fake_init(fake_driver*driver,jobsched_table*table){
	jobsched_driver hooks={.clock=fake_clock,.random=fake_random,.context=driver};
	jobsched_table_init(table,&hooks);
}

static void test_policy_matrix(void){
	for(uint8_t requires=0;requires<=JOBSCHED_CONDITION_ALL;requires++)
		for(unsigned encoded=0;encoded<27;encoded++){
			unsigned value=encoded;
			uint8_t known=0,met=0;
			for(unsigned bit=0;bit<3;bit++){
				unsigned state=value%3;
				value/=3;
				if(state==1)known|=(uint8_t)(1U<<bit);
				else if(state==2)known|=(uint8_t)(1U<<bit),met|=(uint8_t)(1U<<bit);
			}
			bool expected=(known&requires)==requires&&(met&requires)==requires;
			check(jobsched_policy_ready(requires,known,met)==expected,
				"the AND policy distinguishes unknown, unmet, and met conditions");
		}
	check(!jobsched_policy_ready(JOBSCHED_CONDITION_CHARGING,0,0),
		"an unknown required condition cannot be treated as ready");
	check(!jobsched_policy_ready(8,7,7),"unknown requirement bits are rejected");
}

static void test_ticket_lifecycle(void){
	fake_driver driver={.now=1000,.seed=0x10};
	static jobsched_table table;
	char first[JOBSCHED_TICKET_HEX+1],second[JOBSCHED_TICKET_HEX+1];
	size_t tickets,waiters,expired;
	fake_init(&driver,&table);
	check(jobsched_table_set_conditions(&table,0,0)==0,
		"an all-unknown source snapshot is accepted");
	check(jobsched_table_schedule(&table,100,JOBSCHED_CONDITION_CHARGING,first)==0,
		"a conditional ticket is scheduled");
	check(strlen(first)==JOBSCHED_TICKET_HEX,
		"tickets are exactly 128-bit lower-case hexadecimal values");
	check(jobsched_table_wait(&table,100,first,JOBSCHED_TICKET_HEX)==0,
		"one waiter can reserve a ticket");
	check(jobsched_table_wait(&table,100,first,JOBSCHED_TICKET_HEX)==EBUSY,
		"a second waiter for one ticket is rejected");
	jobsched_table_counts(&table,&tickets,&waiters);
	check(tickets==1&&waiters==1,"ticket and waiter accounting increments together");
	check(jobsched_table_claim(&table,100,first,JOBSCHED_TICKET_HEX)==EAGAIN,
		"unknown conditions leave a ticket available without consuming it");
	check(jobsched_table_set_conditions(&table,JOBSCHED_CONDITION_ALL,
		JOBSCHED_CONDITION_ALL)==0,"all conditions can become met");
	check(jobsched_table_claim(&table,100,first,JOBSCHED_TICKET_HEX)==0,
		"a ready ticket is claimed once");
	check(jobsched_table_claim(&table,100,first,JOBSCHED_TICKET_HEX)==ENOENT,
		"a second claim cannot consume the same ticket");
	check(jobsched_table_wait(&table,100,first,JOBSCHED_TICKET_HEX)==ENOENT,
		"a consumed ticket has no remaining waiter");
	jobsched_table_counts(&table,&tickets,&waiters);
	check(tickets==0&&waiters==0,"claim releases ticket and waiter resources");
	check(jobsched_table_schedule(&table,100,0,first)==0&&
		jobsched_table_schedule(&table,101,0,second)==0&&
		jobsched_table_claim(&table,101,first,JOBSCHED_TICKET_HEX)==ENOENT&&
		jobsched_table_claim(&table,100,second,JOBSCHED_TICKET_HEX)==ENOENT,
		"ticket ownership is independent of identical requirements");
	check(jobsched_table_cancel(&table,100,first,JOBSCHED_TICKET_HEX)==0,
		"the owner can cancel an unclaimed ticket");
	check(jobsched_table_cancel(&table,101,second,JOBSCHED_TICKET_HEX)==0,
		"the other owner can cancel its own ticket");
	check(jobsched_table_schedule(&table,100,0,first)==0,
		"a cancelled ticket releases the per-UID slot");
	driver.now=1000+JOBSCHED_TICKET_TTL_MS-1;
	check(jobsched_table_claim(&table,100,first,JOBSCHED_TICKET_HEX)==0,
		"claim succeeds one millisecond before the TTL boundary");
	driver.now=1000;
	check(jobsched_table_schedule(&table,100,0,first)==0,
		"a new ticket can be scheduled after claim");
	driver.now=1000+JOBSCHED_TICKET_TTL_MS;
	check(jobsched_table_expire(&table,&expired)==0&&expired==1,
		"the TTL expires exactly at its monotonic deadline");
	jobsched_table_counts(&table,&tickets,&waiters);
	check(tickets==0&&waiters==0,"expiry returns all resources");
	check(jobsched_table_schedule(&table,100,0,first)==0&&
		jobsched_table_wait(&table,100,first,JOBSCHED_TICKET_HEX)==0&&
		jobsched_table_unwait(&table,100,first,JOBSCHED_TICKET_HEX)==0&&
		jobsched_table_unwait(&table,100,first,JOBSCHED_TICKET_HEX)==ENOENT,
		"cancelling a wait releases its bounded slot");
	check(jobsched_table_cancel(&table,100,first,JOBSCHED_TICKET_HEX)==0,
		"cleanup removes the final lifecycle fixture");
	check(jobsched_table_claim(&table,100,"bad-ticket",sizeof("bad-ticket")-1)==EINVAL,
		"malformed tickets are rejected before lookup");
	{
		char raw[JOBSCHED_TICKET_HEX],long_token[JOBSCHED_TICKET_HEX+2];
		memset(long_token,'a',sizeof(long_token));
		check(jobsched_table_schedule(&table,100,0,first)==0,
			"a token-format fixture can be scheduled");
		memcpy(raw,first,sizeof(raw));
		check(jobsched_table_claim(&table,100,raw,sizeof(raw))==0,
			"a 32-byte token without a NUL is accepted");
		check(jobsched_table_schedule(&table,100,0,first)==0&&
			jobsched_table_claim(&table,100,long_token,JOBSCHED_TICKET_HEX+1)==EINVAL,
			"a 33-byte token without a NUL is rejected");
		check(jobsched_table_claim(&table,100,long_token,sizeof(long_token))==EINVAL,
			"an overlong token is rejected without scanning it");
		memcpy(raw,first,sizeof(raw));
		raw[7]=0;
		check(jobsched_table_claim(&table,100,raw,sizeof(raw))==EINVAL,
			"a NUL inside a token is rejected");
		check(jobsched_table_cancel(&table,100,first,JOBSCHED_TICKET_HEX)==0,
			"the token format fixture can be cleaned up");
	}
	{
		char wait_token[JOBSCHED_TICKET_HEX+1],cancel_token[JOBSCHED_TICKET_HEX+1],
			expire_token[JOBSCHED_TICKET_HEX+1];
		driver.now=3000;
		check(jobsched_table_schedule(&table,100,0,wait_token)==0&&
			jobsched_table_schedule(&table,100,0,cancel_token)==0&&
			jobsched_table_schedule(&table,100,0,expire_token)==0,
			"boundary fixtures create independent tickets");
		driver.now=3000+JOBSCHED_TICKET_TTL_MS-1;
		check(jobsched_table_wait(&table,100,wait_token,JOBSCHED_TICKET_HEX)==0,
			"wait succeeds one millisecond before expiry");
		jobsched_table_counts(&table,&tickets,&waiters);
		check(tickets==3&&waiters==1,"a live wait increments only its waiter count");
		check(jobsched_table_unwait(&table,100,wait_token,JOBSCHED_TICKET_HEX)==0&&
			jobsched_table_cancel(&table,100,wait_token,JOBSCHED_TICKET_HEX)==0&&
			jobsched_table_cancel(&table,100,cancel_token,JOBSCHED_TICKET_HEX)==0&&
			jobsched_table_cancel(&table,100,expire_token,JOBSCHED_TICKET_HEX)==0,
			"unwait and cancel succeed one millisecond before expiry");
		driver.now=4000;
		check(jobsched_table_schedule(&table,100,0,wait_token)==0&&
			jobsched_table_schedule(&table,100,0,cancel_token)==0&&
			jobsched_table_schedule(&table,100,0,expire_token)==0,
			"expiry boundary fixtures can be recreated");
		driver.now=4000+JOBSCHED_TICKET_TTL_MS;
		check(jobsched_table_wait(&table,100,wait_token,JOBSCHED_TICKET_HEX)==ENOENT&&
			jobsched_table_unwait(&table,100,cancel_token,JOBSCHED_TICKET_HEX)==ENOENT&&
			jobsched_table_cancel(&table,100,expire_token,JOBSCHED_TICKET_HEX)==ENOENT,
			"wait, unwait, and cancel reject tickets at the TTL boundary");
		jobsched_table_counts(&table,&tickets,&waiters);
		check(tickets==0&&waiters==0,
			"expired token operations release ticket and waiter accounting");
	}
	{
		char near_token[JOBSCHED_TICKET_HEX+1],near_wait[JOBSCHED_TICKET_HEX+1];
		driver.now=UINT64_MAX-JOBSCHED_TICKET_TTL_MS-1;
		check(jobsched_table_schedule(&table,100,0,near_token)==0&&
			jobsched_table_schedule(&table,100,0,near_wait)==0,
			"a clock value near UINT64_MAX can create tickets");
		driver.now=UINT64_MAX-2;
		check(jobsched_table_claim(&table,100,near_token,JOBSCHED_TICKET_HEX)==0&&
			jobsched_table_wait(&table,100,near_wait,JOBSCHED_TICKET_HEX)==0,
			"near-maximum time preserves the one-millisecond TTL boundary");
		driver.now=UINT64_MAX-1;
		check(jobsched_table_expire(&table,&expired)==0&&expired==1,
			"near-maximum time expires by subtraction without overflow");
		jobsched_table_counts(&table,&tickets,&waiters);
		check(tickets==0&&waiters==0,"near-maximum expiry releases resources");
	}
	{
		char backward_wait[JOBSCHED_TICKET_HEX+1];
		char backward_claim[JOBSCHED_TICKET_HEX+1];
		char backward_cancel[JOBSCHED_TICKET_HEX+1];
		char wrapped[JOBSCHED_TICKET_HEX+1];
		driver.now=5000;
		check(jobsched_table_schedule(&table,100,0,backward_wait)==0&&
			jobsched_table_schedule(&table,100,0,backward_claim)==0&&
			jobsched_table_schedule(&table,100,0,backward_cancel)==0,
			"backward-clock fixtures create tickets");
		driver.now=4999;
		check(jobsched_table_wait(&table,100,backward_wait,
			JOBSCHED_TICKET_HEX)==EOVERFLOW&&
			jobsched_table_claim(&table,100,backward_claim,
			JOBSCHED_TICKET_HEX)==EOVERFLOW&&
			jobsched_table_cancel(&table,100,backward_cancel,
			JOBSCHED_TICKET_HEX)==EOVERFLOW,
			"backward clock rejects wait, claim, and cancel");
		jobsched_table_counts(&table,&tickets,&waiters);
		check(tickets==0&&waiters==0,
			"backward clock releases all affected tickets");
		driver.now=UINT64_MAX-1;
		check(jobsched_table_schedule(&table,100,0,wrapped)==0,
			"wraparound fixture creates a ticket");
		driver.now=0;
		check(jobsched_table_expire(&table,&expired)==EOVERFLOW&&expired==1,
			"clock wraparound rejects and expires the ticket");
		jobsched_table_counts(&table,&tickets,&waiters);
		check(tickets==0&&waiters==0,
			"clock wraparound releases ticket accounting");
	}
	driver.clock_error=EIO;
	check(jobsched_table_schedule(&table,200,0,first)==EIO,
		"a clock failure rejects scheduling");
	driver.clock_error=0;
	driver.random_error=EIO;
	check(jobsched_table_schedule(&table,200,0,first)==EIO,
		"a random source failure rejects scheduling");
	{
		jobsched_driver hooks={.clock=fake_clock,.context=&driver};
		driver.clock_error=0;
		driver.random_error=0;
		driver.random_mode=1;
		driver.default_random_calls=0;
		jobsched_table_init(&table,&hooks);
		default_random_driver=&driver;
		check(jobsched_table_schedule(&table,200,0,first)==0&&
			driver.default_random_calls==2,
			"a short getrandom read is retried until the token is full");
		check(jobsched_table_cancel(&table,200,first,JOBSCHED_TICKET_HEX)==0,
			"the short-read token can be cleaned up");
		driver.random_mode=2;
		driver.default_random_calls=0;
		check(jobsched_table_schedule(&table,200,0,first)==EIO&&
			driver.default_random_calls==1,
			"a getrandom error is returned without retaining a ticket");
		driver.random_mode=4;
		driver.default_random_calls=0;
		check(jobsched_table_schedule(&table,200,0,first)==0&&
			driver.default_random_calls==2,
			"EINTR is retried before accepting random bytes");
		check(jobsched_table_cancel(&table,200,first,JOBSCHED_TICKET_HEX)==0,
			"the EINTR-retried token can be cleaned up");
		driver.random_mode=5;
		driver.default_random_calls=0;
		driver.observed_errno=-1;
		errno=EAGAIN;
		check(jobsched_table_schedule(&table,200,0,first)==0&&
			driver.default_random_calls==2&&driver.observed_errno==0,
			"short-read retry starts with a clear errno");
		check(jobsched_table_cancel(&table,200,first,JOBSCHED_TICKET_HEX)==0,
			"the cleared-errno token can be cleaned up");
		driver.random_mode=3;
		driver.default_random_calls=0;
		check(jobsched_table_schedule(&table,200,0,first)==EIO&&
			driver.default_random_calls==8,
			"continuous short reads stop at the retry limit");
		default_random_driver=NULL;
	}
	jobsched_table_counts(&table,&tickets,&waiters);
	check(tickets==0&&waiters==0,
		"failed schedules do not leave empty UID or ticket quota records");
}

static void test_collision_and_quotas(void){
	fake_driver driver={.now=7,.seed=1,.collide=true};
	static jobsched_table table;
	char token[JOBSCHED_TICKET_HEX+1],extra[JOBSCHED_TICKET_HEX+1];
	char global_first[JOBSCHED_TICKET_HEX+1];
	char uid55_token[JOBSCHED_TICKET_HEX+1],uid56_token[JOBSCHED_TICKET_HEX+1];
	size_t tickets,waiters;
	fake_init(&driver,&table);
	check(jobsched_table_schedule(&table,1,0,token)==0,
		"the first deterministic ticket is accepted");
	check(jobsched_table_schedule(&table,2,0,extra)==EAGAIN,
		"three repeated ticket collisions return EAGAIN");
	jobsched_table_counts(&table,&tickets,&waiters);
	check(tickets==1&&waiters==0,"a collision does not leak quota");

	driver.collide=false;
	jobsched_table_init(&table,&(jobsched_driver){
		.clock=fake_clock,.random=fake_random,.context=&driver});
	for(unsigned i=0;i<JOBSCHED_TICKETS_PER_UID;i++)
		check(jobsched_table_schedule(&table,55,0,
			i+1==JOBSCHED_TICKETS_PER_UID?uid55_token:token)==0,
			"a UID can use each ticket slot up to its quota");
	check(jobsched_table_schedule(&table,55,0,token)==EDQUOT,
		"the per-UID ticket quota is enforced before the global limit");
	check(jobsched_table_schedule(&table,56,0,uid56_token)==0,
		"another UID is not blocked by a peer UID quota");
	check(jobsched_table_cancel(&table,55,uid55_token,JOBSCHED_TICKET_HEX)==0,
		"cancelling one ticket makes a per-UID slot reusable");
	check(jobsched_table_schedule(&table,55,0,token)==0,
		"the released per-UID ticket slot can be filled again");
	while(jobsched_table_cancel(&table,55,token,JOBSCHED_TICKET_HEX)==0){}
	while(jobsched_table_cancel(&table,56,token,JOBSCHED_TICKET_HEX)==0){}

	jobsched_table_init(&table,&(jobsched_driver){
		.clock=fake_clock,.random=fake_random,.context=&driver});
	for(unsigned uid=0;uid<8;uid++)for(unsigned i=0;i<16;i++)
		check(jobsched_table_schedule(&table,1000+uid,0,
			uid==0&&i==0?global_first:token)==0,
			"global ticket capacity accepts the bounded maximum");
	check(jobsched_table_schedule(&table,2000,0,token)==ENOSPC,
		"the global ticket quota rejects the next ticket");
	check(jobsched_table_cancel(&table,1000,global_first,JOBSCHED_TICKET_HEX)==0&&
		jobsched_table_schedule(&table,2000,0,token)==0,
		"global ticket capacity returns after cancellation");
	while(jobsched_table_cancel(&table,2000,token,JOBSCHED_TICKET_HEX)==0){}
	for(unsigned uid=0;uid<8;uid++)
		for(unsigned i=0;i<16;i++)
			while(jobsched_table_cancel(&table,1000+uid,token,JOBSCHED_TICKET_HEX)==0){}

	jobsched_table_init(&table,&(jobsched_driver){
		.clock=fake_clock,.random=fake_random,.context=&driver});
	for(unsigned i=0;i<9;i++)
		check(jobsched_table_schedule(&table,77,0,token)==0,
			"waiter quota fixture creates enough tickets");
	/* Recreate the token for each slot through the table's deterministic stream. */
	jobsched_table_init(&table,&(jobsched_driver){
		.clock=fake_clock,.random=fake_random,.context=&driver});
	char wait_tokens[JOBSCHED_WAITERS_PER_UID+1][JOBSCHED_TICKET_HEX+1];
	for(unsigned i=0;i<JOBSCHED_WAITERS_PER_UID+1;i++)
		check(jobsched_table_schedule(&table,77,0,wait_tokens[i])==0,
			"per-UID waiter fixture creates independent tickets");
	for(unsigned i=0;i<JOBSCHED_WAITERS_PER_UID;i++)
		check(jobsched_table_wait(&table,77,wait_tokens[i],JOBSCHED_TICKET_HEX)==0,
			"a UID can use each waiter slot up to its quota");
	check(jobsched_table_wait(&table,77,wait_tokens[JOBSCHED_WAITERS_PER_UID],
		JOBSCHED_TICKET_HEX)==EDQUOT,
		"the per-UID waiter quota is enforced");
	jobsched_table_counts(&table,&tickets,&waiters);
	check(tickets==JOBSCHED_WAITERS_PER_UID+1&&waiters==JOBSCHED_WAITERS_PER_UID,
		"per-UID waiter accounting remains bounded");

	jobsched_table_init(&table,&(jobsched_driver){
		.clock=fake_clock,.random=fake_random,.context=&driver});
	char global_wait_tokens[JOBSCHED_WAITERS_MAX+1][JOBSCHED_TICKET_HEX+1];
	for(unsigned i=0;i<JOBSCHED_WAITERS_MAX+1;i++)
		check(jobsched_table_schedule(&table,300+i/8,0,global_wait_tokens[i])==0,
			"global waiter fixture creates enough tickets");
	for(unsigned i=0;i<JOBSCHED_WAITERS_MAX;i++)
		check(jobsched_table_wait(&table,300+i/8,global_wait_tokens[i],
			JOBSCHED_TICKET_HEX)==0,
			"global waiter capacity accepts the bounded maximum");
	check(jobsched_table_wait(&table,300+JOBSCHED_WAITERS_MAX/8,
		global_wait_tokens[JOBSCHED_WAITERS_MAX],JOBSCHED_TICKET_HEX)==ENOSPC,
		"the global waiter quota rejects the next waiter");
	jobsched_table_counts(&table,&tickets,&waiters);
	check(waiters==JOBSCHED_WAITERS_MAX,"global waiter accounting is exact");
}

int main(void){
	test_policy_matrix();
	test_ticket_lifecycle();
	test_collision_and_quotas();
	printf("jobsched selftest: %u passed, %u failed\n",checks-failures,failures);
	return failures?1:0;
}
