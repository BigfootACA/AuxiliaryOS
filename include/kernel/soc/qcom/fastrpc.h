/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_SOC_QCOM_FASTRPC_H
#define _KERNEL_SOC_QCOM_FASTRPC_H

#include <defines.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <kernel/core/of.h>
#include <kernel/mm/vma.h>
#include <kernel/uapi/fastrpc.h>

#define FASTRPC_MAX_ARGS 64U
#define FASTRPC_MAX_PAGES 256U
#define FASTRPC_MAX_FDLIST 16U
#define FASTRPC_MAX_CRCLIST 64U
#define FASTRPC_MAX_BUFFER_SIZE (16U * 1024U * 1024U)
#define FASTRPC_INIT_HANDLE 1U
#define FASTRPC_DSP_UTILITIES_HANDLE 2U
#define FASTRPC_INIT_ATTACH_METHOD 0U
#define FASTRPC_INIT_RELEASE_METHOD 1U
#define FASTRPC_ALIGN 128U
#define FASTRPC_CTX_MAX 256U
#define FASTRPC_MAX_DSP_ATTRIBUTES 256U
#define FASTRPC_MAX_VMIDS 16U
#define FASTRPC_DSP_PD_NOTIFY_CTX UINT64_C(0xabcdabcd)
#define FASTRPC_ROOT_PD 0U
#define FASTRPC_USER_PD 1U
#define FASTRPC_SENSORS_PD 2U
#define FASTRPC_DSP_UNSUPPORTED_API ((int32_t)0x80000414U)

#define FASTRPC_SCALARS(method, in, out)                                       \
	((((method) & 0x1fU) << 24) | (((in) & 0xffU) << 16) |                 \
	 (((out) & 0xffU) << 8))
#define FASTRPC_SCALARS_INBUFS(sc) (((sc) >> 16) & 0xffU)
#define FASTRPC_SCALARS_OUTBUFS(sc) (((sc) >> 8) & 0xffU)
#define FASTRPC_SCALARS_INHANDLES(sc) (((sc) >> 4) & 0xfU)
#define FASTRPC_SCALARS_OUTHANDLES(sc) ((sc) & 0xfU)
#define FASTRPC_SCALARS_LENGTH(sc)                                             \
	(FASTRPC_SCALARS_INBUFS(sc) + FASTRPC_SCALARS_OUTBUFS(sc) +            \
	 FASTRPC_SCALARS_INHANDLES(sc) + FASTRPC_SCALARS_OUTHANDLES(sc))

typedef enum fastrpc_domain {
	FASTRPC_DOMAIN_INVALID,
	FASTRPC_DOMAIN_ADSP,
	FASTRPC_DOMAIN_MDSP,
	FASTRPC_DOMAIN_SDSP,
	FASTRPC_DOMAIN_CDSP,
	FASTRPC_DOMAIN_GDSP,
} fastrpc_domain;

typedef struct fastrpc_domain_desc {
	fastrpc_domain domain;
	const char *name;
	bool secure;
} fastrpc_domain_desc;

typedef struct fastrpc_direct_config {
	uint32_t vmids[FASTRPC_MAX_VMIDS];
	of_node region;
	uint64_t alloc_start;
	uint64_t alloc_end;
	size_t region_size;
	size_t alignment;
	unsigned int vmcount;
	bool region_fixed;
	bool has_region;
} fastrpc_direct_config;

typedef struct fastrpc_remote_buf {
	uint64_t pv;
	uint64_t length;
} fastrpc_remote_buf;

typedef struct fastrpc_remote_dma {
	int32_t fd;
	uint32_t offset;
	uint32_t length;
} fastrpc_remote_dma;

typedef union fastrpc_remote_arg {
	fastrpc_remote_buf buf;
	fastrpc_remote_dma dma;
} fastrpc_remote_arg;

typedef struct fastrpc_invoke_buf {
	uint32_t count;
	uint32_t first_page;
} fastrpc_invoke_buf;

typedef struct fastrpc_phy_page {
	uint64_t address;
	uint64_t size;
} fastrpc_phy_page;

typedef struct fastrpc_wire_request {
	int32_t client_id;
	int32_t tid;
	uint64_t ctx;
	uint32_t handle;
	uint32_t sc;
	uint64_t address;
	uint64_t size;
} fastrpc_wire_request;

typedef struct fastrpc_wire_response {
	uint64_t ctx;
	int32_t result;
} fastrpc_wire_response;

typedef struct fastrpc_protocol_layout {
	fastrpc_remote_arg *args;
	fastrpc_invoke_buf *invokes;
	fastrpc_phy_page *pages;
	uint64_t *fdlist;
	uint32_t *crclist;
	uint32_t *poll;
	size_t nscalars;
	size_t page_count;
	size_t metadata_size;
	size_t payload_size;
} fastrpc_protocol_layout;

typedef struct fastrpc_protocol_buffer {
	uint64_t remote_address;
	uint64_t length;
} fastrpc_protocol_buffer;

static inline uint64_t fastrpc_context_id(unsigned int slot,
					  uint64_t sequence,
					  unsigned int process_domain)
{
	return (sequence << 16) | ((uint64_t)(slot & 0xffU) << 8) |
	       (process_domain & 0xffU);
}

static inline unsigned int fastrpc_context_slot(uint64_t id)
{
	return (unsigned int)((id >> 8) & 0xffU);
}

static inline uint64_t fastrpc_context_sequence(uint64_t id)
{
	return id >> 16;
}

static inline uint64_t fastrpc_vmid_mask(const uint32_t *vmids,
					 unsigned int count)
{
	uint64_t mask = 0;

	for (unsigned int i = 0; i < count; i++)
		if (vmids[i] < 64U)
			mask |= UINT64_C(1) << vmids[i];
	return mask;
}

static inline bool fastrpc_invoke_allowed(bool kernel, bool attached,
					   uint32_t handle)
{
	return kernel || (attached && handle != FASTRPC_INIT_HANDLE);
}

/* Preserve the DSP result; only the unsupported-API sentinel is translated. */
static inline int32_t fastrpc_remote_status(int32_t result)
{
	if (result == FASTRPC_DSP_UNSUPPORTED_API)
		return -EOPNOTSUPP;
	return result;
}

/* Convert a remote status to a local errno; positive values are not errno. */
static inline int fastrpc_remote_errno(int32_t status)
{
	if (!status)
		return 0;
	if (status < 0 && status != INT32_MIN)
		return -status;
	return EIO;
}

/* A positive DSP result is an ioctl value; a negative one is an errno. */
static inline int fastrpc_remote_result(int32_t status, intn_t *result)
{
	if (status > 0) {
		if (result)
			*result = status;
		return 0;
	}
	return fastrpc_remote_errno(status);
}

/* A user range must lie in the user half and must not wrap around. */
static inline bool fastrpc_user_range_valid(uint64_t address, uint64_t length)
{
	if (!length)
		return false;
	if (address < (uint64_t)VIRT_USER_START)
		return false;
	if (address > (uint64_t)VIRT_USER_END - 1U)
		return false;
	return length - 1U <= (uint64_t)VIRT_USER_END - 1U - address;
}

/* Overflow-safe element count to byte size, for arrays copied from user. */
static inline bool fastrpc_user_array_size(uint32_t count, size_t element,
					   size_t *size)
{
	if (!element || !size)
		return false;
	if (count > SIZE_MAX / element)
		return false;
	*size = (size_t)count * element;
	return true;
}

/* Invoke buffers are inline user memory until the DSP fd ABI is supported. */
static inline int fastrpc_user_buffer_check(uint64_t address, uint64_t length,
					    int32_t fd)
{
	if (fd != -1)
		return ENOTSUP;
	if (!length)
		return 0;
	if (length > FASTRPC_MAX_BUFFER_SIZE)
		return E2BIG;
	return fastrpc_user_range_valid(address, length) ? 0 : EFAULT;
}

static inline bool fastrpc_capability_reserved_zero(
	const struct fastrpc_ioctl_capability *capability)
{
	if (!capability || capability->unused)
		return false;
	for (size_t i = 0; i < ARRAY_SIZE(capability->reserved); i++)
		if (capability->reserved[i])
			return false;
	return true;
}

/* Only the ioctls this transport implements are exposed to userspace. */
static inline bool fastrpc_ioctl_supported(uint64_t command)
{
	switch (command) {
	case FASTRPC_IOCTL_ALLOC_DMA_BUFF:
	case FASTRPC_IOCTL_FREE_DMA_BUFF:
	case FASTRPC_IOCTL_INVOKE:
	case FASTRPC_IOCTL_INIT_ATTACH:
	case FASTRPC_IOCTL_INIT_ATTACH_SNS:
	case FASTRPC_IOCTL_GET_DSP_INFO:
		return true;
	default:
		return false;
	}
}

/* Secure channels use Linux's root-only misc-device permissions. */
static inline uint32_t fastrpc_device_mode(bool secure)
{
	return secure ? 0600 : 0666;
}

static inline int fastrpc_dsp_info_lengths(uint32_t entries,
					    uint32_t *input_value,
					    uint32_t *input_length,
					    uint32_t *output_length)
{
	if (!input_value || !input_length || !output_length || entries < 2U ||
	    entries > FASTRPC_MAX_DSP_ATTRIBUTES)
		return EINVAL;
	*input_value = entries - 1U;
	*input_length = sizeof(uint32_t);
	*output_length = (entries - 1U) * sizeof(uint32_t);
	return 0;
}

extern int fastrpc_select_domain(const union of_node *node,
				 struct fastrpc_domain_desc *description);
extern bool fastrpc_channel_match(const union of_node *node,
				  const char *name);
extern int fastrpc_select_iommu_node(const union of_node *node,
				     fastrpc_domain domain,
				     union of_node *iommu_node);
extern int fastrpc_direct_config_parse(const union of_node *node,
				       fastrpc_direct_config *config);
extern int fastrpc_select_direct_config(const union of_node *node,
					fastrpc_domain domain,
					fastrpc_direct_config *config);
extern int fastrpc_protocol_layout_init(fastrpc_protocol_layout *layout,
					void *payload,
					size_t capacity,
					uint32_t scalars,
					size_t page_count);
extern int fastrpc_protocol_populate(fastrpc_protocol_layout *layout,
				     uint32_t scalars,
				     const fastrpc_protocol_buffer *buffers,
				     size_t count,
				     const uint64_t *page_addresses,
				     size_t page_count);
extern int fastrpc_protocol_response(uint64_t expected_context,
				     const void *data,
				     size_t length,
				     int32_t *remote_result);

#endif
