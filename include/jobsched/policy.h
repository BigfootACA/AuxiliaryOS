/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_JOB_SCHED_POLICY_H
#define AUXILIARYOS_JOB_SCHED_POLICY_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define JOBSCHED_CONDITION_CHARGING (1U<<0)
#define JOBSCHED_CONDITION_NETWORK  (1U<<1)
#define JOBSCHED_CONDITION_IDLE     (1U<<2)
#define JOBSCHED_CONDITION_ALL      (JOBSCHED_CONDITION_CHARGING| \
	JOBSCHED_CONDITION_NETWORK|JOBSCHED_CONDITION_IDLE)

#define JOBSCHED_TICKET_BYTES 16U
#define JOBSCHED_TICKET_HEX (JOBSCHED_TICKET_BYTES*2U)
#define JOBSCHED_TICKET_TTL_MS UINT64_C(86400000)
#define JOBSCHED_TICKETS_PER_UID 16U
#define JOBSCHED_WAITERS_PER_UID 8U
#define JOBSCHED_TICKETS_MAX 128U
#define JOBSCHED_WAITERS_MAX 64U

typedef uint64_t(*jobsched_clock_fn)(void*context,int*error);
typedef int(*jobsched_random_fn)(void*context,void*buffer,size_t length);

typedef struct jobsched_driver{
	jobsched_clock_fn clock;
	jobsched_random_fn random;
	void*context;
}jobsched_driver;

typedef struct jobsched_ticket{
	char token[JOBSCHED_TICKET_HEX+1];
	uint32_t uid;
	uint8_t requires;
	uint8_t waiting;
	uint64_t created_at;
	bool used;
}jobsched_ticket;

typedef struct jobsched_uid_slot{
	uint32_t uid;
	uint16_t tickets;
	uint16_t waiters;
	bool used;
}jobsched_uid_slot;

typedef struct jobsched_table{
	jobsched_driver driver;
	uint8_t known;
	uint8_t met;
	uint16_t ticket_count;
	uint16_t waiter_count;
	jobsched_ticket tickets[JOBSCHED_TICKETS_MAX];
	jobsched_uid_slot uids[JOBSCHED_TICKETS_MAX];
}jobsched_table;

/* The condition mask is ready only when every requested bit is known and met. */
extern bool jobsched_policy_ready(uint8_t requires,uint8_t known,uint8_t met);

/* The model returns zero or a positive errno; it never sets errno itself. */
extern void jobsched_table_init(jobsched_table*table,const jobsched_driver*driver);
extern int jobsched_table_set_conditions(jobsched_table*table,uint8_t known,uint8_t met);
extern int jobsched_table_schedule(jobsched_table*table,uint32_t uid,
	uint8_t requires,char token[JOBSCHED_TICKET_HEX+1]);
extern int jobsched_table_wait(jobsched_table*table,uint32_t uid,
	const char*token,size_t length);
extern int jobsched_table_unwait(jobsched_table*table,uint32_t uid,
	const char*token,size_t length);
extern int jobsched_table_claim(jobsched_table*table,uint32_t uid,
	const char*token,size_t length);
extern int jobsched_table_cancel(jobsched_table*table,uint32_t uid,
	const char*token,size_t length);
extern int jobsched_table_expire(jobsched_table*table,size_t*expired);
extern void jobsched_table_counts(const jobsched_table*table,
	size_t*tickets,size_t*waiters);

#endif
