// SPDX-License-Identifier: BSD-3-Clause-Clear

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/net/wireless/ath/common/firmware.h"
#include "../../drivers/net/wireless/ath/common/memory.h"

#define CHECK(expr) do { \
	if (!(expr)) { \
		log_error("ath-common line %u: %s", __LINE__, #expr); \
		r = EIO; \
		goto out; \
	} \
} while (0)

static const uint8_t board_entries[] = {
	0, 0, 0, 0, 24, 0, 0, 0,
	0, 0, 0, 0, 4, 0, 0, 0, 't', 'e', 's', 't',
	1, 0, 0, 0, 3, 0, 0, 0, 0x11, 0x22, 0x33, 0,
	1, 0, 0, 0, 24, 0, 0, 0,
	0, 0, 0, 0, 4, 0, 0, 0, 't', 'e', 's', 't',
	1, 0, 0, 0, 3, 0, 0, 0, 0xaa, 0xbb, 0xcc, 0,
	0, 0, 0, 0, 24, 0, 0, 0,
	0, 0, 0, 0, 4, 0, 0, 0, 't', 'e', 's', 't',
	1, 0, 0, 0, 3, 0, 0, 0, 0xdd, 0xee, 0xff, 0,
};

static int board_expect(const void *image, size_t size, const char *magic,
			unsigned int type, const char *name, int expected,
			const uint8_t *selected, size_t selected_size)
{
	const uint8_t *data = image;
	size_t length = SIZE_MAX;
	int ret = ath_board_parse(image, size, magic, name, type, &data, &length);

	if (ret != expected)
		return EIO;
	if (ret)
		return data || length ? EIO : 0;
	return data == selected && length == selected_size ? 0 : EIO;
}

static int board_selection_test(void)
{
	static const char * const magic[] = {
		"QCA-ATH10K-BOARD", "QCA-ATH11K-BOARD", "QCA-ATH12K-BOARD",
	};
	uint8_t storage[1 + 20 + sizeof(board_entries) + 12] = { 0 };
	uint8_t *image = storage + 1;
	size_t size = 20 + sizeof(board_entries);
	int r = 0;

	memcpy(image + 20, board_entries, sizeof(board_entries));
	for (unsigned int i = 0; i < ARRAY_SIZE(magic); i++) {
		memcpy(image, magic[i], strlen(magic[i]) + 1);
		CHECK(!board_expect(image, size, magic[i], 0, "test", 0,
				    image + 48, 3));
		CHECK(!board_expect(image, size, magic[i], 1, "test", 0,
				    image + 80, 3));
		CHECK(!board_expect(image, size, magic[i], 0, "tes", ENOENT,
				    NULL, 0));
		CHECK(!board_expect(image, size, magic[i], 0, "testx", ENOENT,
				    NULL, 0));
		CHECK(!board_expect(image, size, magic[i], 2, "test", EINVAL,
				    NULL, 0));
		CHECK(!board_expect(image, size, magic[i], 0, NULL, EINVAL,
				    NULL, 0));
		CHECK(!board_expect(NULL, size, magic[i], 0, "test", EINVAL,
				    NULL, 0));
	}
	CHECK(!board_expect(image, size, magic[0], 0, "test", EBADMSG, NULL, 0));
	CHECK(!board_expect(image, size, NULL, 0, "test", EINVAL, NULL, 0));
	/* Unknown outer IEs remain opaque; trailing framing is still checked. */
	image[size] = 99;
	image[size + 4] = 4;
	memset(image + size + 8, 0xff, 4);
	CHECK(!board_expect(image, size + 12, magic[2], 0, "test", 0,
			    image + 48, 3));
	CHECK(!board_expect(image, size + 4, magic[2], 0, "test", EBADMSG,
			    NULL, 0));
	CHECK(!board_expect(image, size - 1, magic[2], 0, "test", EBADMSG,
			    NULL, 0));
	memset(image + 20 + 4, 0xff, 4);
	CHECK(!board_expect(image, size, magic[2], 0, "test", EBADMSG, NULL, 0));
out:
	return r;
}

static int board_scope_test(void)
{
	static const uint8_t split[] = {
		0, 0, 0, 0, 12, 0, 0, 0,
		0, 0, 0, 0, 4, 0, 0, 0, 't', 'e', 's', 't',
		0, 0, 0, 0, 12, 0, 0, 0,
		1, 0, 0, 0, 3, 0, 0, 0, 1, 2, 3, 0,
	};
	static const uint8_t renamed[] = {
		0, 0, 0, 0, 36, 0, 0, 0,
		0, 0, 0, 0, 4, 0, 0, 0, 't', 'e', 's', 't',
		0, 0, 0, 0, 4, 0, 0, 0, 'n', 'o', 'p', 'e',
		1, 0, 0, 0, 3, 0, 0, 0, 1, 2, 3, 0,
	};
	static const char magic[] = "QCA-ATH12K-BOARD";
	uint8_t image[128] = { 0 };
	int r = 0;

	memcpy(image, magic, sizeof(magic));
	memcpy(image + 20, split, sizeof(split));
	CHECK(!board_expect(image, 20 + sizeof(split), magic, 0, "test",
			    ENOENT, NULL, 0));
	memcpy(image + 20, renamed, sizeof(renamed));
	CHECK(!board_expect(image, 20 + sizeof(renamed), magic, 0, "test",
			    ENOENT, NULL, 0));
	/* An unknown inner IE does not replace the last name. */
	image[40] = 99;
	CHECK(!board_expect(image, 20 + sizeof(renamed), magic, 0, "test",
			    0, image + 60, 3));
	memcpy(image + 20, board_entries, 32);
	memcpy(image + 52, board_entries, 28);
	image[56] = 20;
	image[76] = 0;
	CHECK(!board_expect(image, 80, magic, 0, "test", EBADMSG, NULL, 0));
out:
	return r;
}

static void put_u32(uint8_t *p, uint32_t value)
{
	for (unsigned int i = 0; i < 4; i++)
		p[i] = value >> (8 * i);
}

static void put_u16(uint8_t *p, uint16_t value)
{
	p[0] = value;
	p[1] = value >> 8;
}

static int board_size_test(void)
{
	static const char magic[] = "QCA-ATH11K-BOARD";
	const size_t limit = 256U * 1024;
	uint8_t *image = calloc(1, 48 + limit + 4);
	int r = 0;

	if (!image)
		return ENOMEM;
	memcpy(image, magic, sizeof(magic));
	memcpy(image + 20, board_entries, 28);
	put_u32(image + 24, 20 + limit);
	put_u32(image + 44, limit);
	CHECK(!board_expect(image, 48 + limit, magic, 0, "test", 0,
			    image + 48, limit));
	put_u32(image + 24, 20 + limit + 4);
	put_u32(image + 44, limit + 1);
	CHECK(!board_expect(image, 48 + limit + 4, magic, 0, "test", EBADMSG,
			    NULL, 0));
	put_u32(image + 24, 20);
	put_u32(image + 44, 0);
	CHECK(!board_expect(image, 48, magic, 0, "test", EBADMSG, NULL, 0));
	/* The maximum 32-bit declared IE length cannot wrap padding arithmetic. */
	put_u32(image + 24, UINT32_MAX);
	put_u32(image + 44, UINT32_MAX);
	CHECK(!board_expect(image, 48 + limit + 4, magic, 0, "test", EBADMSG,
			    NULL, 0));
out:
	free(image);
	return r;
}

static int memory_limits_test(void)
{
	static const uint32_t supported[] = { 1, 2, 3, 4, 9, ATH_WLFW_MEM_LPASS_SHARED };
	static const uint32_t unsupported[] = { 0, 5, 8, UINT32_MAX };
	struct ath_wlfw_mem_request *req = calloc(1, sizeof(*req));
	const size_t budget = 64U * 1024 * 1024;
	int r = 0;

	if (!req)
		return ENOMEM;
	CHECK(ath_wlfw_mem_validate(NULL, SIZE_MAX) == EBADMSG);
	CHECK(ath_wlfw_mem_validate(req, SIZE_MAX) == EBADMSG);
	req->n_seg = 1;
	req->seg[0] = (struct ath_wlfw_mem_seg){ .type = 1 };
	CHECK(ath_wlfw_mem_validate(req, SIZE_MAX) == E2BIG);
	req->seg[0].size = 4096;
	CHECK(ath_wlfw_mem_validate(req, 0) == E2BIG);
	for (unsigned int i = 0; i < ARRAY_SIZE(supported); i++) {
		req->seg[0].type = supported[i];
		CHECK(!ath_wlfw_mem_validate(req, 4096));
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(unsupported); i++) {
		req->seg[0].type = unsupported[i];
		CHECK(ath_wlfw_mem_validate(req, 4096) == ENOTSUP);
	}
	req->seg[0] = (struct ath_wlfw_mem_seg){ .size = budget, .type = 1 };
	CHECK(!ath_wlfw_mem_validate(req, SIZE_MAX));
	CHECK(ath_wlfw_mem_validate(req, budget - 1) == E2BIG);
	req->seg[0].size++;
	CHECK(ath_wlfw_mem_validate(req, SIZE_MAX) == E2BIG);
	req->n_seg = 2;
	req->seg[0].size = budget - 1;
	req->seg[1] = (struct ath_wlfw_mem_seg){ .size = 1, .type = 1 };
	CHECK(!ath_wlfw_mem_validate(req, budget));
	req->seg[1].size++;
	CHECK(ath_wlfw_mem_validate(req, budget) == E2BIG);
	req->seg[0].size = budget - 4096;
	req->seg[1] = (struct ath_wlfw_mem_seg){ .size = 4096, .type = 1 };
	CHECK(!ath_wlfw_mem_validate(req, budget));
	CHECK(ath_wlfw_mem_validate(req, budget - 4097) == E2BIG);
	req->seg[1].size++;
	CHECK(ath_wlfw_mem_validate(req, budget) == E2BIG);
	req->n_seg = ATH_WLFW_MAX_MEM;
	for (unsigned int i = 0; i < req->n_seg; i++)
		req->seg[i] = (struct ath_wlfw_mem_seg){ .size = 1, .type = 1 };
	CHECK(!ath_wlfw_mem_validate(req, 1));
	req->n_seg++;
	CHECK(ath_wlfw_mem_validate(req, SIZE_MAX) == EBADMSG);
	req->n_seg = 1;
	req->seg[0] = (struct ath_wlfw_mem_seg){
		.size = 4096, .type = 1, .n_cfg = 2,
		.cfg = { { .size = 4096 }, { .offset = 4096 } },
	};
	CHECK(!ath_wlfw_mem_validate(req, 4096));
	req->seg[0].cfg[1].size = 1;
	CHECK(ath_wlfw_mem_validate(req, 4096) == EBADMSG);
	req->seg[0].cfg[1].size = 0;
	req->seg[0].cfg[1].offset = UINT64_MAX;
	CHECK(ath_wlfw_mem_validate(req, 4096) == EBADMSG);
	req->seg[0].cfg[1].offset = 1ULL << 32;
	CHECK(ath_wlfw_mem_validate(req, 4096) == EBADMSG);
	req->seg[0].cfg[1].offset = 0;
	req->seg[0].cfg[1].secure = 0xff;
	CHECK(ath_wlfw_mem_validate(req, 4096) == ENOTSUP);
	req->seg[0].cfg[1].secure = 0;
	req->seg[0].n_cfg = 3;
	CHECK(ath_wlfw_mem_validate(req, 4096) == EBADMSG);
out:
	free(req);
	return r;
}

struct memory_fault_state{
	unsigned allocs,frees,cleanups,sends;
	unsigned fail_alloc,fail_send;
};

static void *memory_fault_alloc(device *dev, size_t size, dma_addr_t *paddr)
{
	struct memory_fault_state *state = dev->data;
	void *buffer;

	state->allocs++;
	if (state->fail_alloc && state->allocs == state->fail_alloc)
		return NULL;
	buffer = calloc(1, size);
	if (!buffer)
		return NULL;
	*paddr = state->allocs;
	return buffer;
}

static int memory_fault_free(device *dev, size_t size, void *vaddr,
			     dma_addr_t paddr)
{
	struct memory_fault_state *state = dev->data;

	(void)dev, (void)size, (void)paddr;
	free(vaddr);
	state->frees++;
	return 0;
}

static int memory_fault_cleanup(device *dev)
{
	struct memory_fault_state *state = dev->data;

	state->cleanups++;
	return 0;
}

static int memory_fault_send(qmi_handle *handle, qmi_txn *txn, unsigned id,
			     size_t len, const qmi_elem_info *ei,
			     const void *req, const qmi_elem_info *resp_ei,
			     void *resp)
{
	struct memory_fault_state *state = (struct memory_fault_state *)handle;

	(void)txn, (void)id, (void)len, (void)ei, (void)req;
	(void)resp_ei;
	(void)resp;
	state->sends++;
	return state->fail_send ? EIO : 0;
}

static int memory_rollback_test(void)
{
	struct ath_wlfw_mem_request req = { .n_seg = 2 };
	struct ath_wlfw_mem_chunk mem[2] = { 0 };
	struct memory_fault_state state = { 0 };
	qmi_response_type_v01 resp = { 0 };
	struct ath_wlfw_mem_ops ops = {
		.alloc = memory_fault_alloc, .free = memory_fault_free,
		.cleanup = memory_fault_cleanup, .send = memory_fault_send
	};
	device dev = { .data = &state };
	int r = 0;

	req.seg[0] = (struct ath_wlfw_mem_seg){ .size = 4096, .type = 1 };
	req.seg[1] = (struct ath_wlfw_mem_seg){ .size = 8192, .type = 4 };
	state.fail_alloc = 2;
	CHECK(ath_wlfw_mem_respond_ops(&dev, (qmi_handle *)&state, NULL, &resp,
				      &req, mem, &ops) == ENOMEM);
	CHECK(state.allocs == 2 && state.frees == 1 &&
	      state.cleanups == 1 && state.sends == 0);
	CHECK(!mem[0].vaddr && !mem[1].vaddr);
	state = (struct memory_fault_state){ .fail_send = 1 };
	CHECK(ath_wlfw_mem_respond_ops(&dev, (qmi_handle *)&state, NULL, &resp,
				      &req, mem, &ops) == EIO);
	CHECK(state.allocs == 2 && !state.frees && !state.cleanups &&
	      state.sends == 1);
	CHECK(mem[0].vaddr && mem[1].vaddr);
	CHECK(ath_wlfw_mem_free(&dev, mem, 2, false) == EBUSY);
	CHECK(!state.frees && !state.cleanups);
	for (unsigned int i = 0; i < ARRAY_SIZE(mem); i++)
		CHECK(!ops.free(&dev, mem[i].size, mem[i].vaddr, mem[i].paddr));
	CHECK(!ops.cleanup(&dev));
	CHECK(state.frees == 2 && state.cleanups == 1);
	memset(mem, 0, sizeof(mem));
	state = (struct memory_fault_state){ 0 };
	CHECK(!ath_wlfw_mem_respond_ops(&dev, (qmi_handle *)&state, NULL, &resp, &req, mem,
				       &ops));
	CHECK(state.allocs == 2 && !state.frees && !state.cleanups &&
	      state.sends == 1);
	CHECK(mem[0].vaddr && mem[1].vaddr);
	for (unsigned int i = 0; i < ARRAY_SIZE(mem); i++)
		CHECK(!ops.free(&dev, mem[i].size, mem[i].vaddr, mem[i].paddr));
	CHECK(!ops.cleanup(&dev));
	CHECK(state.frees == 2 && state.cleanups == 1);
	memset(mem, 0, sizeof(mem));
out:
	return r;
}

static void *memory_stop_alloc(device *dev, size_t size, dma_addr_t *paddr)
{
	return dma_alloc_coherent(dev, size, paddr);
}

static int memory_stop_free(device *dev, size_t size, void *vaddr,
			    dma_addr_t paddr)
{
	return dma_free_coherent_checked(dev, size, vaddr, paddr);
}

static int memory_stop_cleanup(device *dev)
{
	return dma_cleanup_failed_coherent(dev);
}

static int memory_stop_send(qmi_handle *handle, qmi_txn *txn, unsigned int id,
			    size_t len, const qmi_elem_info *ei,
			    const void *req, const qmi_elem_info *resp_ei,
			    void *resp)
{
	(void)handle, (void)txn, (void)id, (void)len, (void)ei;
	(void)req, (void)resp_ei, (void)resp;
	return EIO;
}

static int memory_stop_test(void)
{
	struct ath_wlfw_mem_request req = { .n_seg = 2 };
	struct ath_wlfw_mem_chunk mem[2] = { 0 };
	struct ath_wlfw_mem_ops ops = {
		.alloc = memory_stop_alloc, .free = memory_stop_free,
		.cleanup = memory_stop_cleanup, .send = memory_stop_send
	};
	qmi_response_type_v01 resp = { 0 };
	device dev = { 0 };
	int r = 0;

	req.seg[0] = (struct ath_wlfw_mem_seg){ .size = 4096, .type = 1 };
	req.seg[1] = (struct ath_wlfw_mem_seg){ .size = 4096,
		.type = ATH_WLFW_MEM_LPASS_SHARED };
	CHECK(ath_wlfw_mem_respond_ops(&dev, NULL, NULL, &resp, &req, mem, &ops) ==
	      EIO);
	CHECK(mem[0].vaddr && mem[1].vaddr && dma_device_has_mappings(&dev));
	CHECK(mem[1].type == ATH_WLFW_MEM_LPASS_SHARED && mem[1].size == 4096);
	CHECK(ath_wlfw_mem_free(&dev, mem, 2, false) == EBUSY);
	CHECK(dma_device_has_mappings(&dev));
	CHECK(!ath_wlfw_mem_free(&dev, mem, 2, true));
	CHECK(!mem[0].vaddr && !mem[1].vaddr && !dma_device_has_mappings(&dev));
	CHECK(!ath_wlfw_mem_free(&dev, mem, 2, true));
	CHECK(!dma_device_has_mappings(&dev));
out:
	if (dma_device_has_mappings(&dev))
		ath_wlfw_mem_free(&dev, mem, 2, true);
	return r;
}

/* WLFW 0x35: one-byte counts, 13-byte configurations, no C padding. */
static const uint8_t memory_wire[] = {
	4, 0, 0, 0x35, 0, 48, 0, 1, 45, 0, 2,
	0, 0x20, 0, 0, 1, 0, 0, 0, 2,
	1, 0, 0, 0, 0, 0, 0, 0, 0xff, 0x0f, 0, 0, 0,
	0, 0x10, 0, 0, 0, 0, 0, 0, 0, 0x10, 0, 0, 0,
	0, 0x10, 0, 0, 4, 0, 0, 0, 0,
};

static int memory_wire_test(void)
{
	struct ath_wlfw_mem_request *req = calloc(1, sizeof(*req));
	uint8_t bad[sizeof(memory_wire)];
	void *encoded = NULL;
	size_t length = sizeof(memory_wire) - sizeof(qmi_header);
	int r = 0;

	if (!req)
		return ENOMEM;
	CHECK(!qmi_decode_message(memory_wire, sizeof(memory_wire),
				  ath_wlfw_request_mem_ei, req));
	CHECK(req->n_seg == 2 && req->seg[0].size == 8192);
	CHECK(req->seg[0].type == 1 && req->seg[0].n_cfg == 2);
	CHECK(req->seg[0].cfg[0].offset == 1 && req->seg[0].cfg[0].size == 4095);
	CHECK(!req->seg[0].cfg[0].secure && !req->seg[0].cfg[1].secure);
	CHECK(req->seg[0].cfg[1].offset == 4096 && req->seg[0].cfg[1].size == 4096);
	CHECK(req->seg[1].size == 4096 && req->seg[1].type == 4);
	CHECK(!req->seg[1].n_cfg && !ath_wlfw_mem_validate(req, 8192));
	CHECK(!qmi_encode_message(&encoded, QMI_INDICATION, 0x35, &length, 0,
				  ath_wlfw_request_mem_ei, req));
	CHECK(length == sizeof(memory_wire) && !memcmp(encoded, memory_wire, length));
	/* Every strict prefix must fail against the unchanged wire lengths. */
	for (size_t i = 0; i < sizeof(memory_wire); i++) {
		memcpy(bad, memory_wire, sizeof(bad));
		memset(req, 0, sizeof(*req));
		CHECK(qmi_decode_message(bad, i, ath_wlfw_request_mem_ei, req));
	}
	memcpy(bad, memory_wire, sizeof(bad));
	bad[10] = 53;
	CHECK(qmi_decode_message(bad, sizeof(bad), ath_wlfw_request_mem_ei, req));
	memcpy(bad, memory_wire, sizeof(bad));
	bad[19] = 3;
	CHECK(qmi_decode_message(bad, sizeof(bad), ath_wlfw_request_mem_ei, req));
	memcpy(bad, memory_wire, sizeof(bad));
	bad[24] = 1;
	CHECK(!qmi_decode_message(bad, sizeof(bad), ath_wlfw_request_mem_ei, req));
	CHECK(req->seg[0].cfg[0].offset == 0x100000001ULL);
	CHECK(ath_wlfw_mem_validate(req, 8192) == EBADMSG);
out:
	free(encoded);
	free(req);
	return r;
}

static int memory_tlv_boundary_test(void)
{
	struct ath_wlfw_mem_request *req = calloc(1, sizeof(*req));
	uint8_t packet[sizeof(memory_wire) + 6];
	int r = 0;

	if (!req)
		return ENOMEM;
	/* The packed QMI header is seven bytes; TLV type starts at byte 7. */
	memcpy(packet, memory_wire, sizeof(memory_wire));
	packet[sizeof(memory_wire)] = 0x10;
	put_u16(packet + sizeof(memory_wire) + 1, 0);
	put_u16(packet + 5, sizeof(memory_wire) + 3 - sizeof(qmi_header));
	CHECK(!qmi_decode_message(packet, sizeof(memory_wire) + 3,
				  ath_wlfw_request_mem_ei, req));
	/* Unknown optional TLVs may repeat and remain opaque. */
	packet[sizeof(memory_wire) + 3] = 0x10;
	put_u16(packet + sizeof(memory_wire) + 4, 0);
	put_u16(packet + 5, sizeof(memory_wire) + 6 - sizeof(qmi_header));
	CHECK(!qmi_decode_message(packet, sizeof(memory_wire) + 6,
				  ath_wlfw_request_mem_ei, req));
	/* Low numbered unknown and duplicate known TLVs are malformed. */
	memcpy(packet, memory_wire, sizeof(memory_wire));
	packet[sizeof(memory_wire)] = 0x0f;
	put_u16(packet + sizeof(memory_wire) + 1, 0);
	put_u16(packet + 5, sizeof(memory_wire) + 3 - sizeof(qmi_header));
	CHECK(qmi_decode_message(packet, sizeof(memory_wire) + 3,
				 ath_wlfw_request_mem_ei, req) == EBADMSG);
	packet[sizeof(memory_wire)] = 1;
	CHECK(qmi_decode_message(packet, sizeof(memory_wire) + 3,
				 ath_wlfw_request_mem_ei, req) == EBADMSG);
	/* A trailing byte or a declared TLV byte without payload is rejected. */
	memcpy(packet, memory_wire, sizeof(memory_wire));
	packet[sizeof(memory_wire)] = 0xaa;
	put_u16(packet + 5, sizeof(memory_wire) + 1 - sizeof(qmi_header));
	CHECK(qmi_decode_message(packet, sizeof(memory_wire) + 1,
				 ath_wlfw_request_mem_ei, req) == EMSGSIZE);
	packet[sizeof(memory_wire)] = 0x10;
	put_u16(packet + sizeof(memory_wire) + 1, 1);
	put_u16(packet + 5, sizeof(memory_wire) + 3 - sizeof(qmi_header));
	CHECK(qmi_decode_message(packet, sizeof(memory_wire) + 3,
				 ath_wlfw_request_mem_ei, req) == EMSGSIZE);
	/* Exact TLV and message lengths are independently checked. */
	memcpy(packet, memory_wire, sizeof(memory_wire));
	put_u16(packet + 8, 44);
	CHECK(qmi_decode_message(packet, sizeof(memory_wire),
				 ath_wlfw_request_mem_ei, req));
	put_u16(packet + 8, 46);
	CHECK(qmi_decode_message(packet, sizeof(memory_wire),
				 ath_wlfw_request_mem_ei, req) == EMSGSIZE);
	put_u16(packet + 8, 45);
	put_u16(packet + 5, sizeof(memory_wire) - sizeof(qmi_header) - 1);
	CHECK(qmi_decode_message(packet, sizeof(memory_wire),
				 ath_wlfw_request_mem_ei, req) == EBADMSG);
	put_u16(packet + 5, sizeof(memory_wire) - sizeof(qmi_header) + 1);
	CHECK(qmi_decode_message(packet, sizeof(memory_wire),
				 ath_wlfw_request_mem_ei, req) == EBADMSG);
	/* The nested count is one byte and only zero, one and two fit here. */
	memcpy(packet, memory_wire, sizeof(memory_wire));
	for (unsigned int count = 0; count <= UINT8_MAX; count++) {
		if (count == 2)
			continue;
		packet[19] = count;
		CHECK(qmi_decode_message(packet, sizeof(memory_wire),
					 ath_wlfw_request_mem_ei, req));
	}
	/* Replacing the required TLV with an optional one still misses type 1. */
	memcpy(packet, memory_wire, sizeof(memory_wire));
	packet[7] = 0x10;
	CHECK(qmi_decode_message(packet, sizeof(memory_wire),
				 ath_wlfw_request_mem_ei, req) == EBADMSG);
out:
	free(req);
	return r;
}

static int memory_count_boundary_test(void)
{
	struct ath_wlfw_mem_request *req = calloc(1, sizeof(*req));
	struct ath_wlfw_mem_request *decoded = calloc(1, sizeof(*decoded));
	void *encoded = NULL;
	size_t length = 4096;
	int r = 0;

	if (!req || !decoded) {
		r = ENOMEM;
		goto out;
	}
	req->n_seg = ATH_WLFW_MAX_MEM;
	for (unsigned int i = 0; i < req->n_seg; i++)
		req->seg[i] = (struct ath_wlfw_mem_seg){ .size = 1, .type = 1 };
	CHECK(!qmi_encode_message(&encoded, QMI_INDICATION, 0x35, &length, 0,
				  ath_wlfw_request_mem_ei, req));
	CHECK(length == 7 + 3 + 1 + 9 * ATH_WLFW_MAX_MEM);
	CHECK(((uint8_t *)encoded)[10] == ATH_WLFW_MAX_MEM);
	CHECK(!qmi_decode_message(encoded, length, ath_wlfw_request_mem_ei,
				 decoded));
	CHECK(decoded->n_seg == ATH_WLFW_MAX_MEM);
	free(encoded);
	encoded = NULL;
	for (unsigned int count = ATH_WLFW_MAX_MEM + 1; count <= 256; count++) {
		req->n_seg = count;
		length = 4096;
		CHECK(qmi_encode_message(&encoded, QMI_INDICATION, 0x35, &length, 0,
					ath_wlfw_request_mem_ei, req) == EINVAL);
		CHECK(!encoded);
	}
	req->n_seg = ATH_WLFW_MAX_MEM;
	length = 4096;
	CHECK(!qmi_encode_message(&encoded, QMI_INDICATION, 0x35, &length, 0,
				  ath_wlfw_request_mem_ei, req));
	for (unsigned int count = ATH_WLFW_MAX_MEM + 1; count <= UINT8_MAX;
		 count++) {
		((uint8_t *)encoded)[10] = count;
		CHECK(qmi_decode_message(encoded, length, ath_wlfw_request_mem_ei,
					 decoded) == EINVAL);
	}
	((uint8_t *)encoded)[19] = UINT8_MAX;
	CHECK(qmi_decode_message(encoded, length, ath_wlfw_request_mem_ei,
				 decoded) == EINVAL);
out:
	free(encoded);
	free(decoded);
	free(req);
	return r;
}

static int ath_common_selftest(void)
{
	int r = board_selection_test();

	if (!r)
		r = board_scope_test();
	if (!r)
		r = board_size_test();
	if (!r)
		r = memory_limits_test();
	if (!r)
		r = memory_rollback_test();
	if (!r)
		r = memory_stop_test();
	if (!r)
		r = memory_wire_test();
	if (!r)
		r = memory_tlv_boundary_test();
	if (!r)
		r = memory_count_boundary_test();
	return r;
}

REGISTER_DRIVER_SELFTEST(ath_common, "ath-common", "Atheros common board and memory self test",
			 ath_common_selftest, SELFTEST_DEFAULT);
