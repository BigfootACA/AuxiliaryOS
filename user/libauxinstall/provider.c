// SPDX-License-Identifier: LGPL-3.0-or-later
#include <auxinstall/provider.h>
#include <stdbool.h>
#include <string.h>

static uint64_t load_le(const uint8_t *data, size_t size)
{
	uint64_t value = 0;

	while (size)
		value = (value << 8) | data[--size];
	return value;
}

static void store_le(uint8_t *data, size_t size, uint64_t value)
{
	while (size--) {
		*data++ = (uint8_t)value;
		value >>= 8;
	}
}

static bool valid_limit(uint32_t limit)
{
	return limit >= AUX_PROVIDER_HELLO_PAYLOAD_SIZE && limit <= AUX_PROVIDER_MAX_FRAME;
}

int aux_provider_frame_validate(const struct aux_provider_frame_header *header, uint32_t max_frame)
{
	uint32_t size;
	uint16_t flags;
	bool has_id = true;

	if (!header || !valid_limit(max_frame))
		return AUX_PROVIDER_E_ARGUMENT;
	if (memcmp(header->magic, AUX_PROVIDER_MAGIC, sizeof(header->magic)))
		return AUX_PROVIDER_E_FRAME;
	size = header->payload_length;
	flags = header->flags;
	if (size > max_frame)
		return AUX_PROVIDER_E_LIMIT;
	switch (header->type) {
	case AUX_PROVIDER_HELLO:
	case AUX_PROVIDER_HELLO_REPLY:
		has_id = false;
		if (size != AUX_PROVIDER_HELLO_PAYLOAD_SIZE ||
		    flags != (header->type == AUX_PROVIDER_HELLO_REPLY ? AUX_PROVIDER_FLAG_REPLY : 0))
			return AUX_PROVIDER_E_PROTOCOL;
		break;
	case AUX_PROVIDER_FILES:
		has_id = false;
		if (!size || flags)
			return AUX_PROVIDER_E_PROTOCOL;
		break;
	case AUX_PROVIDER_OPEN:
		if (size <= 4 || flags)
			return AUX_PROVIDER_E_PROTOCOL;
		break;
	case AUX_PROVIDER_READ:
		if (size != 20 || flags)
			return AUX_PROVIDER_E_PROTOCOL;
		break;
	case AUX_PROVIDER_STAT:
	case AUX_PROVIDER_CLOSE:
		if (size != 8 || flags)
			return AUX_PROVIDER_E_PROTOCOL;
		break;
	case AUX_PROVIDER_OPEN_REPLY:
		if (size != 20 || flags != AUX_PROVIDER_FLAG_REPLY)
			return AUX_PROVIDER_E_PROTOCOL;
		break;
	case AUX_PROVIDER_READ_REPLY:
		if (flags == (AUX_PROVIDER_FLAG_REPLY | AUX_PROVIDER_FLAG_MORE) && size)
			break;
		if (flags != AUX_PROVIDER_FLAG_REPLY)
			return AUX_PROVIDER_E_PROTOCOL;
		break;
	case AUX_PROVIDER_STAT_REPLY:
		if (size != 16 || flags != AUX_PROVIDER_FLAG_REPLY)
			return AUX_PROVIDER_E_PROTOCOL;
		break;
	case AUX_PROVIDER_CLOSE_REPLY:
		if (size || flags != AUX_PROVIDER_FLAG_REPLY)
			return AUX_PROVIDER_E_PROTOCOL;
		break;
	case AUX_PROVIDER_ERROR:
		if (size < 4 || flags != AUX_PROVIDER_FLAG_REPLY)
			return AUX_PROVIDER_E_PROTOCOL;
		return AUX_PROVIDER_OK;
	default:
		return AUX_PROVIDER_E_PROTOCOL;
	}
	return has_id == !!header->request_id ? AUX_PROVIDER_OK : AUX_PROVIDER_E_PROTOCOL;
}

void aux_provider_header_encode(const struct aux_provider_frame_header *header,
	uint8_t bytes[AUX_PROVIDER_HEADER_SIZE])
{
	memcpy(bytes, header->magic, 4);
	store_le(bytes + 4, 2, header->type);
	store_le(bytes + 6, 2, header->flags);
	store_le(bytes + 8, 4, header->request_id);
	store_le(bytes + 12, 4, header->payload_length);
}

int aux_provider_header_decode(struct aux_provider_frame_header *header,
	const uint8_t bytes[AUX_PROVIDER_HEADER_SIZE], uint32_t max_frame)
{
	if (!header || !bytes)
		return AUX_PROVIDER_E_ARGUMENT;
	memcpy(header->magic, bytes, 4);
	header->type = load_le(bytes + 4, 2);
	header->flags = load_le(bytes + 6, 2);
	header->request_id = load_le(bytes + 8, 4);
	header->payload_length = load_le(bytes + 12, 4);
	return aux_provider_frame_validate(header, max_frame);
}

static uint64_t deadline(const struct aux_provider_transport *transport)
{
	uint64_t now = transport->clock(transport->context);
	uint64_t timeout = transport->timeout_ms ? transport->timeout_ms : AUX_PROVIDER_DEFAULT_TIMEOUT_MS;

	return UINT64_MAX - now < timeout ? UINT64_MAX : now + timeout;
}

static uint32_t limit(const struct aux_provider_transport *transport)
{
	return transport->max_frame ? transport->max_frame : AUX_PROVIDER_DEFAULT_MAX_FRAME;
}

static int transfer(struct aux_provider_transport *transport, void *in, const void *out,
	size_t size, uint64_t end)
{
	for (size_t offset = 0; offset < size;) {
		size_t count = 0;
		int error;

		if (transport->clock(transport->context) >= end)
			return AUX_PROVIDER_E_IO;
		if (in)
			error = transport->read(transport->context, (uint8_t *)in + offset,
						size - offset, end, &count);
		else
			error = transport->write(transport->context, (const uint8_t *)out + offset,
						 size - offset, end, &count);
		if (error || !count || count > size - offset)
			return AUX_PROVIDER_E_IO;
		offset += count;
	}
	return AUX_PROVIDER_OK;
}

static int read_frame(struct aux_provider_transport *transport, uint64_t end,
	struct aux_provider_frame_header *header, void *payload, size_t capacity)
{
	uint8_t bytes[AUX_PROVIDER_HEADER_SIZE];
	int error;

	error = transfer(transport, bytes, NULL, sizeof(bytes), end);
	if (!error)
		error = aux_provider_header_decode(header, bytes, limit(transport));
	if (!error && header->payload_length > capacity)
		error = AUX_PROVIDER_E_LIMIT;
	if (!error)
		error = transfer(transport, payload, NULL, header->payload_length, end);
	if (!error && transport->clock(transport->context) >= end)
		error = AUX_PROVIDER_E_IO;
	if (error)
		transport->failed = 1;
	return error;
}

int aux_provider_read_frame(struct aux_provider_transport *transport,
	struct aux_provider_frame_header *header, void *payload, size_t capacity)
{
	if (!transport || !header || !transport->read || !transport->clock ||
	    (!payload && capacity) || !valid_limit(limit(transport)))
		return AUX_PROVIDER_E_ARGUMENT;
	if (transport->failed)
		return AUX_PROVIDER_E_IO;
	return read_frame(transport, deadline(transport), header, payload, capacity);
}

int aux_provider_write_frame(struct aux_provider_transport *transport,
	const struct aux_provider_frame_header *header, const void *payload)
{
	uint8_t bytes[AUX_PROVIDER_HEADER_SIZE];
	uint64_t end;
	int error;

	if (!transport || !header || !transport->write || !transport->clock ||
	    (!payload && header->payload_length))
		return AUX_PROVIDER_E_ARGUMENT;
	if (transport->failed)
		return AUX_PROVIDER_E_IO;
	error = aux_provider_frame_validate(header, limit(transport));
	if (error)
		return error;
	end = deadline(transport);
	aux_provider_header_encode(header, bytes);
	error = transfer(transport, NULL, bytes, sizeof(bytes), end);
	if (!error)
		error = transfer(transport, NULL, payload, header->payload_length, end);
	if (error)
		transport->failed = 1;
	return error;
}

static bool valid_hello(const struct aux_provider_hello *hello)
{
	return hello->version && !hello->reserved && valid_limit(hello->max_frame);
}

int aux_provider_hello_encode(const struct aux_provider_hello *hello, void *payload, size_t capacity)
{
	uint8_t *data = payload;

	if (!hello || !payload || !valid_hello(hello))
		return AUX_PROVIDER_E_ARGUMENT;
	if (capacity < AUX_PROVIDER_HELLO_PAYLOAD_SIZE)
		return AUX_PROVIDER_E_LIMIT;
	store_le(data, 2, hello->version);
	store_le(data + 2, 2, 0);
	store_le(data + 4, 4, hello->max_frame);
	store_le(data + 8, 8, hello->features);
	return AUX_PROVIDER_OK;
}

int aux_provider_hello_decode(struct aux_provider_hello *hello, const void *payload, size_t length)
{
	const uint8_t *data = payload;

	if (!hello || !payload)
		return AUX_PROVIDER_E_ARGUMENT;
	if (length != AUX_PROVIDER_HELLO_PAYLOAD_SIZE)
		return AUX_PROVIDER_E_FRAME;
	hello->version = load_le(data, 2);
	hello->reserved = load_le(data + 2, 2);
	hello->max_frame = load_le(data + 4, 4);
	hello->features = load_le(data + 8, 8);
	return valid_hello(hello) ? AUX_PROVIDER_OK : AUX_PROVIDER_E_PROTOCOL;
}

int aux_provider_hello_negotiate(const struct aux_provider_hello *local,
	const struct aux_provider_hello *peer, struct aux_provider_hello *result)
{
	struct aux_provider_hello common;

	if (!local || !peer || !result)
		return AUX_PROVIDER_E_ARGUMENT;
	if (!valid_hello(local) || !valid_hello(peer))
		return AUX_PROVIDER_E_PROTOCOL;
	common.version = local->version < peer->version ? local->version : peer->version;
	if (common.version != AUX_PROVIDER_PROTOCOL_VERSION)
		return AUX_PROVIDER_E_VERSION;
	common.reserved = 0;
	common.max_frame = local->max_frame < peer->max_frame ? local->max_frame : peer->max_frame;
	common.features = local->features & peer->features;
	*result = common;
	return AUX_PROVIDER_OK;
}

void aux_provider_requests_cancel(struct aux_provider_requests *requests,
	struct aux_provider_transport *transport)
{
	memset(requests->pending, 0, sizeof(requests->pending));
	transport->failed = 1;
}

static int request_fail(struct aux_provider_requests *requests,
	struct aux_provider_transport *transport, int error)
{
	aux_provider_requests_cancel(requests, transport);
	return error;
}

static uint16_t reply_type(uint16_t request)
{
	switch (request) {
	case AUX_PROVIDER_OPEN: return AUX_PROVIDER_OPEN_REPLY;
	case AUX_PROVIDER_READ: return AUX_PROVIDER_READ_REPLY;
	case AUX_PROVIDER_STAT: return AUX_PROVIDER_STAT_REPLY;
	case AUX_PROVIDER_CLOSE: return AUX_PROVIDER_CLOSE_REPLY;
	default: return 0;
	}
}

int aux_provider_request_begin(struct aux_provider_requests *requests,
	struct aux_provider_transport *transport, uint16_t type, uint32_t read_bytes,
	uint32_t *id)
{
	struct aux_provider_pending *slot = NULL;
	uint16_t reply = reply_type(type);
	uint64_t now;

	if (!requests || !transport || !transport->clock || !id || !reply ||
	    !valid_limit(limit(transport)) || (read_bytes && type != AUX_PROVIDER_READ))
		return AUX_PROVIDER_E_ARGUMENT;
	if (transport->failed)
		return AUX_PROVIDER_E_IO;
	if (read_bytes > (uint64_t)limit(transport) * AUX_PROVIDER_MAX_FRAGMENTS)
		return AUX_PROVIDER_E_LIMIT;
	now = transport->clock(transport->context);
	for (size_t i = 0; i < AUX_PROVIDER_MAX_IN_FLIGHT; i++) {
		struct aux_provider_pending *pending = &requests->pending[i];

		if (!pending->id)
			slot = pending;
		else if (now >= pending->deadline_ms)
			return request_fail(requests, transport, AUX_PROVIDER_E_IO);
	}
	if (!slot)
		return AUX_PROVIDER_E_BUSY;
	if (requests->last_id == UINT32_MAX)
		return AUX_PROVIDER_E_LIMIT;
	*slot = (struct aux_provider_pending){
		.deadline_ms = deadline(transport),
		.id = ++requests->last_id,
		.bytes_left = read_bytes,
		.reply_type = reply,
	};
	*id = slot->id;
	return AUX_PROVIDER_OK;
}

int aux_provider_read_reply(struct aux_provider_requests *requests,
	struct aux_provider_transport *transport, struct aux_provider_frame_header *header,
	void *payload, size_t capacity, int *complete)
{
	struct aux_provider_pending *slot = NULL;
	uint64_t end = UINT64_MAX;
	bool pending = false;
	int error;

	if (!requests || !transport || !transport->read || !transport->clock || !header ||
	    !complete || (!payload && capacity) || !valid_limit(limit(transport)))
		return AUX_PROVIDER_E_ARGUMENT;
	*complete = 0;
	if (transport->failed)
		return AUX_PROVIDER_E_IO;
	for (size_t i = 0; i < AUX_PROVIDER_MAX_IN_FLIGHT; i++) {
		if (!requests->pending[i].id)
			continue;
		pending = true;
		if (requests->pending[i].deadline_ms < end)
			end = requests->pending[i].deadline_ms;
	}
	if (!pending)
		return AUX_PROVIDER_E_ARGUMENT;
	error = read_frame(transport, end, header, payload, capacity);
	if (error)
		return request_fail(requests, transport, error);
	for (size_t i = 0; header->request_id && i < AUX_PROVIDER_MAX_IN_FLIGHT; i++)
		if (requests->pending[i].id == header->request_id) {
			slot = &requests->pending[i];
			break;
		}
	if (!slot || (header->type != AUX_PROVIDER_ERROR && header->type != slot->reply_type))
		return request_fail(requests, transport, AUX_PROVIDER_E_PROTOCOL);
	if (header->type == AUX_PROVIDER_READ_REPLY) {
		uint32_t count = header->payload_length;

		if (header->flags & AUX_PROVIDER_FLAG_MORE) {
			if (count >= slot->bytes_left || ++slot->fragments >= AUX_PROVIDER_MAX_FRAGMENTS)
				return request_fail(requests, transport, AUX_PROVIDER_E_PROTOCOL);
			slot->bytes_left -= count;
			slot->read_started = 1;
			return AUX_PROVIDER_OK;
		}
		if (count != slot->bytes_left && !(count == 0 && !slot->read_started))
			return request_fail(requests, transport, AUX_PROVIDER_E_PROTOCOL);
	}
	*slot = (struct aux_provider_pending){0};
	*complete = 1;
	return AUX_PROVIDER_OK;
}
