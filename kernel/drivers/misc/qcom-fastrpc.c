// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm FastRPC transport for the AuxiliaryOS RPMsg and SMMU stack.
 */

#define TAG "qcom-fastrpc"
#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <libfdt.h>
#include <kernel/core/driver.h>
#include <kernel/core/initdata.h>
#include <kernel/core/log.h>
#include <kernel/core/of.h>
#include <kernel/core/spinlock.h>
#include <kernel/fs/filesystem.h>
#include <kernel/mm/vma.h>
#include <kernel/fs/devtmpfs.h>
#include <kernel/mm/cache.h>
#include <kernel/mm/memory.h>
#include <kernel/mm/shmem.h>
#include <kernel/mm/user-pages.h>
#include <kernel/remoteproc/rpmsg.h>
#include <kernel/soc/dma.h>
#include <kernel/soc/iommu.h>
#include <kernel/soc/qcom/fastrpc.h>
#include <kernel/task/fd.h>
#include <kernel/task/sync.h>
#include <kernel/task/task.h>
#include <kernel/time/timer.h>
#include <kernel/uapi/fastrpc.h>
#include <platform.h>

#define FASTRPC_CHAR_MAJOR 246U
#define FASTRPC_TIMEOUT_MS 10000U
#define FASTRPC_MAX_BUFFER_SIZE (16U * 1024U * 1024U)

typedef struct fastrpc_channel fastrpc_channel;
typedef struct fastrpc_user fastrpc_user;
typedef struct fastrpc_context fastrpc_context;
typedef struct fastrpc_buffer_map fastrpc_buffer_map;

static void fastrpc_channel_put(fastrpc_channel *channel);

struct fastrpc_buffer_map {
	mm_user_pages *pages;
	size_t first_page;
	size_t page_count;
	size_t size;
	uint64_t remote;
	bool kernel;
	bool contiguous;
};

struct fastrpc_context {
	fastrpc_channel *channel;
	fastrpc_user *user;
	fastrpc_buffer_map *buffers;
	uint64_t *physical;
	dma_addr_t *remote;
	dma_sg *segments;
	void *payload;
	dma_addr_t payload_dma;
	size_t payload_size;
	size_t nscalars;
	uint64_t id;
	completion done;
	int32_t remote_result;
	bool completed;
	bool timed_out;
};

struct fastrpc_channel {
	rpmsg_device *rpdev;
	device *dev;
	fastrpc_domain_desc domain;
	char node_name[48];
	mutex tx_lock;
	spinlock lock;
	struct fastrpc_context *contexts[FASTRPC_CTX_MAX];
	fastrpc_channel *next;
	uint64_t next_context;
	uint32_t next_client;
	unsigned int refs;
	unsigned char index;
	dev_t devt;
	bool devfs_registered;
	bool iommu_attached;
	bool iommu_owned;
	bool removing;
};

struct fastrpc_user {
	fastrpc_channel *channel;
	int32_t client_id;
	unsigned int process_domain;
	bool attached;
};

static spinlock fastrpc_lock = spinlock_initiator;
static fastrpc_channel *fastrpc_channels;

static bool
fastrpc_string_value(const char *value, int length, const char *expected)
{
	size_t expected_length = strlen(expected);
	return length == (int)expected_length + 1 &&
	       !memcmp(value, expected, expected_length) &&
	       !value[expected_length];
}

static fastrpc_domain fastrpc_compatible_domain(const char *value,
						size_t length)
{
	static const struct {
		const char *suffix;
		fastrpc_domain domain;
	} suffixes[] = {
	    {"-adsp-pas", FASTRPC_DOMAIN_ADSP},
	    {"-mdsp-pas", FASTRPC_DOMAIN_MDSP},
	    {"-slpi-pas", FASTRPC_DOMAIN_SDSP},
	    {"-sdsp-pas", FASTRPC_DOMAIN_SDSP},
	    {"-cdsp-pas", FASTRPC_DOMAIN_CDSP},
	    {"-gdsp-pas", FASTRPC_DOMAIN_GDSP},
	};
	for (size_t i = 0; i < ARRAY_SIZE(suffixes); i++) {
		size_t suffix_length = strlen(suffixes[i].suffix);

		if (length >= suffix_length &&
		    !memcmp(value + length - suffix_length,
			    suffixes[i].suffix,
			    suffix_length))
			return suffixes[i].domain;
	}
	return FASTRPC_DOMAIN_INVALID;
}

static fastrpc_domain fastrpc_label_domain(const char *value, int length)
{
	if (fastrpc_string_value(value, length, "adsp"))
		return FASTRPC_DOMAIN_ADSP;
	if (fastrpc_string_value(value, length, "lpass"))
		return FASTRPC_DOMAIN_ADSP;
	if (fastrpc_string_value(value, length, "mdsp"))
		return FASTRPC_DOMAIN_MDSP;
	if (fastrpc_string_value(value, length, "modem"))
		return FASTRPC_DOMAIN_MDSP;
	if (fastrpc_string_value(value, length, "sdsp"))
		return FASTRPC_DOMAIN_SDSP;
	if (fastrpc_string_value(value, length, "dsps"))
		return FASTRPC_DOMAIN_SDSP;
	if (fastrpc_string_value(value, length, "slpi"))
		return FASTRPC_DOMAIN_SDSP;
	if (fastrpc_string_value(value, length, "cdsp"))
		return FASTRPC_DOMAIN_CDSP;
	if (fastrpc_string_value(value, length, "turing"))
		return FASTRPC_DOMAIN_CDSP;
	if (fastrpc_string_value(value, length, "gdsp"))
		return FASTRPC_DOMAIN_GDSP;
	return FASTRPC_DOMAIN_INVALID;
}

static fastrpc_domain fastrpc_context_label_domain(const char *value,
						   int length)
{
	static const struct {
		const char *prefix;
		fastrpc_domain domain;
	} prefixes[] = {
		{"adsprpc", FASTRPC_DOMAIN_ADSP},
		{"mdsprpc", FASTRPC_DOMAIN_MDSP},
		{"sdsprpc", FASTRPC_DOMAIN_SDSP},
		{"cdsprpc", FASTRPC_DOMAIN_CDSP},
		{"gdsprpc", FASTRPC_DOMAIN_GDSP},
	};

	for (size_t i = 0; i < ARRAY_SIZE(prefixes); i++) {
		size_t prefix_length = strlen(prefixes[i].prefix);

		if (length >= (int)prefix_length &&
		    !memcmp(value, prefixes[i].prefix, prefix_length))
			return prefixes[i].domain;
	}
	return fastrpc_label_domain(value, length);
}

static const char *fastrpc_domain_name(fastrpc_domain domain)
{
	switch (domain) {
	case FASTRPC_DOMAIN_ADSP:
		return "adsp";
	case FASTRPC_DOMAIN_MDSP:
		return "mdsp";
	case FASTRPC_DOMAIN_SDSP:
		return "sdsp";
	case FASTRPC_DOMAIN_CDSP:
		return "cdsp";
	case FASTRPC_DOMAIN_GDSP:
		return "gdsp";
	default:
		return NULL;
	}
}

int fastrpc_select_domain(const of_node *node, fastrpc_domain_desc *description)
{
	fdt tree;
	int current, length;
	fastrpc_domain domain = FASTRPC_DOMAIN_INVALID;

	if (unlikely(!node || !description))
		RET(EINVAL);
	tree = of_node_get_fdt((of_node *)node);
	if (!tree)
		return ENOENT;
	current = node->node;
	for (unsigned int depth = 0; current >= 0 && depth < 8; depth++) {
		const char *label =
		    fdt_getprop(tree, current, "label", &length);

		if (label) {
			domain = fastrpc_label_domain(label, length);
			if (domain != FASTRPC_DOMAIN_INVALID)
				break;
		}
		const char *match =
		    fdt_getprop(tree, current, "compatible", &length);

		if (match && length > 0) {
			for (const char *value = match; value < match + length;
			     value += strlen(value) + 1) {
				domain = fastrpc_compatible_domain(
				    value, strlen(value));
				if (domain != FASTRPC_DOMAIN_INVALID)
					break;
			}
			if (domain != FASTRPC_DOMAIN_INVALID)
				break;
		}
		current = fdt_parent_offset(tree, current);
	}
	if (domain == FASTRPC_DOMAIN_INVALID)
		return ENOENT;
	*description = (fastrpc_domain_desc){
	    .domain = domain,
	    .name = fastrpc_domain_name(domain),
	    .secure = !of_read_bool((of_node *)node, "qcom,non-secure-domain"),
	};
	return 0;
}

static bool fastrpc_property_has_string(fdt tree, int node,
					const char *property,
					const char *name)
{
	const char *value;
	const char *end;
	int length;

	value = fdt_getprop(tree, node, property, &length);
	if (!value || length <= 0)
		return false;
	end = value + length;
	while (value < end) {
		size_t remaining = (size_t)(end - value);
		size_t current = strnlen(value, remaining);

		if (current == remaining)
			return false;
		if (!strcmp(value, name))
			return true;
		value += current + 1U;
	}
	return false;
}

bool fastrpc_channel_match(const of_node *node, const char *name)
{
	fdt tree;

	if (unlikely(!node || !name || !name[0]))
		return false;
	tree = of_node_get_fdt((of_node *)node);
	if (!tree)
		return false;
	return fastrpc_property_has_string(
		       tree, node->node, "qcom,glink-channels", name) ||
	       fastrpc_property_has_string(
		       tree, node->node, "qcom,smd-channels", name);
}

static bool fastrpc_is_compatible(fdt tree, int node, const char *expected)
{
	const char *compatible;
	int length;

	compatible = fdt_getprop(tree, node, "compatible", &length);
	if (!compatible || length <= 0)
		return false;
	for (const char *value = compatible; value < compatible + length;
	     value += strlen(value) + 1)
		if (!strcmp(value, expected))
			return true;
	return false;
}

static bool fastrpc_is_compute_cb(fdt tree, int node)
{
	return fastrpc_is_compatible(tree, node, "qcom,fastrpc-compute-cb") ||
	       fastrpc_is_compatible(tree, node,
				     "qcom,msm-fastrpc-compute-cb");
}

static fastrpc_domain fastrpc_compute_cb_domain(fdt tree, int node)
{
	const char *label;
	int length;

	if (!fastrpc_is_compute_cb(tree, node))
		return FASTRPC_DOMAIN_INVALID;
	label = fdt_getprop(tree, node, "label", &length);
	return label ? fastrpc_context_label_domain(label, length) :
		       FASTRPC_DOMAIN_INVALID;
}

static bool fastrpc_select_cb_iommu(fdt tree, void **holder, int parent,
				    fastrpc_domain domain,
				    bool require_label,
				    of_node *iommu_node)
{
	for (int child = fdt_first_subnode(tree, parent); child >= 0;
	     child = fdt_next_subnode(tree, child)) {
		fastrpc_domain cb_domain;

		if (!fdt_is_enabled(tree, child) ||
		    !fastrpc_is_compute_cb(tree, child) ||
		    !fdt_getprop(tree, child, "iommus", NULL))
			continue;
		cb_domain = fastrpc_compute_cb_domain(tree, child);
		if (domain != FASTRPC_DOMAIN_INVALID) {
			if (cb_domain == FASTRPC_DOMAIN_INVALID) {
				if (require_label)
					continue;
			} else if (cb_domain != domain) {
				continue;
			}
		}
		*iommu_node = (of_node) {
		    .fdt = holder,
		    .node = child,
		};
		return true;
	}
	return false;
}

int fastrpc_select_iommu_node(const of_node *node, fastrpc_domain domain,
			      of_node *iommu_node)
{
	fdt tree;
	int current;

	if (unlikely(!node || !iommu_node))
		RET(EINVAL);
	tree = of_node_get_fdt((of_node *)node);
	if (!tree)
		return ENOENT;
	current = node->node;
	for (unsigned int depth = 0; current >= 0 && depth < 8; depth++) {
		if (fdt_getprop(tree, current, "iommus", NULL)) {
			fastrpc_domain cb_domain =
			    fastrpc_compute_cb_domain(tree, current);

			if (domain != FASTRPC_DOMAIN_INVALID &&
			    cb_domain != FASTRPC_DOMAIN_INVALID &&
			    cb_domain != domain)
				goto parent;
			*iommu_node = (of_node) {
			    .fdt = node->fdt,
			    .node = current,
			};
			return 0;
		}
		if (fastrpc_select_cb_iommu(tree, node->fdt, current, domain,
					    false, iommu_node))
			return 0;
		for (int child = fdt_first_subnode(tree, current); child >= 0;
		     child = fdt_next_subnode(tree, child)) {
			if (!fdt_is_enabled(tree, child) ||
			    !fastrpc_is_compatible(
				    tree, child, "qcom,msm-fastrpc-compute"))
				continue;
			if (fastrpc_select_cb_iommu(tree, node->fdt, child,
						    domain, true, iommu_node))
				return 0;
		}
parent:
		current = fdt_parent_offset(tree, current);
	}
	return ENOENT;
}

static size_t fastrpc_align(size_t value, size_t alignment)
{
	return (value + alignment - 1U) & ~(alignment - 1U);
}

int fastrpc_protocol_layout_init(fastrpc_protocol_layout *layout,
				 void *payload,
				 size_t capacity,
				 uint32_t scalars,
				 size_t page_count)
{
	size_t nscalars = FASTRPC_SCALARS_LENGTH(scalars);
	size_t metadata;
	uint8_t *at;

	if (unlikely(!layout || !payload || !capacity || !nscalars ||
		     nscalars > FASTRPC_MAX_ARGS ||
		     page_count > FASTRPC_MAX_PAGES))
		RET(EINVAL);
	if (nscalars > SIZE_MAX / sizeof(fastrpc_remote_arg) ||
	    nscalars > SIZE_MAX / sizeof(fastrpc_invoke_buf) ||
	    page_count > SIZE_MAX / sizeof(fastrpc_phy_page))
		RET(EOVERFLOW);
	metadata = nscalars * sizeof(fastrpc_remote_arg) +
		   nscalars * sizeof(fastrpc_invoke_buf) +
		   page_count * sizeof(fastrpc_phy_page) +
		   FASTRPC_MAX_FDLIST * sizeof(uint64_t) +
		   FASTRPC_MAX_CRCLIST * sizeof(uint32_t) + sizeof(uint32_t);
	if (metadata > SIZE_MAX - (FASTRPC_ALIGN - 1U) ||
	    fastrpc_align(metadata, FASTRPC_ALIGN) > capacity)
		return ENOSPC;
	memzero(layout, sizeof(*layout));
	layout->nscalars = nscalars;
	layout->page_count = page_count;
	layout->metadata_size = metadata;
	layout->payload_size = fastrpc_align(metadata, FASTRPC_ALIGN);
	at = payload;
	layout->args = (fastrpc_remote_arg *)at;
	at += nscalars * sizeof(*layout->args);
	layout->invokes = (fastrpc_invoke_buf *)at;
	at += nscalars * sizeof(*layout->invokes);
	layout->pages = (fastrpc_phy_page *)at;
	at += page_count * sizeof(*layout->pages);
	layout->fdlist = (uint64_t *)at;
	at += FASTRPC_MAX_FDLIST * sizeof(*layout->fdlist);
	layout->crclist = (uint32_t *)at;
	at += FASTRPC_MAX_CRCLIST * sizeof(*layout->crclist);
	layout->poll = (uint32_t *)at;
	memzero(payload, layout->payload_size);
	return 0;
}

int fastrpc_protocol_populate(fastrpc_protocol_layout *layout,
			      uint32_t scalars,
			      const fastrpc_protocol_buffer *buffers,
			      size_t count,
			      const uint64_t *page_addresses,
			      size_t page_count)
{
	size_t nbufs =
	    FASTRPC_SCALARS_INBUFS(scalars) + FASTRPC_SCALARS_OUTBUFS(scalars);
	size_t nhandles = FASTRPC_SCALARS_INHANDLES(scalars) +
			  FASTRPC_SCALARS_OUTHANDLES(scalars);
	if (unlikely(!layout || (!buffers && count) ||
		     (!page_addresses && page_count) ||
		     nbufs + nhandles != layout->nscalars || count != nbufs ||
		     page_count != layout->page_count))
		RET(EINVAL);
	for (size_t i = 0; i < count; i++) {
		const fastrpc_protocol_buffer *buffer = &buffers[i];

		if (unlikely(buffer->page_count > layout->page_count ||
			     buffer->first_page >
				 layout->page_count - buffer->page_count))
			RET(EINVAL);
		layout->args[i].buf.pv = buffer->remote_address;
		layout->args[i].buf.length = buffer->length;
		layout->invokes[i].count = buffer->page_count;
		layout->invokes[i].first_page = buffer->first_page;
		for (size_t page = 0; page < buffer->page_count; page++) {
			size_t at = buffer->first_page + page;

			layout->pages[at].address = page_addresses[at];
			layout->pages[at].size = PAGE_SIZE;
		}
	}
	for (size_t i = count; i < layout->nscalars; i++) {
		layout->invokes[i].count = 0;
		layout->invokes[i].first_page = (uint32_t)i;
	}
	return 0;
}

int fastrpc_protocol_response(uint64_t expected_context,
			      const void *data,
			      size_t length,
			      int32_t *remote_result)
{
	const fastrpc_wire_response *response = data;

	if (unlikely(!data || !remote_result || length < sizeof(*response)))
		return EINVAL;
	if (response->ctx == FASTRPC_DSP_PD_NOTIFY_CTX)
		return ENOENT;
	if (response->ctx != expected_context)
		return ESTALE;
	*remote_result = response->result;
	return 0;
}

static fastrpc_channel *fastrpc_channel_from_device(rpmsg_device *rpdev)
{
	fastrpc_channel *channel;
	uint64_t flags;

	spinlock_lock(&fastrpc_lock);
	for (channel = fastrpc_channels; channel && channel->rpdev != rpdev;
	     channel = channel->next)
		;
	if (channel) {
		flags = spinlock_lock_irqsave(&channel->lock);
		if (channel->removing || !channel->rpdev)
			channel = NULL;
		else
			channel->refs++;
		spinlock_unlock_irqrestore(&channel->lock, flags);
	}
	spinlock_unlock(&fastrpc_lock);
	return channel;
}

static int fastrpc_response_callback(rpmsg_device *rpdev,
				     const void *data,
				     size_t length,
				     void *private,
				     uint32_t source)
{
	fastrpc_channel *channel;
	fastrpc_context *context = NULL;
	unsigned int slot;
	uint64_t flags;
	int32_t remote_result;
	int r = 0;
	(void)private;
	(void)source;
	if (unlikely(!rpdev || !data))
		return EINVAL;
	channel = fastrpc_channel_from_device(rpdev);
	if (!channel)
		return ENODEV;
	flags = spinlock_lock_irqsave(&channel->lock);
	if (channel->removing || !channel->rpdev) {
		r = ENODEV;
		goto out;
	}
	const fastrpc_wire_response *response = data;

	if (length < sizeof(*response)) {
		r = EINVAL;
		goto out;
	}
	if (response->ctx == FASTRPC_DSP_PD_NOTIFY_CTX)
		goto out;
	slot = fastrpc_context_slot(response->ctx);
	if (slot < ARRAY_SIZE(channel->contexts))
		context = channel->contexts[slot];
	if (context && context->id == response->ctx && !context->completed) {
		r = fastrpc_protocol_response(context->id, data, length,
					     &remote_result);
		if (r)
			goto out;
		context->remote_result = remote_result;
		context->completed = true;
		complete(&context->done);
	}
out:
	spinlock_unlock_irqrestore(&channel->lock, flags);
	fastrpc_channel_put(channel);
	return r;
}

static int fastrpc_context_add(fastrpc_context *context)
{
	fastrpc_channel *channel = context->channel;
	uint64_t flags;
	unsigned int slot;

	flags = spinlock_lock_irqsave(&channel->lock);
	if (channel->removing || !channel->rpdev) {
		spinlock_unlock_irqrestore(&channel->lock, flags);
		return ENODEV;
	}
	for (slot = 1; slot < ARRAY_SIZE(channel->contexts); slot++)
		if (!channel->contexts[slot])
			break;
	if (slot == ARRAY_SIZE(channel->contexts)) {
		spinlock_unlock_irqrestore(&channel->lock, flags);
		return EBUSY;
	}
	channel->next_context++;
	context->id = fastrpc_context_id(
	    slot, channel->next_context, context->user->process_domain);
	channel->contexts[slot] = context;
	spinlock_unlock_irqrestore(&channel->lock, flags);
	return 0;
}

static void fastrpc_context_remove(fastrpc_context *context)
{
	fastrpc_channel *channel = context->channel;
	uint64_t flags = spinlock_lock_irqsave(&channel->lock);
	unsigned int slot = fastrpc_context_slot(context->id);

	if (slot < ARRAY_SIZE(channel->contexts) &&
	    channel->contexts[slot] == context)
		channel->contexts[slot] = NULL;
	spinlock_unlock_irqrestore(&channel->lock, flags);
}

static int fastrpc_attach_iommu(fastrpc_channel *channel)
{
	of_node *node = channel->rpdev->of;
	of_node iommu_node;
	int r;

	if (iommu_device_is_attached(channel->dev))
		return 0;
	if (!node && channel->rpdev->parent)
		node = &channel->rpdev->parent->of;
	r = fastrpc_select_iommu_node(node, channel->domain.domain,
				      &iommu_node);
	if (r == ENOENT) {
		dev_warn(channel->dev,
			 "no compute IOMMU node; using direct mappings");
		return 0;
	}
	if (r)
		return r;
	r = iommu_attach_device_from_node(channel->dev, &iommu_node);
	if (r)
		return r;
	if (iommu_device_is_attached(channel->dev)) {
		channel->iommu_attached = true;
		channel->iommu_owned = true;
	}
	return 0;
}

static int fastrpc_map_pages(fastrpc_channel *channel,
			     fastrpc_context *context,
			     fastrpc_buffer_map *buffer)
{
	size_t count = buffer->page_count;
	size_t mapped = 0;
	uint64_t iova = 0;
	unsigned int prot = IOMMU_READ | IOMMU_WRITE | IOMMU_NOEXEC;
	int r;

	if (!count)
		return 0;
	if (iommu_device_is_attached(channel->dev) &&
	    !iommu_device_dma_direct(channel->dev)) {
		const iommu_domain *domain = iommu_device_domain(channel->dev);
		uint64_t limit = domain ? domain->aperture_end : UINT64_MAX;

		r = iommu_find_iova_device(channel->dev, PAGE_SIZE, limit,
					   buffer->size, &iova);
		if (r)
			return r;
		dma_sg *segments = context->segments + buffer->first_page;

		for (size_t i = 0; i < count; i++)
			segments[i] = (dma_sg){
			    .addr = context->physical[buffer->first_page + i],
			    .len = PAGE_SIZE,
			};
		r = iommu_map_sg_device(channel->dev, iova, segments, count,
				       prot, &mapped, NULL);
		if (r) {
			if (mapped)
				(void)iommu_unmap_device(
				    channel->dev, iova, mapped);
			return r;
		}
		if (mapped != buffer->size) {
			(void)iommu_unmap_device(channel->dev, iova, mapped);
			return EIO;
		}
		for (size_t i = 0; i < count; i++)
			context->remote[buffer->first_page + i] =
			    iova + i * PAGE_SIZE;
		buffer->remote = iova;
		buffer->contiguous = true;
		return 0;
	}
	for (size_t i = 0; i < count; i++) {
		void *cpu = (void *)mm_phys_to_virt(
		    (uintn_t)context->physical[buffer->first_page + i]);
		dma_addr_t remote = dma_map_single(
		    channel->dev, cpu, PAGE_SIZE, DMA_BIDIRECTIONAL);

		if (remote == UINT64_MAX || remote == 0) {
			for (size_t undo = 0; undo < i; undo++)
				dma_unmap_single(
				    channel->dev,
				    context->remote[buffer->first_page + undo],
				    PAGE_SIZE,
				    DMA_BIDIRECTIONAL);
			return EIO;
		}
		context->remote[buffer->first_page + i] = remote;
	}
	buffer->remote = context->remote[buffer->first_page];
	buffer->contiguous = false;
	return 0;
}

static void fastrpc_release_mappings(fastrpc_context *context, bool remote_done)
{
	fastrpc_channel *channel = context->channel;

	if (!context->buffers)
		return;
	for (size_t i = 0; i < context->nscalars; i++) {
		fastrpc_buffer_map *buffer = &context->buffers[i];

		if (!buffer->page_count)
			continue;
		for (size_t page = 0; page < buffer->page_count; page++) {
			uint64_t physical =
			    context->physical[buffer->first_page + page];
			void *cpu = (void *)mm_phys_to_virt((uintn_t)physical);

			if (remote_done)
				cache_inv_data(cpu, PAGE_SIZE);
		}
		if (buffer->contiguous) {
			size_t mapped = iommu_unmap_device(
			    channel->dev, buffer->remote, buffer->size);
			if (mapped != buffer->size)
				dev_warn(channel->dev,
					 "partial FastRPC IOVA unmap (%zu/%zu)",
					 mapped,
					 buffer->size);
		} else
			for (size_t page = 0; page < buffer->page_count; page++)
				dma_unmap_single(
				    channel->dev,
				    context->remote[buffer->first_page + page],
				    PAGE_SIZE,
				    DMA_BIDIRECTIONAL);
		buffer->page_count = 0;
	}
}

static void fastrpc_context_free(fastrpc_context *context)
{
	if (!context)
		return;
	fastrpc_context_remove(context);
	fastrpc_release_mappings(context, context->completed);
	if (context->payload)
		dma_free_coherent(context->channel->dev,
				  context->payload_size,
				  context->payload,
				  context->payload_dma);
	if (context->buffers)
		for (size_t i = 0; i < context->nscalars; i++)
			if (context->buffers[i].pages)
				mm_user_pages_unref(context->buffers[i].pages);
	free(context->segments);
	free(context->remote);
	free(context->physical);
	free(context->buffers);
	free(context);
}

static void fastrpc_reap_completed(fastrpc_channel *channel)
{
	uint64_t flags = spinlock_lock_irqsave(&channel->lock);
	fastrpc_context *completed[FASTRPC_CTX_MAX];
	size_t count = 0;

	for (size_t i = 1; i < ARRAY_SIZE(channel->contexts); i++) {
		fastrpc_context *context = channel->contexts[i];

		if (context && context->timed_out && context->completed)
			completed[count++] = context;
	}
	spinlock_unlock_irqrestore(&channel->lock, flags);
	for (size_t i = 0; i < count; i++)
		fastrpc_context_free(completed[i]);
}

static size_t fastrpc_metadata_size(size_t scalars, size_t pages)
{
	return scalars * sizeof(fastrpc_remote_arg) +
	       scalars * sizeof(fastrpc_invoke_buf) +
	       pages * sizeof(fastrpc_phy_page) +
	       FASTRPC_MAX_FDLIST * sizeof(uint64_t) +
	       FASTRPC_MAX_CRCLIST * sizeof(uint32_t) + sizeof(uint32_t);
}

static int fastrpc_prepare_context(fastrpc_user *user,
				   bool kernel,
				   uint32_t scalars,
				   const struct fastrpc_invoke_args *args,
				   fastrpc_context **out)
{
	fastrpc_channel *channel = user->channel;
	mm_struct *mm = NULL;
	size_t nscalars = FASTRPC_SCALARS_LENGTH(scalars);
	size_t nbufs =
	    FASTRPC_SCALARS_INBUFS(scalars) + FASTRPC_SCALARS_OUTBUFS(scalars);
	size_t pages = 0, page = 0;
	fastrpc_context *context = NULL;
	fastrpc_protocol_buffer *buffers = NULL;
	int r = ENOMEM;

	if (unlikely(!nscalars || nscalars > FASTRPC_MAX_ARGS ||
		     FASTRPC_SCALARS_INHANDLES(scalars) ||
		     FASTRPC_SCALARS_OUTHANDLES(scalars)))
		return EINVAL;
	if (!kernel) {
		if (!task_current())
			return ENOMEM;
		mm = task_current()->mm;
		if (!mm)
			return ENOMEM;
	}
	context = zalloc(sizeof(*context));
	if (!context)
		return ENOMEM;
	context->channel = channel;
	context->user = user;
	context->nscalars = nscalars;
	context->buffers = calloc(nscalars, sizeof(*context->buffers));
	if (!context->buffers)
		goto fail;
	for (size_t i = 0; i < nbufs; i++) {
		if (!args[i].length)
			continue;
		if (unlikely(args[i].ptr > UINT64_MAX - (args[i].length - 1))) {
			r = EOVERFLOW;
			goto fail;
		}
		uint64_t first = round_down(args[i].ptr, PAGE_SIZE);
		uint64_t last = args[i].ptr + args[i].length;
		uint64_t size = round_up(last, PAGE_SIZE) - first;

		if (size > FASTRPC_MAX_BUFFER_SIZE ||
		    size / PAGE_SIZE > FASTRPC_MAX_PAGES - pages) {
			r = E2BIG;
			goto fail;
		}
		pages += size / PAGE_SIZE;
		if (args[i].fd > 0) {
			r = ENOTSUP;
			goto fail;
		}
		if (args[i].fd != 0 && args[i].fd != -1) {
			r = EBADF;
			goto fail;
		}
	}
	if (!pages) {
		r = EINVAL;
		goto fail;
	}
	context->physical = calloc(pages, sizeof(*context->physical));
	context->remote = calloc(pages, sizeof(*context->remote));
	context->segments = calloc(pages, sizeof(*context->segments));
	if (!context->physical || !context->remote || !context->segments)
		goto fail;
	for (size_t i = 0; i < nbufs; i++) {
		fastrpc_buffer_map *buffer = &context->buffers[i];
		size_t count;

		if (!args[i].length)
			continue;
		uint64_t first = round_down(args[i].ptr, PAGE_SIZE);
		uint64_t last = args[i].ptr + args[i].length;
		size_t size = round_up(last, PAGE_SIZE) - first;

		count = size / PAGE_SIZE;
		buffer->first_page = page;
		buffer->page_count = count;
		buffer->size = size;
		buffer->kernel = kernel;
		if (kernel) {
			for (size_t j = 0; j < count; j++) {
				uintn_t physical =
				    mm_virt_to_phys(first + j * PAGE_SIZE);

				if (physical == UINTN_MAX) {
					r = EFAULT;
					goto fail;
				}
				context->physical[page++] = physical;
			}
		} else {
			buffer->pages = mm_user_pages_pin(mm, first, size,
							 MM_PIN_READ |
							     MM_PIN_WRITE);
			if (!buffer->pages) {
				r = errno ?: EFAULT;
				goto fail;
			}
			for (size_t j = 0; j < count; j++)
				context->physical[page++] =
				    mm_user_pages_phys(buffer->pages, j);
		}
		r = fastrpc_map_pages(channel, context, buffer);
		if (r)
			goto fail;
		for (size_t j = 0; j < count; j++)
			cache_wb_data(
			    (void *)mm_phys_to_virt(
				(uintn_t)
				    context->physical[buffer->first_page + j]),
			    PAGE_SIZE);
	}
	size_t metadata = fastrpc_metadata_size(nscalars, pages);

	context->payload_size = fastrpc_align(metadata, FASTRPC_ALIGN);
	context->payload = dma_alloc_noncontiguous(
	    channel->dev, context->payload_size, &context->payload_dma);
	if (!context->payload) {
		r = errno ?: ENOMEM;
		goto fail;
	}
	buffers = calloc(nbufs ?: 1, sizeof(*buffers));
	if (!buffers)
		goto fail;
	for (size_t i = 0; i < nbufs; i++) {
		fastrpc_buffer_map *buffer = &context->buffers[i];
		uint64_t offset =
		    buffer->page_count
			? args[i].ptr - round_down(args[i].ptr, PAGE_SIZE)
			: 0;
		buffers[i] = (fastrpc_protocol_buffer){
		    .remote_address =
			buffer->page_count ? buffer->remote + offset : 0,
		    .length = args[i].length,
		    .fd = (uint32_t)args[i].fd,
		    .first_page = (uint32_t)buffer->first_page,
		    .page_count = (uint32_t)buffer->page_count,
		};
	}
	fastrpc_protocol_layout layout;

	r = fastrpc_protocol_layout_init(&layout, context->payload,
					 context->payload_size, scalars, pages);
	if (r)
		goto fail;
	r = fastrpc_protocol_populate(&layout, scalars, buffers, nbufs,
				      context->remote, pages);
	if (r)
		goto fail;
	free(buffers);
	buffers = NULL;
	completion_init(&context->done, "qcom-fastrpc");
	r = fastrpc_context_add(context);
	if (r)
		goto fail;
	*out = context;
	return 0;
fail:
	free(buffers);
	fastrpc_context_free(context);
	return r;
}

static int fastrpc_send_context(fastrpc_context *context,
				uint32_t handle,
				uint32_t scalars,
				bool kernel)
{
	fastrpc_wire_request request;
	task *current = task_current();
	int r;

	memzero(&request, sizeof(request));
	request.client_id = kernel ? 0 : context->user->client_id;
	request.tid = current ? task_get_pid(current) : 0;
	request.ctx = context->id;
	request.handle = handle;
	request.sc = scalars;
	request.address = context->payload_dma;
	request.size = round_up(context->payload_size, PAGE_SIZE);
	r = rpmsg_send(
	    context->channel->rpdev->endpoint, &request, sizeof(request));
	if (r)
		return r;
	r = wait_for_completion_timeout(&context->done, FASTRPC_TIMEOUT_MS);
	if (r == ETIMEDOUT) {
		/*
		 * The DSP may still access pinned pages and payload after
		 * timeout.
		 */
		context->timed_out = true;
	}
	return r;
}

static int fastrpc_invoke(fastrpc_user *user,
			  bool kernel,
			  uint32_t handle,
			  uint32_t scalars,
			  const struct fastrpc_invoke_args *args)
{
	fastrpc_channel *channel = user->channel;
	fastrpc_context *context = NULL;
	int r;

	if (!kernel && (handle == FASTRPC_INIT_HANDLE || !user->attached))
		return EPERM;
	r = mutex_lock_uninterruptible(&channel->tx_lock);
	if (r)
		return r;
	if (channel->removing || !channel->rpdev || !channel->rpdev->endpoint) {
		mutex_unlock(&channel->tx_lock);
		return ENOTCONN;
	}
	fastrpc_reap_completed(channel);
	r = fastrpc_prepare_context(user, kernel, scalars, args, &context);
	if (!r) {
		mem_barrier();
		r = fastrpc_send_context(context, handle, scalars, kernel);
		mem_barrier();
		if (!r) {
			r = context->remote_result;
			if (r < 0)
				r = -r;
			else if (r > 0)
				r = EIO;
		}
		if (context->completed || !context->timed_out)
			fastrpc_context_free(context);
	}
	mutex_unlock(&channel->tx_lock);
	return r;
}

static int fastrpc_init_attach(fastrpc_user *user, unsigned int process_domain)
{
	struct fastrpc_invoke_args args[1];
	uint32_t scalars = FASTRPC_SCALARS(FASTRPC_INIT_ATTACH_METHOD, 1, 0);
	int32_t client_id = user->client_id;
	int r;

	user->process_domain = process_domain;
	args[0] = (struct fastrpc_invoke_args){
	    .ptr = (uintptr_t)&client_id,
	    .length = sizeof(client_id),
	    .fd = -1,
	};
	r = fastrpc_invoke(user, true, FASTRPC_INIT_HANDLE, scalars, args);
	if (r)
		return r;
	user->attached = true;
	return 0;
}

static void fastrpc_init_release(fastrpc_user *user)
{
	struct fastrpc_invoke_args args[1];
	uint32_t scalars = FASTRPC_SCALARS(FASTRPC_INIT_RELEASE_METHOD, 1, 0);
	int32_t client_id = user->client_id;

	if (!user->attached)
		return;
	args[0] = (struct fastrpc_invoke_args){
	    .ptr = (uintptr_t)&client_id,
	    .length = sizeof(client_id),
	    .fd = -1,
	};
	(void)fastrpc_invoke(user, true, FASTRPC_INIT_HANDLE, scalars, args);
	user->attached = false;
}

static int fastrpc_device_open(file *fo, void *data)
{
	fastrpc_channel *channel = data;
	fastrpc_user *user;
	uint64_t flags;

	if (unlikely(!channel || !fo))
		return EINVAL;
	flags = spinlock_lock_irqsave(&channel->lock);
	if (channel->removing || !channel->rpdev) {
		spinlock_unlock_irqrestore(&channel->lock, flags);
		return ENODEV;
	}
	channel->refs++;
	spinlock_unlock_irqrestore(&channel->lock, flags);
	user = zalloc(sizeof(*user));
	if (!user) {
		flags = spinlock_lock_irqsave(&channel->lock);
		channel->refs--;
		spinlock_unlock_irqrestore(&channel->lock, flags);
		return ENOMEM;
	}
	user->channel = channel;
	user->client_id = (int32_t)__atomic_add_fetch(
	    &channel->next_client, 1, __ATOMIC_RELAXED);
	fo->private = user;
	return 0;
}

static void fastrpc_channel_put(fastrpc_channel *channel)
{
	bool free_channel = false;
	uint64_t flags = spinlock_lock_irqsave(&channel->lock);

	if (!--channel->refs)
		free_channel = true;
	spinlock_unlock_irqrestore(&channel->lock, flags);
	if (!free_channel)
		return;
	if (channel->iommu_owned)
		(void)iommu_detach_device(channel->dev);
	free(channel);
}

static int fastrpc_device_close(file *fo)
{
	fastrpc_user *user = fo ? fo->private : NULL;
	fastrpc_channel *channel;

	if (!user)
		return 0;
	channel = user->channel;
	fastrpc_init_release(user);
	fo->private = NULL;
	free(user);
	fastrpc_channel_put(channel);
	return 0;
}

static int fastrpc_alloc_dma(fastrpc_user *user, mm_struct *mm, uint64_t value)
{
	struct fastrpc_alloc_dma_buf request;
	file *dma_file = NULL;
	int fd, r;
	(void)user;
	if (!mm ||
	    mm_copy_from_user(mm, &request, (uintn_t)value, sizeof(request)))
		return EFAULT;
	if (request.flags || !request.size ||
	    request.size > FASTRPC_MAX_BUFFER_SIZE)
		return EINVAL;
	r = shmem_file_create("fastrpc-dma", (size_t)request.size,
			      FILE_READ | FILE_WRITE, &dma_file);
	if (r)
		return r;
	fd = fd_install(dma_file, 0, FD_CLOEXEC);
	if (fd < 0) {
		file_unref(dma_file);
		return -fd;
	}
	request.fd = fd;
	if (mm_copy_to_user(mm, (uintn_t)value, &request, sizeof(request))) {
		(void)fd_close(fd);
		return EFAULT;
	}
	return 0;
}

static int
fastrpc_user_invoke(fastrpc_user *user, mm_struct *mm, uint64_t value)
{
	struct fastrpc_invoke request;
	struct fastrpc_invoke_args *args = NULL;
	size_t nscalars;
	int r;

	if (!mm ||
	    mm_copy_from_user(mm, &request, (uintn_t)value, sizeof(request)))
		return EFAULT;
	nscalars = FASTRPC_SCALARS_LENGTH(request.sc);
	if (!nscalars || nscalars > FASTRPC_MAX_ARGS ||
	    FASTRPC_SCALARS_INHANDLES(request.sc) ||
	    FASTRPC_SCALARS_OUTHANDLES(request.sc))
		return EINVAL;
	if (!request.args)
		return EFAULT;
	args = calloc(nscalars, sizeof(*args));
	if (!args)
		return ENOMEM;
	if (mm_copy_from_user(
		mm, args, (uintn_t)request.args, nscalars * sizeof(*args))) {
		free(args);
		return EFAULT;
	}
	r = fastrpc_invoke(user, false, request.handle, request.sc, args);
	free(args);
	return r;
}

static int fastrpc_device_ioctl(
	     file *fo, uint64_t command, uint64_t value, mm_struct *mm, intn_t *result)
{
	fastrpc_user *user = fo ? fo->private : NULL;
	uint32_t dma_fd;
	int r;

	if (unlikely(!user || !result))
		return EINVAL;
	*result = 0;
	switch (command) {
	case FASTRPC_IOCTL_INIT_ATTACH:
		return fastrpc_init_attach(user, 0);
	case FASTRPC_IOCTL_INIT_ATTACH_SNS:
		return fastrpc_init_attach(user, 2);
	case FASTRPC_IOCTL_INVOKE:
		return fastrpc_user_invoke(user, mm, value);
	case FASTRPC_IOCTL_ALLOC_DMA_BUFF:
		return fastrpc_alloc_dma(user, mm, value);
	case FASTRPC_IOCTL_FREE_DMA_BUFF:
		if (!mm || mm_copy_from_user(
			       mm, &dma_fd, (uintn_t)value, sizeof(dma_fd)))
			return EFAULT;
		r = fd_close((int)dma_fd);
		return r;
	default:
		return ENOTTY;
	}
}

static const file_operations fastrpc_device_ops = {
	.open = fastrpc_device_open,
	.close = fastrpc_device_close,
	.ioctl = fastrpc_device_ioctl,
};

static int fastrpc_rpmsg_probe(rpmsg_device *rpdev)
{
	fastrpc_channel *channel;
	fastrpc_domain_desc domain;
	const of_node *domain_node;
	uint64_t flags;
	int r, written;

	if (unlikely(!rpdev || !rpdev->parent || !rpdev->endpoint))
		return EINVAL;
	domain_node = rpdev->of;
	if (!domain_node && rpdev->parent)
		domain_node = &rpdev->parent->of;
	r = fastrpc_select_domain(domain_node, &domain);
	if (r)
		return r;
	if (rpdev->of && !fastrpc_channel_match(rpdev->of, rpdev->id.name))
		return ENOENT;
	channel = zalloc(sizeof(*channel));
	if (!channel)
		return ENOMEM;
	channel->rpdev = rpdev;
	channel->dev = rpdev->parent;
	channel->domain = domain;
	channel->refs = 1;
	channel->next_context = 0;
	channel->next_client = 0;
	mutex_init(&channel->tx_lock, "qcom-fastrpc-tx");
	channel->lock = (spinlock)spinlock_initiator;
	written = snprintf(channel->node_name,
			   sizeof(channel->node_name),
			   "fastrpc-%s%s",
			   domain.name,
			   domain.secure ? "-secure" : "");
	if (written <= 0 || (size_t)written >= sizeof(channel->node_name)) {
		r = EINVAL;
		goto fail;
	}
	flags = spinlock_lock_irqsave(&fastrpc_lock);
	for (fastrpc_channel *entry = fastrpc_channels; entry;
	     entry = entry->next)
		if (!strcmp(entry->node_name, channel->node_name)) {
			spinlock_unlock_irqrestore(&fastrpc_lock, flags);
			r = EEXIST;
			goto fail;
		}
	channel->index = 1;
	for (fastrpc_channel *entry = fastrpc_channels; entry;
	     entry = entry->next)
		if (entry->index >= channel->index)
			channel->index = entry->index + 1U;
	channel->devt = makedev(FASTRPC_CHAR_MAJOR, channel->index);
	channel->next = fastrpc_channels;
	fastrpc_channels = channel;
	spinlock_unlock_irqrestore(&fastrpc_lock, flags);
	r = fastrpc_attach_iommu(channel);
	if (r)
		goto unlink;
	r = devfs_register(channel->node_name, FILE_CHAR, channel->devt, 0666,
			   &fastrpc_device_ops, channel);
	if (r)
		goto detach;
	channel->devfs_registered = true;
	dev_info(channel->dev,
		 "FastRPC %s transport ready at /dev/%s%s",
		 domain.name,
		 channel->node_name,
		 channel->iommu_attached ? ", SMMU" : "");
	return 0;
detach:
	if (channel->iommu_owned)
		(void)iommu_detach_device(channel->dev);
unlink:
	flags = spinlock_lock_irqsave(&fastrpc_lock);
	for (fastrpc_channel **at = &fastrpc_channels; *at; at = &(*at)->next)
		if (*at == channel) {
			*at = channel->next;
			break;
		}
	spinlock_unlock_irqrestore(&fastrpc_lock, flags);
fail:
	free(channel);
	return r;
}

static void fastrpc_rpmsg_remove(rpmsg_device *rpdev)
{
	fastrpc_channel *channel;
	uint64_t flags;

	if (!rpdev)
		return;
	flags = spinlock_lock_irqsave(&fastrpc_lock);
	for (fastrpc_channel **at = &fastrpc_channels; *at; at = &(*at)->next)
		if ((*at)->rpdev == rpdev) {
			channel = *at, *at = channel->next;
			break;
		}
	spinlock_unlock_irqrestore(&fastrpc_lock, flags);
	if (!channel)
		return;
	if (channel->devfs_registered) {
		(void)devfs_unregister(
		    channel->node_name, FILE_CHAR, channel->devt);
		channel->devfs_registered = false;
	}
	(void)mutex_lock_uninterruptible(&channel->tx_lock);
	flags = spinlock_lock_irqsave(&channel->lock);
	channel->removing = true;
	channel->rpdev = NULL;
	spinlock_unlock_irqrestore(&channel->lock, flags);
	fastrpc_context *pending[FASTRPC_CTX_MAX];
	size_t count = 0;

	flags = spinlock_lock_irqsave(&channel->lock);
	for (size_t i = 1; i < ARRAY_SIZE(channel->contexts); i++)
		if (channel->contexts[i])
			pending[count++] = channel->contexts[i];
	spinlock_unlock_irqrestore(&channel->lock, flags);
	for (size_t i = 0; i < count; i++)
		fastrpc_context_free(pending[i]);
	mutex_unlock(&channel->tx_lock);
	fastrpc_channel_put(channel);
}

static const rpmsg_device_id fastrpc_rpmsg_ids[] = {
	{"fastrpcglink-apps-dsp"},
	{"fastrpcsmd-apps-dsp"},
	{{0}},
};

static rpmsg_driver fastrpc_rpmsg_driver = {
	.name = "qcom-fastrpc",
	.id_table = fastrpc_rpmsg_ids,
	.probe = fastrpc_rpmsg_probe,
	.remove = fastrpc_rpmsg_remove,
	.callback = fastrpc_response_callback,
};

REGISTER_RPMSG_DRIVER(fastrpc_rpmsg_driver);
