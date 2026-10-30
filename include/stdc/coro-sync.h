/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _CORO_SYNC_H
#define _CORO_SYNC_H
#include<coro.h>

typedef struct coro_channel coro_channel;
typedef struct coro_mutex coro_mutex;
typedef struct coro_condition coro_condition;

extern coro_channel*coro_channel_create(size_t capacity,size_t item_size);
extern int coro_channel_send(coro_channel*channel,const void*item,coro_deadline deadline);
extern int coro_channel_receive(coro_channel*channel,void*item,coro_deadline deadline);
extern int coro_channel_close(coro_channel*channel);
extern int coro_channel_destroy(coro_channel*channel);
extern coro_mutex*coro_mutex_create(void);
extern int coro_mutex_lock(coro_mutex*mutex,coro_deadline deadline);
extern int coro_mutex_unlock(coro_mutex*mutex);
extern int coro_mutex_destroy(coro_mutex*mutex);
extern coro_condition*coro_condition_create(void);
extern int coro_condition_wait(coro_condition*condition,coro_mutex*mutex,coro_deadline deadline);
extern int coro_condition_signal(coro_condition*condition,int all);
extern int coro_condition_destroy(coro_condition*condition);
#endif
