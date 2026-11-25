/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Protocol-independent network interface core.
 */

#ifndef _KERNEL_NETDEVICE_H
#define _KERNEL_NETDEVICE_H
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>

#ifdef __cplusplus
extern "C"{
#endif

#define NETDEV_NAME_LEN    16
#define NETDEV_ADDR_LEN    32
#define NETDEV_DEFAULT_MTU 1500
#define NETDEV_RX_HANDLERS_MAX 16
#define NETDEV_SPEED_UNKNOWN UINT32_MAX
#define NETDEV_DUPLEX_HALF 0U
#define NETDEV_DUPLEX_FULL 1U
#define NETDEV_DUPLEX_UNKNOWN UINT8_MAX

#define NETDEV_FEATURE_TX_CHECKSUM (UINT64_C(1)<<0)
#define NETDEV_FEATURE_TSO4        (UINT64_C(1)<<1)
#define NETDEV_FEATURE_TSO6        (UINT64_C(1)<<2)
#define NETDEV_FEATURE_TSO_ECN     (UINT64_C(1)<<3)
#define NETDEV_FEATURE_USO         (UINT64_C(1)<<4)
#define NETDEV_FEATURE_RX_CHECKSUM (UINT64_C(1)<<5)
#define NETDEV_FEATURE_GRO_HW      (UINT64_C(1)<<6)
#define NETDEV_GSO_SOFTWARE_MAX_SEGMENTS 64U

/* Linux-compatible interface flags used by net/if.h and SIOCGIFFLAGS. */
#define NETDEV_F_UP          0x0001U
#define NETDEV_F_BROADCAST   0x0002U
#define NETDEV_F_DEBUG       0x0004U
#define NETDEV_F_LOOPBACK    0x0008U
#define NETDEV_F_POINTOPOINT 0x0010U
#define NETDEV_F_NOTRAILERS  0x0020U
#define NETDEV_F_RUNNING     0x0040U
#define NETDEV_F_NOARP       0x0080U
#define NETDEV_F_PROMISC     0x0100U
#define NETDEV_F_ALLMULTI    0x0200U
#define NETDEV_F_MASTER      0x0400U
#define NETDEV_F_SLAVE       0x0800U
#define NETDEV_F_MULTICAST   0x1000U
#define NETDEV_F_PORTSEL     0x2000U
#define NETDEV_F_AUTOMEDIA   0x4000U
#define NETDEV_F_DYNAMIC     0x8000U

/* A receive handler with this value observes every link-layer protocol. */
#define NET_PROTOCOL_ALL 0U

typedef struct net_device net_device;
typedef struct net_device_ops net_device_ops;
typedef struct net_device_stats net_device_stats;
typedef struct net_device_info net_device_info;
typedef struct net_packet_handler net_packet_handler;
typedef struct net_packet_info net_packet_info;
typedef struct net_packet_offload net_packet_offload;
typedef struct netdev_unregister_notifier netdev_unregister_notifier;
/* The emitter must consume or copy each segment before returning. */
typedef int(*netdev_segment_emit_fn)(
	const void*packet,size_t length,void*private
);
struct device;
struct mm_struct;
struct socket;

typedef enum netdev_checksum_state{
	NETDEV_CHECKSUM_NONE=0,
	NETDEV_CHECKSUM_PARTIAL,
	NETDEV_CHECKSUM_VALIDATED,
}netdev_checksum_state;

typedef enum netdev_gso_type{
	NETDEV_GSO_NONE=0,
	NETDEV_GSO_TCPV4,
	NETDEV_GSO_TCPV6,
	NETDEV_GSO_UDPV4,
	NETDEV_GSO_UDPV6,
}netdev_gso_type;

struct net_packet_offload{
	netdev_checksum_state checksum_state;
	netdev_gso_type gso_type;
	uint16_t checksum_start;
	uint16_t checksum_offset;
	uint16_t header_length;
	uint16_t gso_size;
	bool ecn;
};

struct net_device_ops{
	int(*open)(net_device*dev);
	int(*stop)(net_device*dev);
	int(*start_xmit)(net_device*dev,const void*packet,size_t length);
	int(*start_xmit_offload)(
		net_device*dev,const void*packet,size_t length,
		const net_packet_offload*offload
	);
	int(*start_xmit_protocol)(
		net_device*dev,uint16_t protocol,const void*packet,size_t length
	);
	int(*set_mtu)(net_device*dev,uint32_t mtu);
	int(*set_mac_address)(net_device*dev,const void*address,size_t length);
	int(*set_rx_mode)(net_device*dev,uint32_t flags);
	int(*set_features)(net_device*dev,uint64_t features);
	int(*vlan_rx_add_vid)(net_device*dev,uint16_t protocol,uint16_t vid);
	int(*vlan_rx_kill_vid)(net_device*dev,uint16_t protocol,uint16_t vid);
	const char*link_kind;
};

struct net_device_stats{
	uint64_t rx_packets;
	uint64_t tx_packets;
	uint64_t rx_bytes;
	uint64_t tx_bytes;
	uint64_t rx_dropped;
	uint64_t tx_dropped;
	uint64_t rx_errors;
	uint64_t tx_errors;
	uint64_t rx_missed_errors;
	uint64_t rx_fifo_errors;
	uint64_t rx_length_errors;
	uint64_t rx_over_errors;
	uint64_t rx_crc_errors;
	uint64_t rx_frame_errors;
	uint64_t rx_compressed;
	uint64_t multicast;
	uint64_t tx_fifo_errors;
	uint64_t collisions;
	uint64_t tx_carrier_errors;
	uint64_t tx_aborted_errors;
	uint64_t tx_window_errors;
	uint64_t tx_heartbeat_errors;
	uint64_t tx_compressed;
};

struct net_device{
	spinlock lock;
	spinlock tx_lock;
	/* Serializes sleepable lifecycle/configuration callbacks. */
	mutex lifecycle_lock;
	/* Lifecycle drainers block admission under tx_lock and wait for activity
	 * without holding a spinlock across the driver's start_xmit callback. */
	wait_queue tx_wait;
	/* Driver-controlled backpressure for a full hardware TX ring. */
	wait_queue tx_ready_wait;
	work_struct carrier_work;
	net_device*next;
	const net_device_ops*ops;
	struct device*parent;
	void*private;
	size_t private_size;
	char name[NETDEV_NAME_LEN];
	uint32_t ifindex;
	/* Changes every time this name is registered again. */
	uint32_t incarnation;
	uint32_t flags;
	uint32_t mtu;
	uint32_t tx_queue_len;
	// sends within the sending, never through a queue: a link's, whose loops only that bounds
	bool no_queue;
	bool wireless;
	bool usb;
	uint32_t speed;
	uint16_t type;
	uint8_t addr_len;
	uint8_t duplex;
	uint8_t dev_addr[NETDEV_ADDR_LEN];
	net_device_stats stats;
	uint64_t hw_features;
	uint64_t features;
	uint32_t gso_max_size;
	uint16_t gso_max_segments;
	uint32_t rx_user_flags;
	unsigned promiscuity;
	unsigned allmulti;
	unsigned refcnt;
	bool registered;
	/* Set while a lifecycle callback has quiesced the TX data path. */
	bool tx_blocked;
	/* Set by a driver while no TX descriptor is available. */
	bool tx_stopped;
	/* Set before unregister quiesces protocol receive callbacks. */
	bool rx_blocked;
	/* A failed stop leaves the interface administratively down and keeps the
	 * registry reference alive.  A later down/unregister operation retries it. */
	bool stop_pending;
	unsigned tx_active;
	unsigned rx_active;
	/* Pending and reserved copies share the queue limits and lifecycle drain. */
	list_queue tx_pending;
	size_t tx_pending_packets;
	size_t tx_pending_bytes;
	uint64_t tx_wake_generation;
	bool tx_queue_running;
	/* Protected by the deferred transmit scheduler lock. */
	net_device *tx_schedule_next;
	uint64_t tx_retry_deadline;
	bool tx_scheduled;
};

typedef void(*netdev_unregister_notify_fn)(net_device*dev);
struct netdev_unregister_notifier{
	netdev_unregister_notify_fn notify;
	// optional: dev's address or MTU changed, called with no lock of dev's held
	netdev_unregister_notify_fn changed;
	// after the interface is visible in the registry, with no device lock held
	netdev_unregister_notify_fn added;
	netdev_unregister_notifier*next;
	unsigned active;
	bool registered;
};

struct net_device_info{
	char name[NETDEV_NAME_LEN];
	uint32_t ifindex;
	uint32_t incarnation;
	uint32_t flags;
	uint32_t mtu;
	uint32_t tx_queue_len;
	uint32_t speed;
	uint16_t type;
	uint8_t addr_len;
	uint8_t duplex;
	uint8_t dev_addr[NETDEV_ADDR_LEN];
	net_device_stats stats;
	uint64_t hw_features;
	uint64_t features;
	uint32_t gso_max_size;
	uint16_t gso_max_segments;
};

typedef enum net_packet_hash_type{
	NET_PACKET_HASH_NONE=0,
	NET_PACKET_HASH_L3,
	NET_PACKET_HASH_L4,
}net_packet_hash_type;

struct net_packet_info{
	const void*link_header;
	size_t link_header_length;
	const uint8_t*source_address;
	size_t source_address_length;
	uint32_t hash;
	net_packet_hash_type hash_type;
	uint8_t packet_type;
	bool outgoing;
	void*origin;
	net_packet_offload offload;
	/* Original wire accounting for a software receive aggregate. */
	uint16_t rx_segments;
	size_t rx_wire_length;
};

struct net_packet_handler{
	uint16_t protocol;
	int(*receive)(
		net_device*dev,uint16_t protocol,
		const void*packet,size_t length,const net_packet_info*info,
		void*private
	);
	void*private;
	net_packet_handler*next;
	unsigned active;
	bool receive_outgoing;
	bool registered;
};

extern net_device*netdev_alloc(
	size_t private_size,const char*name,const net_device_ops*ops
);
extern net_device*netdev_get(net_device*dev);
extern void netdev_put(net_device*dev);
#ifdef CONFIG_FULL_SELFTEST
extern void netdev_selftest_ref_probe_start(net_device*dev);
extern int netdev_selftest_ref_probe_stop(void);
#endif
extern void*netdev_priv(net_device*dev);
extern int netdev_register(net_device*dev);
/* A stop failure leaves the device registered, administratively down and
 * owned by the registry; callers must retry before releasing driver state. */
extern int netdev_unregister(net_device*dev);
extern int netdev_unregister_uninterruptible(net_device*dev);
// every notifier's changed told that dev's address or MTU changed; with no lock of dev's held
extern void netdev_notify_changed(net_device*dev);
extern int netdev_register_unregister_notifier(
	netdev_unregister_notifier*notifier
);
extern int netdev_unregister_unregister_notifier(
	netdev_unregister_notifier*notifier
);
extern net_device*netdev_get_loopback(void);
extern net_device*netdev_get_by_name(const char*name);
extern net_device*netdev_get_by_index(uint32_t ifindex);
extern int netdev_snapshot(
	net_device_info*out,size_t capacity,size_t*written,size_t*total
);
extern int netdev_set_up(net_device*dev,bool up);
extern int netdev_set_carrier(net_device*dev,bool carrier);
extern bool netdev_default_route_up(net_device*dev);
extern bool netdev_default_route_better(uint32_t metric,unsigned priority,
	uint32_t ifindex,uint32_t best_metric,unsigned best_priority,
	uint32_t best_ifindex);
extern int netdev_set_link_settings(
	net_device*dev,uint32_t speed,uint8_t duplex
);
extern int netdev_set_mtu(net_device*dev,uint32_t mtu);
extern int netdev_set_name(net_device*dev,const char*name);
/* Canonical network interface object for an already referenced device. */
extern int netdev_ipcbus_path(const net_device*dev,char*path,size_t size);
extern int netdev_set_tx_queue_len(net_device*dev,uint32_t length);
extern int netdev_set_features(net_device*dev,uint64_t features);
extern int netdev_set_flags(net_device*dev,uint32_t flags,uint32_t mask);
extern int netdev_vlan_rx_add_vid(
	net_device*dev,uint16_t protocol,uint16_t vid
);
extern int netdev_vlan_rx_kill_vid(
	net_device*dev,uint16_t protocol,uint16_t vid
);
extern bool netdev_vlan_configured(net_device*dev,uint16_t vid);
extern int netdev_vlan_create(
	net_device*lower,const char*name,uint16_t vid,uint8_t priority
);
extern int netdev_vlan_remove(const char*name);
extern int netdev_vlan_set_priority(const char*name,uint8_t priority);
extern int netdev_vlan_set_priority_for(
	net_device*lower,uint16_t vid,uint8_t priority
);
extern uint16_t netdev_vlan_id(net_device*dev);
extern int netdev_change_rx_mode(net_device*dev,uint32_t flag,int delta);
extern int netdev_set_address(net_device*dev,const void*address,size_t length);
extern int netdev_get_info(net_device*dev,net_device_info*info);
extern int netdev_xmit(net_device*dev,const void*packet,size_t length);
extern int netdev_xmit_ex(
	net_device*dev,const void*packet,size_t length,bool nonblock,
	uint64_t timeout_ms
);
extern int netdev_xmit_offload(
	net_device*dev,const void*packet,size_t length,
	const net_packet_offload*offload
);
extern int netdev_xmit_offload_ex(
	net_device*dev,const void*packet,size_t length,
	const net_packet_offload*offload,bool nonblock,uint64_t timeout_ms
);
extern int netdev_gso_segment_tcp(
	const void*packet,size_t length,const net_packet_offload*offload,
	netdev_segment_emit_fn emit,void*private
);
extern int netdev_gso_segment_udp(
	const void*packet,size_t length,const net_packet_offload*offload,
	netdev_segment_emit_fn emit,void*private
);
extern int netdev_xmit_protocol(
	net_device*dev,uint16_t protocol,const void*packet,size_t length
);
extern int netdev_xmit_protocol_ex(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	bool nonblock,uint64_t timeout_ms
);
extern int netdev_tx_stop(net_device*dev);
extern int netdev_tx_wake(net_device*dev);
extern int netdev_tx_wait(net_device*dev,uint64_t timeout_ms);
/* Zero accepts the frame; deferred output owns a private copy. */
extern int netdev_queue_xmit(net_device *dev, const void *packet, size_t length);
extern int netdev_queue_xmit_protocol(net_device *dev, uint16_t protocol,
				      const void *packet, size_t length);
extern int netdev_queue_xmit_offload(net_device *dev, const void *packet,
				     size_t length, const net_packet_offload *offload);
extern void netdev_account_rx_error(net_device*dev);
extern int netdev_receive(
	net_device*dev,uint16_t protocol,const void*packet,size_t length
);
extern int netdev_receive_info(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	const net_packet_info*info
);
extern int netdev_packet_outgoing(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	const net_packet_info*info
);
extern int netdev_ioctl(
	struct socket*sock,uint64_t action,uint64_t value,
	struct mm_struct*mm,intn_t*result
);
extern int net_packet_handler_register(net_packet_handler*handler);
extern int net_packet_handler_unregister(net_packet_handler*handler);
#ifdef CONFIG_SELFTEST
extern void(*netdev_test_carrier_hook)(net_device*dev);
#endif
extern int network_selftest(void);

#ifdef __cplusplus
}
#endif
#endif
