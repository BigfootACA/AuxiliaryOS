// SPDX-License-Identifier: LGPL-3.0-or-later
/* Synchronous AUX transactions; protocol layout follows drm_dp_mst_topology.c. */
#include <assert.h>
#include <kernel/core/of.h>
#include <kernel/core/kernel.h>
#include <kernel/interaction/display/display.h>
#include <kernel/interaction/display/display-dp-mst.h>
#include <kernel/time/timer.h>
#include <errno.h>
#include <string.h>

#define MST_CAP 0x021
#define MST_CONTROL 0x111
#define MST_ENABLE 0x07
#define MST_PAYLOAD_SET 0x1c0
#define MST_PAYLOAD_STATUS 0x2c0
#define MST_TABLE_UPDATED 0x01
#define MST_ACT_HANDLED 0x02
#define MST_DOWN_REQUEST 0x1000
#define MST_UP_REPLY 0x1200
#define MST_DOWN_REPLY 0x1400
#define MST_UP_REQUEST 0x1600
#define MST_SERVICE_IRQ 0x2003
#define MST_REPLY_READY 0x10
#define MST_REQUEST_READY 0x20
#define MST_TRANSACTION_MS 4000U

static int mst_read(struct display_dp_mst *mst, uint32_t address,
		    void *data, size_t length)
{
	int error = display_dp_dpcd_read(mst->aux, address, data, length);

	return error < 0 ? -error : error;
}

static int mst_write(struct display_dp_mst *mst, uint32_t address,
		     const void *data, size_t length)
{
	int error = display_dp_dpcd_write(mst->aux, address, data, length);

	return error < 0 ? -error : error;
}

static int mst_write_byte(struct display_dp_mst *mst, uint32_t address,
			  uint8_t value)
{
	return mst_write(mst, address, &value, 1);
}

static int mst_receive(struct display_dp_mst *mst, uint32_t address,
		       struct display_dp_mst_message *message)
{
	uint8_t wire[DISPLAY_DP_MST_CHUNK_SIZE];
	struct display_dp_mst_header header;
	size_t header_size, length;
	int error;

	error = mst_read(mst, address, wire, 16);
	if (error)
		return error;
	error = display_dp_mst_decode_chunk(wire, 16, &header, &header_size);
	if (error)
		return error;
	length = header_size + header.length;
	if (length > 16) {
		error = mst_read(mst, address + 16, wire + 16, length - 16);
		if (error)
			return error;
	}
	return display_dp_mst_append_chunk(message, wire, length);
}

static int mst_up_request(struct display_dp_mst *mst)
{
	struct display_dp_mst_message message = { 0 };
	uint64_t started = timer_read_milliseconds();
	uint8_t wire[DISPLAY_DP_MST_CHUNK_SIZE], status, reply;
	size_t used;
	int error;

	do {
		error = mst_read(mst, MST_SERVICE_IRQ, &status, 1);
		if (error)
			return error;
		if (status & MST_REQUEST_READY) {
			error = mst_receive(mst, MST_UP_REQUEST, &message);
			if (!error)
				error = mst_write_byte(mst, MST_SERVICE_IRQ,
						       MST_REQUEST_READY);
			if (error)
				return error;
		}
		if (!message.complete)
			usleep(1000);
	} while (!message.complete &&
		 timer_read_milliseconds() - started < MST_TRANSACTION_MS);
	if (!message.complete)
		return ETIMEDOUT;
	reply = message.data[0] & 0x7f;
	if (reply != 0x02 && reply != 0x13)
		return ENOTSUP;
	if (message.header.route.lct != mst->root.route.lct ||
	    memcmp(message.header.route.rad, mst->root.route.rad,
		   mst->root.route.lct / 2))
		return EPROTO;
	/* ACKs target our primary branch, never a route supplied by the sink. */
	message.header.route = mst->root.route;
	message.header.first = true;
	message.header.last = true;
	message.header.broadcast = true;
	message.header.path = false;
	message.header.lcr = 6;
	message.header.sequence = mst->sequence;
	error = display_dp_mst_encode_chunk(&message.header, &reply, 1,
					    wire, sizeof(wire), &used);
	if (!error)
		error = mst_write(mst, MST_UP_REPLY, wire, used);
	if (!error)
		mst->dirty = true;
	return error;
}

static int mst_transaction(struct display_dp_mst *mst,
			   const struct display_dp_mst_route *route,
			   const uint8_t *request, size_t length, bool path,
			   struct display_dp_mst_message *reply)
{
	struct display_dp_mst_header header = {
		.route = *route,
		.lcr = route->lct - 1,
		.path = path,
		.first = true,
		.last = true,
		.sequence = mst->sequence,
	};
	uint8_t wire[DISPLAY_DP_MST_CHUNK_SIZE], status;
	uint64_t started;
	size_t used;
	int error, acknowledged;

	if (request[0] == DISPLAY_DP_MST_CLEAR_PAYLOAD_TABLE) {
		header.broadcast = true;
		header.path = true;
		header.lcr = 6;
	}
	error = display_dp_mst_encode_chunk(&header, request, length, wire,
					    sizeof(wire), &used);
	if (error)
		return error;
	memzero(reply, sizeof(*reply));
	/* A failed transaction may still produce a late reply. */
	mst->sequence ^= 1;
	error = mst_write(mst, MST_DOWN_REQUEST, wire, used);
	if (error)
		return error;
	started = timer_read_milliseconds();
	do {
		error = mst_read(mst, MST_SERVICE_IRQ, &status, 1);
		if (error)
			return error;
		if (status & MST_REQUEST_READY) {
			error = mst_up_request(mst);
			if (error)
				return error;
		}
		if (status & MST_REPLY_READY) {
			error = mst_receive(mst, MST_DOWN_REPLY, reply);
			acknowledged = mst_write_byte(mst, MST_SERVICE_IRQ,
						     MST_REPLY_READY);
			if (error || acknowledged)
				return error ? error : acknowledged;
			if (reply->header.sequence != header.sequence) {
				memzero(reply, sizeof(*reply));
				continue;
			}
			if (reply->header.route.lct != route->lct ||
			    memcmp(reply->header.route.rad, route->rad,
				   route->lct / 2))
				return EPROTO;
			if (reply->complete) {
				if ((reply->data[0] & 0x7f) != request[0])
					return EPROTO;
				return reply->data[0] & 0x80 ? EREMOTEIO : 0;
			}
		}
		usleep(1000);
	} while (timer_read_milliseconds() - started < MST_TRANSACTION_MS);
	return ETIMEDOUT;
}

static int mst_table(struct display_dp_mst *mst, uint8_t vcpi,
		     uint8_t start_slot, uint8_t slots)
{
	uint8_t allocation[] = { vcpi, start_slot, slots };
	uint8_t status;
	unsigned int retry;
	int error;

	error = mst_write_byte(mst, MST_PAYLOAD_STATUS, MST_TABLE_UPDATED);
	if (error)
		return error;
	error = mst_write(mst, MST_PAYLOAD_SET, allocation, sizeof(allocation));
	if (error)
		return error;
	for (retry = 0; retry < 20; retry++) {
		error = mst_read(mst, MST_PAYLOAD_STATUS, &status, 1);
		if (error)
			return error;
		if (status & MST_TABLE_UPDATED)
			return 0;
		usleep(10000);
	}
	return ETIMEDOUT;
}

void display_dp_mst_init(struct display_dp_mst *mst, struct display_dp_aux *aux)
{
	memzero(mst, sizeof(*mst));
	mst->aux = aux;
	mst->generation = 1;
	mst->root.route.lct = 1;
	mutex_init(&mst->lock, "dp-mst");
}

int display_dp_mst_enable(struct display_dp_mst *mst, bool required)
{
	struct display_dp_mst_message reply;
	uint8_t capability = 1, request = DISPLAY_DP_MST_CLEAR_PAYLOAD_TABLE;
	int error;

	if (!mst || !mst->aux)
		return EINVAL;
	mutex_lock_uninterruptible(&mst->lock);
	if (mst->enabled) {
		error = 0;
		goto out;
	}
	if (!required) {
		error = mst_read(mst, MST_CAP, &capability, 1);
		if (error)
			goto out;
		if (!(capability & 1)) {
			error = ENOTSUP;
			goto out;
		}
	} else {
		/* A fixed MST topology can omit MSTM_CAP, as supported by msm DP. */
		log_info("enabling required MST topology without MSTM_CAP");
	}
	error = mst_write_byte(mst, MST_CONTROL, MST_ENABLE);
	if (error)
		goto out;
	mst->enabled = true;
	error = mst_table(mst, 0, 0, 63);
	if (!error)
		error = mst_transaction(mst, &mst->root.route, &request, 1,
					false, &reply);
	if (error) {
		/* Initialization is incomplete even when the rollback is ambiguous. */
		(void)mst_write_byte(mst, MST_CONTROL, 0);
		mst->enabled = false;
	}
out:
	mutex_unlock(&mst->lock);
	return error;
}

int display_dp_mst_disable(struct display_dp_mst *mst)
{
	int error = 0;

	if (!mst)
		return EINVAL;
	mutex_lock_uninterruptible(&mst->lock);
	if (mst->slots_used || mst->vcpi_used) {
		error = EBUSY;
		goto out;
	}
	if (mst->enabled) {
		error = mst_write_byte(mst, MST_CONTROL, 0);
		if (!error) {
			mst->enabled = false;
			mst->discovered = false;
			mst->slots_used = 0;
			mst->vcpi_used = 0;
			mst->generation++;
			mst->root.port_count = 0;
		}
	}
out:
	mutex_unlock(&mst->lock);
	return error;
}

void display_dp_mst_link_lost(struct display_dp_mst *mst)
{
	mutex_lock_uninterruptible(&mst->lock);
	mst->enabled = false;
	mst->discovered = false;
	mst->slots_used = 0;
	mst->vcpi_used = 0;
	mst->generation++;
	mst->root.port_count = 0;
	mst->dirty = false;
	mutex_unlock(&mst->lock);
}

int display_dp_mst_poll(struct display_dp_mst *mst, bool *changed)
{
	uint8_t status;
	int error = 0;

	if (!mst || !changed)
		return EINVAL;
	*changed = false;
	mutex_lock_uninterruptible(&mst->lock);
	if (mst->enabled) {
		error = mst_read(mst, MST_SERVICE_IRQ, &status, 1);
		if (!error && (status & MST_REQUEST_READY))
			error = mst_up_request(mst);
		if (!error && (status & MST_REPLY_READY))
			error = mst_write_byte(mst, MST_SERVICE_IRQ, MST_REPLY_READY);
		*changed = mst->dirty;
	}
	mutex_unlock(&mst->lock);
	return error;
}

int display_dp_mst_discover(struct display_dp_mst *mst)
{
	struct display_dp_mst_message reply;
	uint8_t request[2] = { DISPLAY_DP_MST_LINK_ADDRESS };
	unsigned int i;
	int error;

	if (!mst)
		return EINVAL;
	mutex_lock_uninterruptible(&mst->lock);
	if (!mst->enabled) {
		error = ENODEV;
		goto out;
	}
	mst->discovered = false;
	error = mst_transaction(mst, &mst->root.route, request, 1, false,
				&reply);
	if (!error)
		error = display_dp_mst_parse_branch(reply.data, reply.length,
						    &mst->root);
	for (i = 0; !error && i < mst->root.port_count; i++) {
		struct display_dp_mst_port *port = &mst->root.ports[i];

		if (port->input || (!port->plugged && !port->legacy_plugged))
			continue;
		request[0] = DISPLAY_DP_MST_ENUM_PATH_RESOURCES;
		request[1] = port->number << 4;
		error = mst_transaction(mst, &mst->root.route, request, 2, true,
					&reply);
		if (error)
			break;
		if (reply.length != 6 || reply.data[1] >> 4 != port->number) {
			error = EPROTO;
			break;
		}
		port->full_pbn = reply.data[2] << 8 | reply.data[3];
		port->available_pbn = reply.data[4] << 8 | reply.data[5];
	}
	if (!error) {
		mst->dirty = false;
		mst->discovered = true;
	}
out:
	mutex_unlock(&mst->lock);
	return error;
}

int display_dp_mst_read_edid(struct display_dp_mst *mst, uint8_t port,
			     unsigned int block, uint8_t data[128])
{
	struct display_dp_mst_message reply;
	uint8_t request[13] = { DISPLAY_DP_MST_REMOTE_I2C_READ };
	size_t length = 2;
	int error;

	if (!mst || !data || port > 15 || block > 255)
		return EINVAL;
	request[1] = port << 4 | (block >= 2 ? 2 : 1);
	if (block >= 2) {
		request[length++] = 0x30;
		request[length++] = 1;
		request[length++] = block / 2;
		request[length++] = 0x10;
	}
	request[length++] = 0x50;
	request[length++] = 1;
	request[length++] = (block & 1) * 128;
	request[length++] = 0x10;
	request[length++] = 0x50;
	request[length++] = 128;
	mutex_lock_uninterruptible(&mst->lock);
	error = mst->enabled ? mst_transaction(mst, &mst->root.route,
			request, length, false, &reply) : ENODEV;
	if (!error) {
		if (reply.length != 131 || (reply.data[1] & 0xf) != port ||
		    reply.data[2] != 128)
			error = EPROTO;
		else
			memcpy(data, reply.data + 3, 128);
	}
	mutex_unlock(&mst->lock);
	return error;
}

int display_dp_mst_port_power(struct display_dp_mst *mst, uint8_t port,
			      bool enabled)
{
	struct display_dp_mst_message reply;
	uint8_t request[] = {
		DISPLAY_DP_MST_POWER_UP_PHY + !enabled, port << 4,
	};
	int error;

	if (!mst || port > 15)
		return EINVAL;
	mutex_lock_uninterruptible(&mst->lock);
	error = mst->enabled ? mst_transaction(mst, &mst->root.route,
			request, sizeof(request), true, &reply) : ENODEV;
	if (!error && (reply.length != 2 || reply.data[1] >> 4 != port))
		error = EPROTO;
	mutex_unlock(&mst->lock);
	return error;
}

static int mst_allocate_remote(struct display_dp_mst *mst,
			       struct display_dp_mst_payload *payload,
			       uint16_t pbn)
{
	struct display_dp_mst_message reply;
	uint8_t request[13] = {
		DISPLAY_DP_MST_ALLOCATE_PAYLOAD, payload->port << 4,
		payload->vcpi, pbn >> 8, pbn & 0xff, 0,
	};
	unsigned int streams = 0, i;
	size_t length;
	int error;

	for (i = 0; i < mst->root.port_count; i++)
		if (mst->root.ports[i].number == payload->port)
			streams = mst->root.ports[i].streams;
	request[1] |= streams;
	for (i = 0; i < streams; i++)
		request[5 + i / 2] |= i << (i & 1 ? 0 : 4);
	length = 5 + (streams + 1) / 2;
	error = mst_transaction(mst, &mst->root.route, request, length,
				true, &reply);
	if (!error && (reply.length != 5 ||
		       reply.data[1] >> 4 != payload->port ||
		       reply.data[2] != payload->vcpi ||
		       (uint16_t)(reply.data[3] << 8 | reply.data[4]) != pbn))
		error = EPROTO;
	return error;
}

int display_dp_mst_payload_prepare(struct display_dp_mst *mst,
				   struct display_dp_mst_payload *payload)
{
	uint64_t slots = 0;
	unsigned int i, vcpi, start;
	int error = ENODEV;

	if (!mst || !payload || payload->vcpi > 63 || payload->start_slot > 63 ||
	    !payload->slots || payload->slots > 63 || !payload->pbn ||
	    (payload->start_slot && payload->start_slot + payload->slots > 64) ||
	    payload->local || payload->remote || payload->retiring || payload->sink_removed)
		return EINVAL;
	mutex_lock_uninterruptible(&mst->lock);
	if (!mst->enabled || !mst->discovered)
		goto out;
	for (i = 0; i < mst->root.port_count; i++) {
		struct display_dp_mst_port *port = &mst->root.ports[i];

		if (port->number != payload->port || port->input)
			continue;
		if ((!port->plugged && !port->legacy_plugged) ||
		    port->peer_type == 2)
			break;
		if (payload->pbn > port->available_pbn) {
			error = ENOSPC;
			break;
		}
		vcpi = payload->vcpi;
		if (!vcpi)
			for (vcpi = 1; vcpi < 64; vcpi++)
				if (!(mst->vcpi_used & (UINT64_C(1) << vcpi)))
					break;
		if (vcpi == 64) {
			error = ENOSPC;
			break;
		}
		if (mst->vcpi_used & (UINT64_C(1) << vcpi)) {
			error = EBUSY;
			break;
		}
		start = payload->start_slot;
		if (!start) {
			for (start = 1; start + payload->slots <= 64; start++) {
				slots = ((UINT64_C(1) << payload->slots) - 1) << start;
				if (!(mst->slots_used & slots))
					break;
			}
			if (start + payload->slots > 64) {
				error = ENOSPC;
				break;
			}
		} else {
			slots = ((UINT64_C(1) << payload->slots) - 1) << start;
		}
		if (mst->slots_used & slots) {
			error = EBUSY;
			break;
		}
		payload->vcpi = vcpi;
		payload->start_slot = start;
		payload->generation = mst->generation;
		payload->sink_removed = false;
		mst->slots_used |= slots;
		mst->vcpi_used |= UINT64_C(1) << payload->vcpi;
		payload->local = true;
		error = mst_table(mst, payload->vcpi, payload->start_slot,
				   payload->slots);
		break;
	}
out:
	mutex_unlock(&mst->lock);
	return error;
}

static int mst_wait_act(struct display_dp_mst *mst)
{
	uint64_t started;
	uint8_t status;
	int error;

	if (!mst->enabled)
		return ENODEV;
	started = timer_read_milliseconds();
	do {
		error = mst_read(mst, MST_PAYLOAD_STATUS, &status, 1);
		if (error)
			return error;
		if (status & MST_ACT_HANDLED)
			return 0;
		usleep(200);
	} while (timer_read_milliseconds() - started < 3000);
	return ETIMEDOUT;
}

int display_dp_mst_wait_act(struct display_dp_mst *mst)
{
	int error;

	if (!mst)
		return EINVAL;
	mutex_lock_uninterruptible(&mst->lock);
	error = mst_wait_act(mst);
	mutex_unlock(&mst->lock);
	return error;
}

int display_dp_mst_payload_complete(struct display_dp_mst *mst,
				    struct display_dp_mst_payload *payload)
{
	int error;

	if (!mst || !payload)
		return EINVAL;
	mutex_lock_uninterruptible(&mst->lock);
	if (payload->generation != mst->generation) {
		error = ESTALE;
		goto out;
	}
	if (!payload->local || payload->remote || payload->retiring) {
		error = payload->retiring ? EBUSY : EINVAL;
		goto out;
	}
	error = mst_wait_act(mst);
	if (!error) {
		/* Preserve ownership when a timed out reply is ambiguous. */
		payload->remote = true;
		error = mst_allocate_remote(mst, payload, payload->pbn);
	}
out:
	mutex_unlock(&mst->lock);
	return error;
}

int display_dp_mst_payload_release_begin(struct display_dp_mst *mst,
					struct display_dp_mst_payload *payload)
{
	int error = 0;

	if (!mst || !payload)
		return EINVAL;
	mutex_lock_uninterruptible(&mst->lock);
	if (!payload->local && !payload->remote && !payload->retiring)
		goto out;
	if (payload->generation != mst->generation) {
		error = ESTALE;
		goto out;
	}
	payload->retiring = true;
	if (mst->enabled && payload->remote) {
		error = mst_allocate_remote(mst, payload, 0);
		if (error)
			goto out;
	}
	payload->remote = false;
	if (payload->local && !payload->sink_removed) {
		if (mst->enabled) {
			error = mst_table(mst, payload->vcpi, payload->start_slot, 0);
			if (error)
				goto out;
		}
		payload->sink_removed = true;
	}
	if (!payload->local)
		payload->sink_removed = true;
out:
	mutex_unlock(&mst->lock);
	return error;
}

int display_dp_mst_payload_release_complete(struct display_dp_mst *mst,
					   struct display_dp_mst_payload *payload,
					   int source_error)
{
	uint64_t slots;
	int error = source_error;

	if (!mst || !payload)
		return EINVAL;
	mutex_lock_uninterruptible(&mst->lock);
	if (!payload->local && !payload->remote && !payload->retiring)
		goto out;
	if (payload->generation != mst->generation) {
		error = ESTALE;
		goto out;
	}
	if (source_error)
		goto out;
	if (!payload->retiring || !payload->sink_removed || payload->remote) {
		error = EBUSY;
		goto out;
	}
	if (payload->local) {
		slots = ((UINT64_C(1) << payload->slots) - 1) << payload->start_slot;
		mst->slots_used &= ~slots;
		mst->vcpi_used &= ~(UINT64_C(1) << payload->vcpi);
		payload->local = false;
	}
	payload->retiring = false;
	payload->sink_removed = false;
out:
	mutex_unlock(&mst->lock);
	return error;
}

int display_dp_mst_payload_release(struct display_dp_mst *mst,
				   struct display_dp_mst_payload *payload)
{
	int error = display_dp_mst_payload_release_begin(mst, payload);

	return error ? error : display_dp_mst_payload_release_complete(mst, payload, 0);
}
