/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _NETDEVICE_TX_QUEUE_H
#define _NETDEVICE_TX_QUEUE_H

#include <kernel/net/netdevice.h>

int netdev_offload_validate_locked(const struct net_device *dev, size_t length,
				   const struct net_packet_offload *offload,
				   size_t *segments);
int netdev_xmit_queued(net_device *dev, uint16_t protocol, const void *packet,
		       size_t length, bool protocol_aware,
		       const net_packet_offload *offload);
void netdev_tx_queue_kick(net_device *dev);
void netdev_tx_queue_purge(net_device *dev);

#endif
