/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef AUX_WIREGUARD_H
#define AUX_WIREGUARD_H

#include<endian.h>
#include<list.h>
#include<string.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include<kernel/task/workqueue.h>
#include"protocol.h"

#define WG_REKEY_MS 120000U
#define WG_REJECT_MS 180000U
#define WG_RETRY_MS 5000U
#define WG_COOKIE_MS 115000U
#define WG_INIT_RATE_MS 50U
#define WG_RETRIES 18
#define WG_QUEUE_MAX 32
#define WG_MAX_DEVICES 16

struct wg_config{
	char name[NETDEV_NAME_LEN],underlay[NETDEV_NAME_LEN];
	uint32_t address,allowed_ip,endpoint;
	uint16_t listen_port,endpoint_port;
	uint8_t secret[32],peer[32];
};

struct wg_peer{
	struct wg_identity id;
	uint64_t last_response;
};

struct wg_device{
	net_device*dev;
	net_device*underlay;
	struct file*udp_file;
	socket*udp;
	work_struct work;
	delayed_work timer;
	spinlock queue_lock;
	list_queue queue;
	unsigned queued;
	bool active;
	uint32_t address,allowed_ip,endpoint;
	uint16_t listen_port,endpoint_port;
	struct wg_peer peer;
	struct wg_handshake handshake;
	struct wg_session sessions[3];
	struct wg_session*current,*previous,*pending;
	uint64_t last_init,cookie_until;
	uint8_t timestamp[12],cookie[16];
	unsigned tries;
	bool established;
	uint8_t rx_buf[WG_WIRE_MAX],tx_buf[WG_WIRE_MAX];
};

extern int wg_create(const struct wg_config*config,net_device**out);
extern int wg_destroy(net_device*dev);

#endif
