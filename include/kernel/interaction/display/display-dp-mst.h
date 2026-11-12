/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DISPLAY_DP_MST_H
#define _KERNEL_DISPLAY_DP_MST_H

#include <defines.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <kernel/task/sync.h>

#define DISPLAY_DP_MST_CHUNK_SIZE 48U
#define DISPLAY_DP_MST_MESSAGE_SIZE 512U
#define DISPLAY_DP_MST_MAX_PORTS 15U
#define DISPLAY_DP_MST_RAD_SIZE 8U

#define DISPLAY_DP_MST_LINK_ADDRESS 0x01
#define DISPLAY_DP_MST_ENUM_PATH_RESOURCES 0x10
#define DISPLAY_DP_MST_ALLOCATE_PAYLOAD 0x11
#define DISPLAY_DP_MST_CLEAR_PAYLOAD_TABLE 0x14
#define DISPLAY_DP_MST_REMOTE_I2C_READ 0x22
#define DISPLAY_DP_MST_POWER_UP_PHY 0x24

struct display_dp_mst_route {
	uint8_t lct;
	uint8_t rad[DISPLAY_DP_MST_RAD_SIZE];
};

struct display_dp_mst_header {
	struct display_dp_mst_route route;
	uint8_t lcr;
	uint8_t length;
	uint8_t sequence;
	bool broadcast;
	bool path;
	bool first;
	bool last;
};

struct display_dp_mst_message {
	struct display_dp_mst_header header;
	uint8_t data[DISPLAY_DP_MST_MESSAGE_SIZE];
	size_t length;
	bool started;
	bool complete;
};

struct display_dp_mst_port {
	uint8_t number;
	uint8_t peer_type;
	uint8_t dpcd_revision;
	uint8_t streams;
	uint8_t sinks;
	uint8_t guid[16];
	uint16_t full_pbn;
	uint16_t available_pbn;
	bool input;
	bool message_capable;
	bool plugged;
	bool legacy_plugged;
};

struct display_dp_mst_branch {
	struct display_dp_mst_route route;
	uint8_t guid[16];
	struct display_dp_mst_port ports[DISPLAY_DP_MST_MAX_PORTS];
	unsigned int port_count;
};

struct display_dp_mst_payload {
	uint16_t pbn;
	uint8_t vcpi;
	uint8_t start_slot;
	uint8_t slots;
	uint8_t port;
	/* Keep slot/VCPI ownership until checked source retirement completes. */
	bool local;
	bool remote;
	bool retiring;
	bool sink_removed;
	uint64_t generation;
};

struct display_dp_aux;

struct display_dp_mst {
	struct display_dp_aux *aux;
	mutex lock;
	struct display_dp_mst_branch root;
	uint64_t slots_used;
	uint64_t vcpi_used;
	uint64_t generation;
	uint8_t sequence;
	bool enabled;
	bool discovered;
	bool dirty;
};

int display_dp_mst_encode_chunk(const struct display_dp_mst_header *header,
				const uint8_t *body, size_t length,
				uint8_t *wire, size_t capacity, size_t *used);
int display_dp_mst_decode_chunk(const uint8_t *wire, size_t length,
				struct display_dp_mst_header *header,
				size_t *header_size);
int display_dp_mst_append_chunk(struct display_dp_mst_message *message,
				const uint8_t *wire, size_t length);
int display_dp_mst_parse_branch(const uint8_t *reply, size_t length,
				struct display_dp_mst_branch *branch);
int display_dp_mst_bandwidth(uint32_t clock_khz, unsigned int bpp,
			     uint32_t link_khz, unsigned int lanes,
			     uint16_t *pbn, uint8_t *slots);

/* Transactions sleep and must not run from the controller's hard IRQ. */
void display_dp_mst_init(struct display_dp_mst *mst, struct display_dp_aux *aux);
int display_dp_mst_enable(struct display_dp_mst *mst, bool required);
int display_dp_mst_disable(struct display_dp_mst *mst);
int display_dp_mst_discover(struct display_dp_mst *mst);
/* The source must already have stopped sending payloads before forgetting it. */
void display_dp_mst_link_lost(struct display_dp_mst *mst);
int display_dp_mst_poll(struct display_dp_mst *mst, bool *changed);
int display_dp_mst_port_power(struct display_dp_mst *mst, uint8_t port,
			      bool enabled);
int display_dp_mst_read_edid(struct display_dp_mst *mst, uint8_t port,
			     unsigned int block, uint8_t data[128]);
/* Zero VCPI/start selects a free identifier/contiguous run under the MST lock. */
int display_dp_mst_payload_prepare(struct display_dp_mst *mst,
				   struct display_dp_mst_payload *payload);
int display_dp_mst_wait_act(struct display_dp_mst *mst);
int display_dp_mst_payload_complete(struct display_dp_mst *mst,
				    struct display_dp_mst_payload *payload);
/*
 * Begin retains the reservation. Complete(0) certifies checked source/branch
 * ACT and any required stream drain, or that no source was ever programmed.
 */
int display_dp_mst_payload_release_begin(struct display_dp_mst *mst,
					struct display_dp_mst_payload *payload);
int display_dp_mst_payload_release_complete(struct display_dp_mst *mst,
					   struct display_dp_mst_payload *payload,
					   int source_error);
/* Compatibility rollback for payloads never programmed into a source. */
int display_dp_mst_payload_release(struct display_dp_mst *mst,
				   struct display_dp_mst_payload *payload);

#endif
