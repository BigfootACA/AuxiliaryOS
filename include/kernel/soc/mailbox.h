/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_MAILBOX_H
#define _KERNEL_MAILBOX_H
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>

typedef struct device device;
typedef struct mbox_chan mbox_chan;
typedef struct mbox_client mbox_client;
typedef struct mbox_controller mbox_controller;
typedef struct mbox_spec mbox_spec;
typedef struct mbox_chan_ops mbox_chan_ops;
typedef mbox_chan*(*mbox_xlate_fn)(
	mbox_controller*controller,const uint32_t*args,unsigned count
);

#define MBOX_MAX_ARGS 8U
#define MBOX_TXDONE_UNKNOWN 1
#define MBOX_TXDONE_BY_IRQ  2
#define MBOX_TXDONE_BY_POLL 3

typedef void(*mbox_tx_done_fn)(mbox_client*client,void*message,int status);
typedef void(*mbox_rx_callback_fn)(
	mbox_client*client,const void*message,size_t length
);

struct mbox_client{
	device*dev;
	const char*name;
	unsigned tx_tout_ms;
	unsigned rx_tout_ms;
	mbox_tx_done_fn tx_done;
	mbox_rx_callback_fn rx_callback;
	void*con_priv;
	mbox_chan*chan;
};

struct mbox_chan_ops{
	int(*startup)(mbox_chan*chan);
	void(*shutdown)(mbox_chan*chan);
	int(*send_data)(
		mbox_chan*chan,const void*message,size_t length,uint64_t cookie
	);
	bool(*last_tx_done)(mbox_chan*chan);
	int(*peek_data)(mbox_chan*chan,void*message,size_t length,size_t*received);
};

struct mbox_chan{
	mbox_controller*controller;
	device*dev;
	const char*name;
	unsigned index;
	void*con_priv;
	mbox_client*client;
	spinlock lock;
	uint64_t next_cookie;
	uint64_t pending_cookie;
	void*pending_message;
	size_t pending_length;
	int last_status;
	bool allocated;
	bool pending;
};

struct mbox_controller{
	const char*name;
	device*dev;
	mbox_chan*chans;
	unsigned num_chans;
	const mbox_chan_ops*ops;
	mbox_xlate_fn of_xlate;
	void*con_priv;
	spinlock lock;
	mbox_controller*next;
	bool registered;
};

/* A decoded mailbox DT spec. Providers may fill controller directly after
 * resolving a phandle, or leave it for mbox_request_channel_by_spec(). */
struct mbox_spec{
	mbox_controller*controller;
	uint32_t args[MBOX_MAX_ARGS];
	unsigned args_count;
};

extern int mbox_controller_register(mbox_controller*controller);
extern int mbox_controller_unregister(mbox_controller*controller);
extern mbox_controller*mbox_controller_find(const char*name);

extern mbox_chan*mbox_request_channel(mbox_client*client,unsigned index);
extern mbox_chan*mbox_request_channel_by_index(
	device*consumer,mbox_client*client,unsigned index
);
extern mbox_chan*mbox_request_channel_by_name(
	device*consumer,mbox_client*client,const char*name
);
extern mbox_chan*mbox_request_channel_by_spec(
	mbox_client*client,const mbox_spec*spec
);
extern void mbox_free_channel(mbox_chan*chan);

extern int mbox_send_message(mbox_chan*chan,const void*message,size_t length);
extern int mbox_send_message_wait(
	mbox_chan*chan,const void*message,size_t length,unsigned timeout_ms
);
extern int mbox_chan_txdone(mbox_chan*chan,int status);
extern int mbox_chan_txdone_cookie(mbox_chan*chan,uint64_t cookie,int status);
extern int mbox_chan_received_data(mbox_chan*chan,const void*message,size_t length);
extern int mbox_chan_peek_data(
	mbox_chan*chan,void*message,size_t length,size_t*received
);

#endif
