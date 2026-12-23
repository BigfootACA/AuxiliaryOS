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
#include <kernel/core/fdt.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/log.h>
#include <kernel/core/of.h>
#include <kernel/core/spinlock.h>
#include <kernel/fs/filesystem.h>
#include <kernel/mm/vma.h>
#include <kernel/mm/fault.h>
#include <kernel/mm/memory.h>
#include <kernel/fs/devtmpfs.h>
#include <kernel/fs/device-groups.h>
#include <kernel/mm/cache.h>
#include <kernel/mm/genalloc.h>
#include <kernel/mm/shmem.h>
#include <kernel/remoteproc/rpmsg.h>
#include <kernel/soc/dma.h>
#include <kernel/soc/iommu.h>
#include <kernel/soc/qcom/fastrpc.h>
#include <kernel/soc/qcom/scm.h>
#include <kernel/task/fd.h>
#include <kernel/task/sync.h>
#include <kernel/task/task.h>
#include <kernel/task/workqueue.h>
#include <kernel/time/timer.h>
#include <kernel/uapi/fastrpc.h>
#include <platform.h>

#define FASTRPC_CHAR_MAJOR 246U
#define FASTRPC_TIMEOUT_MS 10000U
#define FASTRPC_REAP_GRACE_MS (2U * FASTRPC_TIMEOUT_MS)
#define FASTRPC_MAX_DMA_BUFFS 64U
#define FASTRPC_MAX_TIMED_OUT_CONTEXTS 32U
typedef struct fastrpc_channel fastrpc_channel;
typedef struct fastrpc_user fastrpc_user;
typedef struct fastrpc_context fastrpc_context;
typedef struct fastrpc_buffer_map fastrpc_buffer_map;

static spinlock fastrpc_lock = spinlock_initiator;
static fastrpc_channel *fastrpc_channels;
static fastrpc_channel *fastrpc_orphans;
static fastrpc_user *fastrpc_users;
static unsigned int fastrpc_dma_scan_generation;

static void fastrpc_channel_put(fastrpc_channel *channel);
static int fastrpc_pool_free(fastrpc_channel *channel);
static bool fastrpc_user_get(fastrpc_user *user);
static void fastrpc_user_put(fastrpc_user *user);
static void fastrpc_user_publish(fastrpc_user *user);
static void fastrpc_context_reap(work_struct *work);
static void fastrpc_context_destroy(fastrpc_context *context);
static void fastrpc_channel_unpublish(fastrpc_channel *channel);
static void fastrpc_channel_orphan(fastrpc_channel *channel);
static void fastrpc_orphan_reap(void);
static int fastrpc_unregister_devfs(fastrpc_channel *channel);
static void fastrpc_rpmsg_remove(rpmsg_device *rpdev);
static void fastrpc_context_unquarantine_locked(fastrpc_context *context);
static void fastrpc_context_quarantine(fastrpc_context *context);
static void fastrpc_dma_table_teardown(fd_table *table);
static int fastrpc_device_open(file *fo, void *data);
static int fastrpc_device_close(file *fo);
static void (*fastrpc_test_channel_put_hook)(fastrpc_channel *channel);
static unsigned int fastrpc_test_release_count;
static void (*fastrpc_test_open_hook)(fastrpc_channel *channel);
static bool fastrpc_test_open_alloc_failure;

struct fastrpc_buffer_map {
	uint64_t user;
	size_t length;
	size_t offset;
	bool input;
};

struct fastrpc_dma_entry {
	fd_table *table;
	file *file;
	int fd;
};

static void fastrpc_dma_entry_init(struct fastrpc_dma_entry *entry,
					   fd_table *table, file *file, int fd)
{
	/* The table identifies the descriptor owner but must not keep it alive. */
	entry->table = table;
	entry->file = file_ref(file);
	entry->fd = fd;
}

static void fastrpc_dma_entry_release(struct fastrpc_dma_entry *entry)
{
	if (!entry)
		return;
	file_unref(entry->file);
	memzero(entry, sizeof(*entry));
}

struct fastrpc_context {
	fastrpc_channel *channel;
	fastrpc_user *user;
	fastrpc_buffer_map *buffers;
	uint64_t *pages;
	void *payload;
	dma_addr_t payload_dma;
	size_t payload_size;
	size_t payload_allocation;
	size_t nscalars;
	uint64_t id;
	completion done;
	delayed_work reaper;
	int32_t remote_result;
	bool completed;
	bool timed_out;
	bool dying;
	bool payload_pool;
	bool quarantined;
	fastrpc_context *next_quarantine;
};

struct fastrpc_pool {
	gen_pool *gen;
	qcom_scm_vmperm permissions[FASTRPC_MAX_VMIDS];
	void *alloc_cpu;
	dma_addr_t alloc_dma;
	void *cpu;
	dma_addr_t dma;
	uint64_t assigned_owners;
	size_t allocation;
	size_t size;
	unsigned int vmcount;
	bool assigned;
	bool fixed;
};

struct fastrpc_channel {
	rpmsg_device *rpdev;
	device *dev;
	fastrpc_domain_desc domain;
	char node_name[48];
	mutex tx_lock;
	spinlock lock;
	struct fastrpc_pool pool;
	struct fastrpc_context *contexts[FASTRPC_CTX_MAX];
	fastrpc_context *quarantine;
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
	bool orphan;
	bool release_claimed;
	fastrpc_channel *orphan_next;
	unsigned int timed_out;
};

struct fastrpc_user {
	fastrpc_channel *channel;
	mutex dma_lock;
	struct fastrpc_dma_entry dma[FASTRPC_MAX_DMA_BUFFS];
	size_t dma_count;
	unsigned int refs;
	int32_t client_id;
	unsigned int process_domain;
	bool attached;
	bool closing;
	bool released;
	bool listed;
	fastrpc_user *next_global;
	unsigned int dma_scan;
};

static bool fastrpc_dma_entry_stale(const struct fastrpc_dma_entry *entry,
				    fd_table *table, file *current)
{
	if (entry->table != table)
		return false;
	return current != entry->file;
}

/* Drop the entries whose descriptor the table no longer holds. */
static void fastrpc_dma_table_teardown(fd_table *table)
{
	uint64_t flags;
	unsigned int generation;

	if (!table)
		return;
	flags = spinlock_lock_irqsave(&fastrpc_lock);
	if (++fastrpc_dma_scan_generation == 0)
		fastrpc_dma_scan_generation = 1;
	generation = fastrpc_dma_scan_generation;
	spinlock_unlock_irqrestore(&fastrpc_lock, flags);
	for (;;) {
		fastrpc_user *user = NULL;

		flags = spinlock_lock_irqsave(&fastrpc_lock);
		for (fastrpc_user *at = fastrpc_users; at; at = at->next_global)
			if (at->dma_scan != generation) {
				at->dma_scan = generation;
				if (fastrpc_user_get(at)) {
					user = at;
					break;
				}
			}
		spinlock_unlock_irqrestore(&fastrpc_lock, flags);
		if (!user)
			break;
		(void)mutex_lock_uninterruptible(&user->dma_lock);
		for (size_t i = 0; i < user->dma_count;) {
			file *current = NULL;

			if (user->dma[i].table == table) {
				/* Only compared: the entry keeps its own file alive. */
				spinlock_lock(&table->lock);
				current = table->fds[user->dma[i].fd].f;
				spinlock_unlock(&table->lock);
			}
			if (!fastrpc_dma_entry_stale(&user->dma[i], table, current)) {
				i++;
				continue;
			}
			fastrpc_dma_entry_release(&user->dma[i]);
			user->dma_count--;
			memmove(&user->dma[i], &user->dma[i + 1],
				(user->dma_count - i) * sizeof(user->dma[0]));
		}
		mutex_unlock(&user->dma_lock);
		fastrpc_user_put(user);
	}
}

int fastrpc_test_dma_table_ownership(void)
{
	fd_table *owner = fdtable_new();
	fd_table *other = owner ? fdtable_clone(owner) : NULL;
	file *buffer = file_new();
	fastrpc_channel *channel = zalloc(sizeof(*channel));
	fastrpc_user *user = zalloc(sizeof(*user));
	bool published = false;
	int r = EIO;

	if (owner && other && buffer && channel && user) {
		channel->lock = (spinlock)spinlock_initiator;
		channel->refs = 1;
		user->channel = channel;
		user->refs = 1;
		mutex_init(&user->dma_lock, "qcom-fastrpc-dma-test");
		fastrpc_user_publish(user);
		published = true;
		fastrpc_dma_entry_init(&user->dma[0], owner, buffer, 7);
		user->dma_count = 1;
		if (owner->refcnt == 1 &&
		    !fastrpc_dma_entry_stale(&user->dma[0], other, NULL) &&
		    !fdtable_register_teardown_hook(fastrpc_dma_table_teardown)) {
			fdtable_unref(owner);
			owner = NULL;
			if (!user->dma_count)
				r = 0;
		}
	}
	if (published) {
		while (user->dma_count)
			fastrpc_dma_entry_release(&user->dma[--user->dma_count]);
		fastrpc_user_put(user);
	} else {
		free(user);
		free(channel);
	}
	if (buffer)
		file_unref(buffer);
	if (other)
		fdtable_unref(other);
	if (owner)
		fdtable_unref(owner);
	return r;
}

int fastrpc_test_dma_table_exec(void)
{
	fd_table *table = fdtable_new();
	file *buffer = file_new();
	fastrpc_channel *channel = zalloc(sizeof(*channel));
	fastrpc_user *user = zalloc(sizeof(*user));
	bool published = false;
	int r = EIO;

	if (table && buffer && channel && user) {
		channel->lock = (spinlock)spinlock_initiator;
		channel->refs = 1;
		user->channel = channel;
		user->refs = 1;
		mutex_init(&user->dma_lock, "qcom-fastrpc-dma-exec");
		fastrpc_user_publish(user);
		published = true;
		for (int fd = 7; fd < 9; fd++) {
			table->fds[fd].f = file_ref(buffer);
			file_fd_ref(buffer);
			fastrpc_dma_entry_init(&user->dma[user->dma_count++],
					       table, buffer, fd);
		}
		table->fds[7].flags = FD_CLOEXEC;
		if (!fdtable_register_teardown_hook(fastrpc_dma_table_teardown)) {
			fdtable_close_exec(table);
			if (user->dma_count == 1 && user->dma[0].fd == 8 &&
			    !table->fds[7].f && table->fds[8].f == buffer)
				r = 0;
		}
	}
	if (table)
		fdtable_unref(table);
	if (published) {
		if (user->dma_count)
			r = EIO;
		while (user->dma_count)
			fastrpc_dma_entry_release(&user->dma[--user->dma_count]);
		fastrpc_user_put(user);
	} else {
		free(user);
		free(channel);
	}
	if (buffer)
		file_unref(buffer);
	return r;
}

static unsigned int fastrpc_test_devfs_busy_seen;
static void *fastrpc_test_devfs_open_data;

static int fastrpc_test_devfs_open(file *fo, void *data)
{
	(void)fo;
	fastrpc_test_devfs_open_data = data;
	return 0;
}

static const file_operations fastrpc_test_devfs_ops = {
	.open = fastrpc_test_devfs_open,
};

struct fastrpc_devfs_busy_release {
	const char *name;
	dev_t devt;
	char owner;
	int result;
};

static int fastrpc_test_devfs_busy_worker(void *arg)
{
	struct fastrpc_devfs_busy_release *release = arg;

	task_msleep(10);
	release->result = devfs_cancel_unregister(
		release->name, FILE_CHAR, release->devt, &release->owner);
	return release->result;
}

int fastrpc_test_remove_devfs_busy(void)
{
	const char *name = "fastrpc-selftest-busy";
	const dev_t devt = makedev(FASTRPC_CHAR_MAJOR, 255);
	struct fastrpc_devfs_busy_release release = {
		.name = name,
		.devt = devt,
		.result = EIO,
	};
	fastrpc_channel *channel = zalloc(sizeof(*channel));
	fastrpc_channel *terminal = zalloc(sizeof(*terminal));
	task *worker = NULL;
	bool worker_started = false;
	int worker_result = EIO;
	int r;
	if (!channel || !terminal) {
		free(terminal);
		free(channel);
		return ENOMEM;
	}
	r = devfs_register(name, FILE_CHAR, devt, 0400,
			   &fastrpc_test_devfs_ops, NULL);
	if (r) {
		free(terminal);
		free(channel);
		return r;
	}
	r = devfs_reserve_unregister(name, FILE_CHAR, devt, &release.owner);
	if (r)
		goto unregister;
	worker = task_create_kernel_ex("fastrpc-devfs-busy",
		fastrpc_test_devfs_busy_worker, &release,
		TASK_PRIORITY_DEFAULT, false);
	if (!worker) {
		r = EIO;
		goto unregister;
	}
	if (task_start(worker)) {
		task_free(worker);
		worker = NULL;
		r = EIO;
		goto unregister;
	}
	worker_started = true;
	strlcpy(channel->node_name, name, sizeof(channel->node_name));
	channel->devt = devt;
	channel->devfs_registered = true;
	fastrpc_test_devfs_busy_seen = 0;
	r = fastrpc_unregister_devfs(channel);
	if (task_join(worker, &worker_result) || release.result ||
	    !fastrpc_test_devfs_busy_seen || r || channel->devfs_registered)
		r = EIO;
	worker = NULL;
unregister:
	if (worker_started && worker)
		(void)task_join(worker, &worker_result);
	else if (worker)
		task_free(worker);
	if (release.result)
		(void)devfs_cancel_unregister(name, FILE_CHAR, devt,
					      &release.owner);
	if (channel->devfs_registered &&
	    devfs_unregister(name, FILE_CHAR, devt) && !r)
		r = EIO;
	terminal->devfs_registered = true;
	terminal->node_name[0] = 'x';
	terminal->node_name[1] = 0;
	terminal->devt = makedev(FASTRPC_CHAR_MAJOR, 254);
	if (fastrpc_unregister_devfs(terminal) || terminal->devfs_registered)
		r = EIO;
	free(terminal);
	free(channel);
	return r;
}

static void fastrpc_channel_unpublish(fastrpc_channel *channel)
{
	uint64_t flags = spinlock_lock_irqsave(&fastrpc_lock);

	for (fastrpc_channel **at = &fastrpc_channels; *at;
	     at = &(*at)->next)
		if (*at == channel) {
			*at = channel->next;
			break;
		}
	spinlock_unlock_irqrestore(&fastrpc_lock, flags);
}

static void fastrpc_channel_orphan(fastrpc_channel *channel)
{
	uint64_t flags, channel_flags;

	if (!channel)
		return;
	flags = spinlock_lock_irqsave(&fastrpc_lock);
	channel_flags = spinlock_lock_irqsave(&channel->lock);
	channel->removing = true;
	channel->rpdev = NULL;
	if (!channel->orphan) {
		channel->refs++;
		channel->orphan = true;
		channel->orphan_next = fastrpc_orphans;
		fastrpc_orphans = channel;
	}
	spinlock_unlock_irqrestore(&channel->lock, channel_flags);
	spinlock_unlock_irqrestore(&fastrpc_lock, flags);
}

static void fastrpc_channel_get(fastrpc_channel *channel)
{
	uint64_t flags = spinlock_lock_irqsave(&channel->lock);

	channel->refs++;
	spinlock_unlock_irqrestore(&channel->lock, flags);
}

static bool fastrpc_user_get(fastrpc_user *user)
{
	uint64_t flags = spinlock_lock_irqsave(&user->channel->lock);
	bool got = !user->released && user->refs;

	if (got)
		user->refs++;
	spinlock_unlock_irqrestore(&user->channel->lock, flags);
	return got;
}

static void fastrpc_user_publish(fastrpc_user *user)
{
	uint64_t flags = spinlock_lock_irqsave(&fastrpc_lock);

	user->next_global = fastrpc_users;
	fastrpc_users = user;
	user->listed = true;
	spinlock_unlock_irqrestore(&fastrpc_lock, flags);
}

static void fastrpc_user_unpublish(fastrpc_user *user)
{
	uint64_t flags = spinlock_lock_irqsave(&fastrpc_lock);

	if (user->listed) {
		for (fastrpc_user **at = &fastrpc_users; *at;
		     at = &(*at)->next_global)
			if (*at == user) {
				*at = user->next_global;
				break;
			}
		user->next_global = NULL;
		user->listed = false;
	}
	spinlock_unlock_irqrestore(&fastrpc_lock, flags);
}

static bool fastrpc_user_pending_context(fastrpc_user *user)
{
	fastrpc_channel *channel = user->channel;
	uint64_t flags = spinlock_lock_irqsave(&channel->lock);
	bool pending = false;

	for (size_t i = 1; i < ARRAY_SIZE(channel->contexts); i++)
		if (channel->contexts[i] && !channel->contexts[i]->dying &&
		    channel->contexts[i]->user == user) {
			pending = true;
			break;
		}
	if (!pending)
		for (fastrpc_context *context = channel->quarantine; context;
		     context = context->next_quarantine)
			if (!context->dying && context->user == user) {
				pending = true;
				break;
			}
	spinlock_unlock_irqrestore(&channel->lock, flags);
	return pending;
}

static void fastrpc_user_put(fastrpc_user *user)
{
	fastrpc_channel *channel = user->channel;
	uint64_t flags = spinlock_lock_irqsave(&channel->lock);
	bool free_user = !--user->refs;

	if (free_user)
		user->released = true;

	spinlock_unlock_irqrestore(&channel->lock, flags);
	if (!free_user)
		return;
	fastrpc_user_unpublish(user);
	free(user);
	fastrpc_channel_put(channel);
}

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
		current = of_parent_offset(tree, current);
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

static int fastrpc_cells_read(const fdt32_t *cells, unsigned int count,
			      uint64_t *value)
{
	if (!cells || !value || !count || count > 2U)
		return EINVAL;
	*value = 0;
	for (unsigned int i = 0; i < count; i++) {
		if (*value > UINT64_MAX >> 32)
			return EOVERFLOW;
		*value = (*value << 32) | fdt32_to_cpu(cells[i]);
	}
	return 0;
}

static int fastrpc_region_parse(const of_node *region,
				fastrpc_direct_config *config)
{
	const fdt32_t *property, *ranges;
	uint64_t base, length, start, end;
	fdt tree;
	int parent, address_cells, size_cells, property_length, ranges_length;
	int r;

	tree = of_node_get_fdt((of_node *)region);
	if (!tree)
		return ENOENT;
	parent = of_parent_offset(tree, region->node);
	if (parent < 0)
		return EINVAL;
	address_cells = fdt_get_address_cells(tree, parent);
	size_cells = fdt_get_size_cells(tree, parent);
	if (address_cells < 1 || address_cells > 2 || size_cells < 1 ||
	    size_cells > 2)
		return EINVAL;
	config->alignment = PAGE_SIZE;
	property = fdt_getprop(tree, region->node, "alignment",
			       &property_length);
	if (property) {
		if (property_length != size_cells * (int)sizeof(fdt32_t))
			return EINVAL;
		r = fastrpc_cells_read(property, (unsigned int)size_cells,
				       &length);
		if (r)
			return r;
		if (!length || length < PAGE_SIZE ||
		    (length & (length - 1U)) || length > SIZE_MAX)
			return ERANGE;
		config->alignment = (size_t)length;
	} else if (property_length != -FDT_ERR_NOTFOUND)
		return EINVAL;
	property = fdt_getprop(tree, region->node, "reg", &property_length);
	if (property) {
		if (property_length !=
		    (address_cells + size_cells) * (int)sizeof(fdt32_t))
			return EINVAL;
		r = fastrpc_cells_read(property, (unsigned int)address_cells,
				       &base);
		if (r)
			return r;
		r = fastrpc_cells_read(property + address_cells,
				       (unsigned int)size_cells, &length);
		if (r)
			return r;
		config->region_fixed = true;
		config->alloc_start = base;
		if (!length || base > UINT64_MAX - length)
			return ERANGE;
		config->alloc_end = base + length;
	} else {
		if (property_length != -FDT_ERR_NOTFOUND)
			return EINVAL;
		property = fdt_getprop(tree, region->node, "size",
				       &property_length);
		if (!property ||
		    property_length != size_cells * (int)sizeof(fdt32_t))
			return EINVAL;
		r = fastrpc_cells_read(property, (unsigned int)size_cells,
				       &length);
		if (r)
			return r;
		if (!length || length > SIZE_MAX)
			return ERANGE;
		config->alloc_start = 0;
		config->alloc_end = UINT64_MAX;
		ranges = fdt_getprop(tree, region->node, "alloc-ranges",
				     &ranges_length);
		if (ranges) {
			int item = (address_cells + size_cells) * (int)sizeof(fdt32_t);
			bool found = false;

			if (!ranges_length || ranges_length % item)
				return EINVAL;
			for (int offset = 0; offset < ranges_length;
			     offset += item) {
				r = fastrpc_cells_read(
				    ranges + offset / (int)sizeof(fdt32_t),
				    (unsigned int)address_cells, &base);
				if (r)
					return r;
				r = fastrpc_cells_read(
				    ranges + offset / (int)sizeof(fdt32_t) +
					address_cells,
				    (unsigned int)size_cells, &end);
				if (r)
					return r;
				if (!end || base > UINT64_MAX - end)
					return ERANGE;
				start = base;
				if (start & (config->alignment - 1U)) {
					if (config->alignment - 1U >
					    UINT64_MAX - start)
						continue;
					start += config->alignment - 1U;
					start &= ~(uint64_t)(config->alignment - 1U);
				}
				end += base;
				if (start > end || length > end - start)
					continue;
				config->alloc_start = start;
				config->alloc_end = end;
				found = true;
				break;
			}
			if (!found)
				return ENOSPC;
		} else if (ranges_length != -FDT_ERR_NOTFOUND)
			return EINVAL;
	}
	if (!length || length & (PAGE_SIZE - 1U) ||
	    length > SIZE_MAX || length > config->alloc_end - config->alloc_start)
		return ERANGE;
	config->region_size = (size_t)length;
	return 0;
}

static int fastrpc_config_vmids_parse(const of_node *node,
				      fastrpc_direct_config *config)
{
	int count;

	count = of_count_u32((of_node *)node, "qcom,vmids");
	if (count > 0) {
		if (count > (int)FASTRPC_MAX_VMIDS)
			return E2BIG;
		for (int i = 0; i < count; i++) {
			if (of_read_u32_index((of_node *)node, "qcom,vmids",
					      i, &config->vmids[i]))
				return EINVAL;
			if (config->vmids[i] >= 64U)
				return ERANGE;
			for (int j = 0; j < i; j++)
				if (config->vmids[j] == config->vmids[i])
					return EINVAL;
		}
		config->vmcount = (unsigned int)count;
	} else if (count != -FDT_ERR_NOTFOUND)
		return EINVAL;
	return 0;
}

/*
 * RPMsg may announce its channel after the one-shot reusable-memory
 * scan. Claim the region while the DT is available, before that scan.
 * The transport still validates the provider when it binds.
 */
static void fastrpc_claim_boot_regions(void)
{
	fdt tree = fdt_address;
	int node = -1;

	if (!tree)
		return;
	while ((node = fdt_next_node(tree, node, NULL)) >= 0) {
		of_node provider = { .fdt = &tree, .node = node };
		of_phandle_args args;

		if (fdt_node_check_compatible(tree, node, "qcom,msm-adsprpc-mem-region") &&
		    fdt_node_check_compatible(tree, node, "qcom,fastrpc"))
			continue;
		if (!fdt_is_enabled(tree, node) ||
		    of_parse_phandle_with_fixed_args(&provider, "memory-region", 0, 0, &args))
			continue;
		if (of_reserved_memory_claim(&args.node))
			log_warn("FastRPC failed to reserve the boot memory pool");
	}
}
REGISTER_TASK_INIT(fastrpc_claim_boot_regions);

static int fastrpc_config_region_parse(const of_node *node,
				       fastrpc_direct_config *config)
{
	of_phandle_args args;
	fdt tree;
	int length = 0;
	int r;

	tree = of_node_get_fdt((of_node *)node);
	if (!tree)
		return ENOENT;
	if (!fdt_getprop(tree, node->node, "memory-region", &length))
		return ENOENT;
	if (length <= 0 ||
	    of_parse_phandle_with_fixed_args(
		(of_node *)node, "memory-region", 0, 0, &args))
		return EINVAL;
	r = of_reserved_memory_claim(&args.node);
	if (r)
		return r;
	r = fastrpc_region_parse(&args.node, config);
	if (r)
		return r;
	config->region = args.node;
	config->has_region = true;
	return 0;
}

int fastrpc_direct_config_parse(const of_node *node,
				fastrpc_direct_config *config)
{
	int r;

	if (unlikely(!config))
		RET(EINVAL);
	memzero(config, sizeof(*config));
	if (!node)
		return ENOENT;
	if (!of_node_get_fdt((of_node *)node))
		return ENOENT;
	r = fastrpc_config_vmids_parse(node, config);
	if (r)
		return r;
	r = fastrpc_config_region_parse(node, config);
	if (r == ENOENT)
		return config->vmcount ? 0 : ENOENT;
	return r;
}

static bool fastrpc_is_compatible(fdt tree, int node, const char *expected);

static bool fastrpc_config_domain_matches(fdt tree, int node,
					  fastrpc_domain domain)
{
	of_node candidate = {
	    .fdt = &tree, .node = node};
	fastrpc_domain_desc description;

	return fdt_is_enabled(tree, node) &&
	       fastrpc_is_compatible(tree, node, "qcom,fastrpc") &&
	       !fastrpc_select_domain(&candidate, &description) &&
	       description.domain == domain;
}

static int fastrpc_child_config_parse(fdt tree, int parent,
				      fastrpc_domain domain,
				      fastrpc_direct_config *config)
{
	for (int child = fdt_first_subnode(tree, parent); child >= 0;
	     child = fdt_next_subnode(tree, child)) {
		of_node node = {
		    .fdt = &tree, .node = child};
		int r;

		if (!fastrpc_config_domain_matches(tree, child, domain))
			continue;
		r = fastrpc_direct_config_parse(&node, config);
		if (!r)
			return 0;
		if (r != ENOENT)
			return r;
	}
	return ENOENT;
}

static int fastrpc_vendor_config_parse(fdt tree,
				       fastrpc_direct_config *config)
{
	for (int node = fdt_next_node(tree, -1, NULL); node >= 0;
	     node = fdt_next_node(tree, node, NULL)) {
		of_node provider = {
		    .fdt = &tree, .node = node};
		int r;

		if (!fdt_is_enabled(tree, node) ||
		    !fastrpc_is_compatible(
			tree, node, "qcom,msm-adsprpc-mem-region"))
			continue;
		memzero(config, sizeof(*config));
		r = fastrpc_config_vmids_parse(&provider, config);
		if (r)
			return r;
		/* The vendor provider shares its ADSP pool with the DSP VMs. */
		if (!config->vmcount &&
		    !of_read_bool(&provider, "restrict-access")) {
			config->vmids[0] = QCOM_SCM_VMID_HLOS;
			config->vmids[1] = QCOM_SCM_VMID_MSS_MSA;
			config->vmids[2] = QCOM_SCM_VMID_SSC_Q6;
			config->vmids[3] = QCOM_SCM_VMID_ADSP_Q6;
			config->vmcount = 4;
		}
		r = fastrpc_config_region_parse(&provider, config);
		if (!r)
			return 0;
		if (r != ENOENT)
			return r;
	}
	return ENOENT;
}

int fastrpc_select_direct_config(const of_node *node, fastrpc_domain domain,
				 fastrpc_direct_config *config)
{
	fdt tree;
	int current;
	int r;

	if (unlikely(!config))
		RET(EINVAL);
	memzero(config, sizeof(*config));
	if (!node)
		return ENOENT;
	tree = of_node_get_fdt((of_node *)node);
	if (!tree)
		return ENOENT;
	r = fastrpc_direct_config_parse(node, config);
	if (r != ENOENT)
		return r;
	current = node->node;
	for (unsigned int depth = 0; current >= 0 && depth < 8; depth++) {
		r = fastrpc_child_config_parse(tree, current, domain, config);
		if (r != ENOENT)
			return r;
		current = of_parent_offset(tree, current);
	}
	return fastrpc_vendor_config_parse(tree, config);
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
		current = of_parent_offset(tree, current);
	}
	return ENOENT;
}

static size_t fastrpc_align(size_t value, size_t alignment)
{
	return (value + alignment - 1U) & ~(alignment - 1U);
}

static int fastrpc_pool_allocation(const fastrpc_direct_config *config,
					   size_t *allocation)
{
	if (!config || !allocation)
		return EINVAL;
	if (config->region_fixed) {
		if (config->alloc_end < config->alloc_start ||
		    config->region_size > config->alloc_end - config->alloc_start)
			return ERANGE;
		*allocation = config->region_size;
		return 0;
	}
	if (config->alignment > SIZE_MAX - config->region_size)
		return EOVERFLOW;
	*allocation = config->region_size + config->alignment - 1U;
	if (*allocation < config->region_size ||
	    *allocation > config->alloc_end - config->alloc_start)
		return ERANGE;
	return 0;
}

static bool fastrpc_test_pool_restore_forced;
static bool fastrpc_test_pool_restore_success;
static int fastrpc_test_pool_restore_error;

int fastrpc_test_pool_release_failure(void)
{
	fastrpc_channel *channel = zalloc(sizeof(*channel));
	void *pool_cpu = NULL;
	dma_addr_t pool_dma = 0;
	bool retained;
	int r = EIO;

	if (!channel)
		return ENOMEM;
	channel->lock = (spinlock)spinlock_initiator;
	channel->refs = 1;
	channel->pool.gen = gen_pool_create(0, -1);
	if (!channel->pool.gen)
		goto out;
	pool_cpu = dma_alloc_coherent(NULL, PAGE_SIZE, &pool_dma);
	if (!pool_cpu || gen_pool_add_virt(channel->pool.gen,
			(uintptr_t)pool_cpu, pool_dma, PAGE_SIZE, -1))
		goto out;
	channel->pool.alloc_cpu = pool_cpu;
	channel->pool.alloc_dma = pool_dma;
	channel->pool.cpu = pool_cpu;
	channel->pool.dma = pool_dma;
	channel->pool.allocation = PAGE_SIZE;
	channel->pool.size = PAGE_SIZE;
	channel->pool.vmcount = 1;
	channel->pool.assigned = true;
	channel->pool.assigned_owners = UINT64_C(1) << QCOM_SCM_VMID_HLOS;
	fastrpc_test_pool_restore_forced = true;
	fastrpc_test_pool_restore_success = true;
	fastrpc_test_pool_restore_error = EIO;
	fastrpc_channel_put(channel);
	retained = channel->pool.assigned && channel->pool.alloc_cpu;
	fastrpc_test_pool_restore_error = 0;
	if (!retained)
		goto out;
	/* Retry through the production put path so the orphan list is drained. */
	fastrpc_channel_put(channel);
	channel = NULL;
	r = 0;
out:
	fastrpc_test_pool_restore_forced = false;
	fastrpc_test_pool_restore_success = false;
	fastrpc_test_pool_restore_error = 0;
	if (channel) {
		if (channel->pool.gen)
			(void)gen_pool_destroy(channel->pool.gen);
		if (channel->pool.alloc_cpu)
			dma_free_coherent(NULL, channel->pool.allocation,
				  channel->pool.alloc_cpu, channel->pool.alloc_dma);
		else if (pool_cpu)
			dma_free_coherent(NULL, PAGE_SIZE, pool_cpu, pool_dma);
		free(channel);
	}
	return r;
}

static void fastrpc_test_reap_during_put(fastrpc_channel *channel)
{
	(void)channel;
	fastrpc_orphan_reap();
}

static void fastrpc_test_note_channel_put(fastrpc_channel *channel)
{
	(void)channel;
}

static void fastrpc_test_open_remove(fastrpc_channel *channel)
{
	fastrpc_rpmsg_remove(channel->rpdev);
}

int fastrpc_test_orphan_release_race(void)
{
	fastrpc_channel *channel = zalloc(sizeof(*channel));
	int r;

	if (!channel)
		return ENOMEM;
	channel->lock = (spinlock)spinlock_initiator;
	channel->refs = 1;
	fastrpc_channel_orphan(channel);
	fastrpc_test_release_count = 0;
	fastrpc_test_channel_put_hook = fastrpc_test_reap_during_put;
	fastrpc_channel_put(channel);
	fastrpc_test_channel_put_hook = NULL;
	r = fastrpc_test_release_count == 1 ? 0 : EIO;
	return r;
}

int fastrpc_test_open_release_race(void)
{
	fastrpc_channel *channel = zalloc(sizeof(*channel));
	file node = {0};
	rpmsg_device *rpdev = (rpmsg_device *)(uintptr_t)1;
	int r;
	bool released;

	if (!channel)
		return ENOMEM;
	channel->lock = (spinlock)spinlock_initiator;
	mutex_init(&channel->tx_lock, "qcom-fastrpc-open-race");
	channel->refs = 1;
	channel->rpdev = rpdev;
	spinlock_lock(&fastrpc_lock);
	channel->next = fastrpc_channels;
	fastrpc_channels = channel;
	spinlock_unlock(&fastrpc_lock);
	fastrpc_test_release_count = 0;
	fastrpc_test_open_alloc_failure = true;
	fastrpc_test_open_hook = fastrpc_test_open_remove;
	fastrpc_test_channel_put_hook = fastrpc_test_note_channel_put;
	r = fastrpc_device_open(&node, channel);
	fastrpc_test_open_hook = NULL;
	fastrpc_test_channel_put_hook = NULL;
	released = fastrpc_test_release_count == 1;
	if (!released && !fastrpc_test_release_count) {
		fastrpc_test_channel_put_hook = fastrpc_test_note_channel_put;
		fastrpc_channel_put(channel);
		fastrpc_test_channel_put_hook = NULL;
	}
	if (r != ENOMEM || !released)
		return EIO;
	return 0;
}

int fastrpc_test_fixed_pool_allocation(void)
{
	const fastrpc_direct_config config = {
		.region_size = PAGE_SIZE,
		.alignment = PAGE_SIZE,
		.alloc_start = UINT64_C(0x90000000),
		.alloc_end = UINT64_C(0x90001000),
		.region_fixed = true,
	};
	size_t allocation;
	fastrpc_direct_config invalid = config;

	if (fastrpc_pool_allocation(&config, &allocation) ||
	    allocation != config.region_size)
		return EIO;
	invalid.alloc_start = UINT64_C(0x90200000);
	invalid.alloc_end = UINT64_C(0x90000000);
	return fastrpc_pool_allocation(&invalid, &allocation) == ERANGE ?
		0 : EIO;
}

static int fastrpc_pool_init(fastrpc_channel *channel,
			     const fastrpc_direct_config *config)
{
	dma_addr_t dma;
	size_t allocation, offset;
	memory_map_flags map_flags = {.num = MEM_FLAG_RW | MEM_FLAG_UNCACHED};
	int r;

	if (!config->has_region)
		return 0;
	r = fastrpc_pool_allocation(config, &allocation);
	if (r)
		return r;
	if (config->region_fixed) {
		if (config->alloc_start & (PAGE_SIZE - 1U))
			return ERANGE;
		channel->pool.cpu = vmap_phys(
			(uintn_t)config->alloc_start, config->region_size,
			MEM_RESERVED, map_flags);
		if (!channel->pool.cpu)
			return errno ?: ENOMEM;
		channel->pool.alloc_cpu = channel->pool.cpu;
		channel->pool.alloc_dma = config->alloc_start;
		channel->pool.dma = config->alloc_start;
		channel->pool.fixed = true;
	} else {
		channel->pool.cpu = dma_alloc_coherent(channel->dev, allocation, &dma);
		if (!channel->pool.cpu)
			return errno ?: ENOMEM;
		channel->pool.alloc_cpu = channel->pool.cpu;
		channel->pool.alloc_dma = dma;
		offset = fastrpc_align((size_t)dma, config->alignment) - (size_t)dma;
		if (dma > UINT64_MAX - offset) {
			r = ERANGE;
			goto fail_dma;
		}
		channel->pool.dma = dma + offset;
		channel->pool.cpu = (uint8_t *)channel->pool.alloc_cpu + offset;
		if (channel->pool.dma > UINT64_MAX - config->region_size ||
		    channel->pool.dma < config->alloc_start ||
		    channel->pool.dma + config->region_size > config->alloc_end) {
			dev_err(channel->dev,
				"FastRPC range 0x%llx not in [0x%llx, 0x%llx) align %zu",
				(unsigned long long)channel->pool.dma,
				(unsigned long long)config->alloc_start,
				(unsigned long long)config->alloc_end,
				config->alignment);
			r = ERANGE;
			goto fail_dma;
		}
	}
	channel->pool.gen = gen_pool_create(0, -1);
	if (!channel->pool.gen) {
		r = errno ?: ENOMEM;
		goto fail_dma;
	}
	r = gen_pool_add_virt(channel->pool.gen, (uintptr_t)channel->pool.cpu,
			      channel->pool.dma, config->region_size, -1);
	if (r)
		goto fail_pool;
	channel->pool.allocation = allocation;
	channel->pool.size = config->region_size;
	channel->pool.vmcount = config->vmcount;
	for (unsigned int i = 0; i < config->vmcount; i++) {
		channel->pool.permissions[i].vmid = config->vmids[i];
		channel->pool.permissions[i].perm = QCOM_SCM_PERM_RWX;
	}
	return 0;
fail_pool:
	(void)gen_pool_destroy(channel->pool.gen);
	channel->pool.gen = NULL;
fail_dma:
	if (channel->pool.fixed)
		vfree(channel->pool.alloc_cpu);
	else
		dma_free_coherent(channel->dev, allocation, channel->pool.alloc_cpu,
			  channel->pool.alloc_dma);
	channel->pool.cpu = NULL;
	channel->pool.alloc_cpu = NULL;
	return r;
}

static int fastrpc_pool_assign(fastrpc_channel *channel)
{
	uint64_t source = UINT64_C(1) << QCOM_SCM_VMID_HLOS;
	int r;

	if (channel->domain.domain != FASTRPC_DOMAIN_SDSP ||
	    !channel->pool.vmcount)
		return 0;
	if (!channel->pool.gen)
		return EINVAL;
	if (!qcom_scm_is_available())
		return EPROBE_DEFER;
	r = qcom_scm_assign_mem(channel->pool.dma, channel->pool.size, &source,
				channel->pool.permissions,
				channel->pool.vmcount);
	if (r)
		return r;
	channel->pool.assigned_owners = source;
	channel->pool.assigned = true;
	return 0;
}

static int fastrpc_pool_free(fastrpc_channel *channel)
{
	const qcom_scm_vmperm hlos = {
	    .vmid = QCOM_SCM_VMID_HLOS,
	    .perm = QCOM_SCM_PERM_RWX,
	};
	int r;

	if (channel->pool.gen) {
		r = gen_pool_destroy(channel->pool.gen);
		if (r) {
			dev_err(channel->dev,
				"cannot destroy FastRPC memory pool: %s",
				strerror(r));
			return r;
		}
		channel->pool.gen = NULL;
	}
	if (channel->pool.assigned) {
		uint64_t source = channel->pool.assigned_owners;

#ifdef CONFIG_FULL_SELFTEST
		if (fastrpc_test_pool_restore_forced) {
			r = fastrpc_test_pool_restore_error;
			fastrpc_test_pool_restore_forced = false;
		} else if (fastrpc_test_pool_restore_success)
			r = 0;
		else
#endif
			r = qcom_scm_assign_mem(channel->pool.dma,
					channel->pool.size,
					&source, &hlos, 1);
		if (r) {
			dev_err(channel->dev,
				"failed to restore FastRPC memory: %s",
				strerror(r));
			return r;
		}
		channel->pool.assigned = false;
	}
	if (channel->pool.alloc_cpu) {
		if (channel->pool.fixed)
			vfree(channel->pool.alloc_cpu);
		else
			dma_free_coherent(channel->dev, channel->pool.allocation,
				  channel->pool.alloc_cpu,
				  channel->pool.alloc_dma);
	}
	memzero(&channel->pool, sizeof(channel->pool));
	return 0;
}

static int fastrpc_channel_claim_release(fastrpc_channel *channel)
{
	uint64_t flags;

	if (!channel)
		return -1;
	flags = spinlock_lock_irqsave(&channel->lock);
	if (channel->refs) {
		spinlock_unlock_irqrestore(&channel->lock, flags);
		return 0;
	}
	if (channel->release_claimed) {
		spinlock_unlock_irqrestore(&channel->lock, flags);
		return -1;
	}
	channel->release_claimed = true;
	spinlock_unlock_irqrestore(&channel->lock, flags);
	return 1;
}

static int fastrpc_channel_release_owned(fastrpc_channel *channel)
{
	uint64_t flags;

	if (channel->devfs_registered && fastrpc_unregister_devfs(channel))
		goto retry;
	if (fastrpc_pool_free(channel))
		goto retry;
	if (channel->iommu_owned)
		(void)iommu_detach_device(channel->dev);
	flags = spinlock_lock_irqsave(&fastrpc_lock);
	for (fastrpc_channel **at = &fastrpc_orphans; *at;
	     at = &(*at)->orphan_next)
		if (*at == channel) {
			*at = channel->orphan_next;
			break;
		}
	channel->orphan_next = NULL;
	channel->orphan = false;
	spinlock_unlock_irqrestore(&fastrpc_lock, flags);
	if (fastrpc_test_channel_put_hook)
		fastrpc_test_release_count++;
	free(channel);
	return true;

retry:
	flags = spinlock_lock_irqsave(&channel->lock);
	channel->release_claimed = false;
	spinlock_unlock_irqrestore(&channel->lock, flags);
	fastrpc_channel_orphan(channel);
	return false;
}

static void fastrpc_orphan_reap(void)
{
	fastrpc_channel *channel;
	unsigned int count = 0;

	while (count++ < 64U) {
		uint64_t flags = spinlock_lock_irqsave(&fastrpc_lock);

		channel = fastrpc_orphans;
		if (channel) {
			fastrpc_orphans = channel->orphan_next;
			channel->orphan_next = NULL;
			channel->orphan = false;
		}
		spinlock_unlock_irqrestore(&fastrpc_lock, flags);
		if (!channel)
			return;
		/* The orphan-list reference keeps the channel alive until this put. */
		fastrpc_channel_put(channel);
	}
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
		     nscalars > FASTRPC_MAX_ARGS || page_count != nscalars))
		RET(EINVAL);
	if (nscalars > SIZE_MAX / (sizeof(fastrpc_remote_arg) +
				   sizeof(fastrpc_invoke_buf) +
				   sizeof(fastrpc_phy_page)))
		RET(EOVERFLOW);
	metadata = nscalars * (sizeof(fastrpc_remote_arg) +
			       sizeof(fastrpc_invoke_buf) +
			       sizeof(fastrpc_phy_page)) +
		   FASTRPC_MAX_FDLIST * sizeof(uint64_t) +
		   FASTRPC_MAX_CRCLIST * sizeof(uint32_t) + sizeof(uint32_t);
	if (metadata > SIZE_MAX - (FASTRPC_ALIGN - 1U) ||
	    fastrpc_align(metadata, FASTRPC_ALIGN) > capacity)
		return ENOSPC;
	memzero(layout, sizeof(*layout));
	layout->nscalars = nscalars;
	layout->page_count = nscalars;
	layout->metadata_size = metadata;
	layout->payload_size = fastrpc_align(metadata, FASTRPC_ALIGN);
	at = payload;
	layout->args = (fastrpc_remote_arg *)at;
	at += nscalars * sizeof(*layout->args);
	layout->invokes = (fastrpc_invoke_buf *)at;
	at += nscalars * sizeof(*layout->invokes);
	layout->pages = (fastrpc_phy_page *)at;
	at += nscalars * sizeof(*layout->pages);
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

		if (unlikely(buffer->length > SIZE_MAX - (PAGE_SIZE - 1U)))
			RET(EOVERFLOW);
		if (unlikely(buffer->length &&
			     (!buffer->remote_address || !page_addresses[i])))
			RET(EINVAL);
		layout->args[i].buf.pv = buffer->remote_address;
		layout->args[i].buf.length = buffer->length;
		layout->invokes[i].count = buffer->length ? 1U : 0U;
		layout->invokes[i].first_page = (uint32_t)i;
		layout->pages[i].address = page_addresses[i];
		layout->pages[i].size =
		    buffer->length ? round_up(buffer->length, PAGE_SIZE) : 0;
	}
	for (size_t i = count; i < layout->nscalars; i++) {
		layout->invokes[i].count = 0;
		layout->invokes[i].first_page = (uint32_t)i;
		layout->pages[i].address = page_addresses[i];
		layout->pages[i].size = 0;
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

static fastrpc_context *fastrpc_context_lookup_locked(
	fastrpc_channel *channel, uint64_t id)
{
	unsigned int slot = fastrpc_context_slot(id);
	fastrpc_context *context = NULL;

	if (slot < ARRAY_SIZE(channel->contexts))
		context = channel->contexts[slot];
	if (context && context->id == id)
		return context;
	for (context = channel->quarantine; context;
	     context = context->next_quarantine)
		if (context->id == id)
			return context;
	return NULL;
}

int fastrpc_test_late_response_lookup(void)
{
	fastrpc_channel *channel = zalloc(sizeof(*channel));
	fastrpc_context *old = zalloc(sizeof(*old));
	fastrpc_context *current = zalloc(sizeof(*current));
	fastrpc_context *found_old, *found_current;
	uint64_t flags;
	int r = 0;

	if (!channel || !old || !current) {
		free(current);
		free(old);
		free(channel);
		return ENOMEM;
	}
	channel->lock = (spinlock)spinlock_initiator;
	old->channel = channel;
	old->id = fastrpc_context_id(1, 1, 0);
	old->quarantined = true;
	channel->quarantine = old;
	channel->timed_out = 1;
	current->channel = channel;
	current->id = fastrpc_context_id(1, 2, 0);
	channel->contexts[1] = current;
	flags = spinlock_lock_irqsave(&channel->lock);
	found_old = fastrpc_context_lookup_locked(channel, old->id);
	found_current = fastrpc_context_lookup_locked(channel, current->id);
	spinlock_unlock_irqrestore(&channel->lock, flags);
	if (found_old != old || found_current != current)
		r = EIO;
	free(current);
	free(old);
	free(channel);
	return r;
}

static int fastrpc_response_callback(rpmsg_device *rpdev,
				     const void *data,
				     size_t length,
				     void *private,
				     uint32_t source)
{
	fastrpc_channel *channel;
	fastrpc_context *context = NULL;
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
	context = fastrpc_context_lookup_locked(channel, response->ctx);
	if (context && !context->completed) {
		r = fastrpc_protocol_response(context->id, data, length,
					     &remote_result);
		if (r)
			goto out;
		fastrpc_context_unquarantine_locked(context);
		context->remote_result = remote_result;
		context->completed = true;
		complete(&context->done);
		if (context->timed_out)
			schedule_delayed_work(&context->reaper, 0);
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
	if (context->user->closing ||
	    channel->timed_out >= FASTRPC_MAX_TIMED_OUT_CONTEXTS) {
		spinlock_unlock_irqrestore(&channel->lock, flags);
		return EBUSY;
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

static bool fastrpc_context_claim(fastrpc_context *context)
{
	fastrpc_channel *channel = context->channel;
	uint64_t flags = spinlock_lock_irqsave(&channel->lock);
	unsigned int slot = fastrpc_context_slot(context->id);

	if (context->dying) {
		spinlock_unlock_irqrestore(&channel->lock, flags);
		return false;
	}
	context->dying = true;
	if (slot < ARRAY_SIZE(channel->contexts) &&
	    channel->contexts[slot] == context)
		channel->contexts[slot] = NULL;
	spinlock_unlock_irqrestore(&channel->lock, flags);
	return true;
}

static void fastrpc_context_unquarantine_locked(fastrpc_context *context)
{
	fastrpc_channel *channel = context->channel;
	fastrpc_context **at;

	if (!context->quarantined)
		return;
	for (at = &channel->quarantine; *at; at = &(*at)->next_quarantine)
		if (*at == context) {
			*at = context->next_quarantine;
			break;
		}
	context->next_quarantine = NULL;
	context->quarantined = false;
	if (channel->timed_out)
		channel->timed_out--;
}

static void fastrpc_context_quarantine(fastrpc_context *context)
{
	fastrpc_channel *channel = context->channel;
	uint64_t flags = spinlock_lock_irqsave(&channel->lock);
	unsigned int slot = fastrpc_context_slot(context->id);

	if (!context->dying && !context->quarantined &&
	    slot < ARRAY_SIZE(channel->contexts) &&
	    channel->contexts[slot] == context) {
		channel->contexts[slot] = NULL;
		context->quarantined = true;
		channel->timed_out++;
		context->next_quarantine = channel->quarantine;
		channel->quarantine = context;
	}
	spinlock_unlock_irqrestore(&channel->lock, flags);
}

static void fastrpc_context_timeout(fastrpc_context *context)
{
	context->timed_out = true;
	fastrpc_context_quarantine(context);
}

static bool fastrpc_context_reap_ready(const fastrpc_context *context)
{
	return context && context->completed;
}

int fastrpc_test_timeout_retention(void)
{
	fastrpc_channel *channel = zalloc(sizeof(*channel));
	fastrpc_context *context = zalloc(sizeof(*context));
	fastrpc_user user = {0};
	uint64_t flags;
	bool pending = false;

	if (!channel || !context) {
		free(context);
		free(channel);
		return ENOMEM;
	}
	channel->lock = (spinlock)spinlock_initiator;
	mutex_init(&channel->tx_lock, "qcom-fastrpc-timeout");
	channel->refs = 2;
	context->channel = channel;
	user.channel = channel;
	user.refs = 2;
	context->user = &user;
	context->id = fastrpc_context_id(1, 1, 0);
	channel->contexts[1] = context;
	INIT_DELAYED_WORK(&context->reaper, fastrpc_context_reap);
	fastrpc_context_reap(&context->reaper.work);
	pending = delayed_work_pending(&context->reaper);
	(void)cancel_delayed_work_sync(&context->reaper);
	fastrpc_context_timeout(context);
	if (channel->contexts[1] || channel->quarantine != context ||
	    channel->timed_out != 1)
		pending = true;
	flags = spinlock_lock_irqsave(&channel->lock);
	fastrpc_context_unquarantine_locked(context);
	spinlock_unlock_irqrestore(&channel->lock, flags);
	if (channel->quarantine || channel->timed_out)
		pending = true;
	channel->refs = 1;
	fastrpc_context_destroy(context);
	fastrpc_channel_put(channel);
	return pending ? EIO : 0;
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
		dev_debug(channel->dev,
			 "%s has no compute IOMMU node; using direct mappings",
			 channel->domain.name);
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

/* Free a context that has already been claimed under channel->lock. */
static void fastrpc_context_destroy(fastrpc_context *context)
{
	fastrpc_user *user;
	uint64_t flags = spinlock_lock_irqsave(&context->channel->lock);

	fastrpc_context_unquarantine_locked(context);
	spinlock_unlock_irqrestore(&context->channel->lock, flags);

	(void)cancel_delayed_work_sync(&context->reaper);
	if (context->payload && context->payload_pool)
		(void)gen_pool_free(context->channel->pool.gen,
				    (uintptr_t)context->payload,
				    context->payload_allocation);
	else if (context->payload)
		dma_free_coherent(context->channel->dev,
				  context->payload_allocation,
				  context->payload,
				  context->payload_dma);
	free(context->pages);
	free(context->buffers);
	user = context->user;
	free(context);
	if (user)
		fastrpc_user_put(user);
}

static fastrpc_context *fastrpc_context_take_user(fastrpc_user *user)
{
	fastrpc_channel *channel = user->channel;
	uint64_t flags = spinlock_lock_irqsave(&channel->lock);

	for (size_t i = 1; i < ARRAY_SIZE(channel->contexts); i++) {
		fastrpc_context *context = channel->contexts[i];

		if (!context || context->dying || context->user != user)
			continue;
		context->dying = true;
		channel->contexts[i] = NULL;
		spinlock_unlock_irqrestore(&channel->lock, flags);
		return context;
	}
	for (fastrpc_context *context = channel->quarantine; context;
	     context = context->next_quarantine) {
		if (context->dying || context->user != user)
			continue;
		fastrpc_context_unquarantine_locked(context);
		context->dying = true;
		spinlock_unlock_irqrestore(&channel->lock, flags);
		return context;
	}
	spinlock_unlock_irqrestore(&channel->lock, flags);
	return NULL;
}

/* A successful DSP release makes every pending payload safe to drop. */
static void fastrpc_context_drop_user(fastrpc_user *user, bool dsp_released)
{
	fastrpc_context *context;

	if (!dsp_released)
		return;
	while ((context = fastrpc_context_take_user(user)) != NULL)
		fastrpc_context_destroy(context);
}

static void fastrpc_context_free(fastrpc_context *context)
{
	if (!context)
		return;
	if (!fastrpc_context_claim(context))
		return;
	fastrpc_context_destroy(context);
}

/* Take every live context out of the table before any of them is freed, so
 * a concurrent reaper cannot claim and free one twice during removal.
 */
static size_t fastrpc_context_drain(fastrpc_channel *channel,
	fastrpc_context **pending, size_t cap)
{
	size_t count = 0;
	uint64_t flags = spinlock_lock_irqsave(&channel->lock);

	for (size_t i = 1; i < ARRAY_SIZE(channel->contexts) && count < cap; i++) {
		fastrpc_context *context = channel->contexts[i];

		if (!context || context->dying)
			continue;
		context->dying = true;
		channel->contexts[i] = NULL;
		pending[count++] = context;
	}
	while (count < cap) {
		fastrpc_context *context;
		fastrpc_context **at;

		for (at = &channel->quarantine; *at; at = &(*at)->next_quarantine)
			if (!(*at)->dying)
				break;
		if (!*at)
			break;
		context = *at;

		fastrpc_context_unquarantine_locked(context);
		context->dying = true;
		pending[count++] = context;
	}
	spinlock_unlock_irqrestore(&channel->lock, flags);
	return count;
}

static void fastrpc_context_reap(work_struct *work)
{
	fastrpc_context *context = container_of(to_delayed_work(work),
						fastrpc_context, reaper);
	fastrpc_channel *channel = context->channel;

	fastrpc_channel_get(channel);
	(void)mutex_lock_uninterruptible(&channel->tx_lock);
	if (fastrpc_context_reap_ready(context))
		fastrpc_context_free(context);
	mutex_unlock(&channel->tx_lock);
	fastrpc_channel_put(channel);
}

/* Removal claims every context before any is freed: a reaper that then
 * loses the race must not free the same context a second time.
 */
int fastrpc_test_remove_drain(void)
{
	enum { DRAIN_CONTEXTS = FASTRPC_CTX_MAX + 1U };
	fastrpc_channel *channel = zalloc(sizeof(*channel));
	fastrpc_user *user = zalloc(sizeof(*user));
	fastrpc_context **all = calloc(DRAIN_CONTEXTS, sizeof(*all));
	fastrpc_context *pending[FASTRPC_CTX_MAX];
	fastrpc_context *dying = NULL;
	size_t count;
	bool drained_dying = false;
	int r = 0;

	if (!channel || !user || !all) {
		free(all);
		free(user);
		free(channel);
		return ENOMEM;
	}
	channel->lock = (spinlock)spinlock_initiator;
	mutex_init(&channel->tx_lock, "qcom-fastrpc-remove-drain");
	channel->refs = 2;
	user->channel = channel;
	user->refs = FASTRPC_CTX_MAX + 1U;
	mutex_init(&user->dma_lock, "qcom-fastrpc-remove-drain-dma");
	for (size_t i = 0; i < FASTRPC_CTX_MAX; i++) {
		fastrpc_context *context = zalloc(sizeof(*context));

		if (!context) {
			for (size_t j = 0; j < i; j++)
				free(all[j]);
			free(all);
			free(user);
			free(channel);
			return ENOMEM;
		}
		all[i] = context;
		context->channel = channel;
		context->user = user;
		INIT_DELAYED_WORK(&context->reaper, fastrpc_context_reap);
		context->id = fastrpc_context_id(
			i < FASTRPC_CTX_MAX - 2U ? i + 1U : 1U,
			i + 1U, 0);
		if (i < FASTRPC_CTX_MAX - 2U)
			channel->contexts[i + 1U] = context;
		else {
			context->quarantined = true;
			if (i == FASTRPC_CTX_MAX - 1U) {
				context->dying = true;
				context->completed = true;
				context->timed_out = true;
				dying = context;
			}
			context->next_quarantine = channel->quarantine;
			channel->quarantine = context;
		}
	}
	channel->timed_out = 2;
	/* A late response has completed the context while its reaper owns it. */
	fastrpc_context_reap(&dying->reaper.work);

	count = fastrpc_context_drain(channel, pending, ARRAY_SIZE(pending));
	if (count != FASTRPC_CTX_MAX - 1U || channel->quarantine != dying ||
	    !dying->dying || !dying->quarantined)
		r = EBUSY;
	for (size_t i = 0; i < count; i++) {
		if (pending[i] == dying)
			drained_dying = true;
		fastrpc_context_destroy(pending[i]);
	}
	if (!drained_dying) {
		/* A reaper racing removal must decline the already dying context. */
		fastrpc_context_free(dying);
		if (channel->quarantine != dying)
			r = EBUSY;
		fastrpc_context_destroy(dying);
	}
	while (channel->quarantine)
		fastrpc_context_destroy(channel->quarantine);
	free(all);
	if (channel->quarantine || channel->timed_out || user->refs != 1)
		r = EBUSY;
	fastrpc_user_put(user);
	fastrpc_channel_put(channel);
	return r;
}

int fastrpc_test_user_ref_lifetime(void)
{
	fastrpc_channel *channel = zalloc(sizeof(*channel));
	fastrpc_user *user = zalloc(sizeof(*user));
	int r = 0;

	if (!channel || !user) {
		free(user);
		free(channel);
		return ENOMEM;
	}
	channel->lock = (spinlock)spinlock_initiator;
	user->channel = channel;
	user->refs = 0;
	fastrpc_user_get(user);
	if (user->refs)
		r = EBUSY;
	free(user);
	free(channel);
	return r;
}

int fastrpc_test_context_lifetime(void)
{
	fastrpc_channel *channel = zalloc(sizeof(*channel));
	fastrpc_user *user = zalloc(sizeof(*user));
	fastrpc_context *context = zalloc(sizeof(*context));
	int r = 0;

	if (!channel || !user || !context) {
		free(context);
		free(user);
		free(channel);
		return ENOMEM;
	}
	channel->lock = (spinlock)spinlock_initiator;
	mutex_init(&channel->tx_lock, "qcom-fastrpc-lifecycle");
	channel->refs = 2;
	user->channel = channel;
	user->refs = 2;
	mutex_init(&user->dma_lock, "qcom-fastrpc-lifecycle-dma");
	context->channel = channel;
	context->user = user;
	fastrpc_user_get(user);
	INIT_DELAYED_WORK(&context->reaper, fastrpc_context_reap);
	context->id = fastrpc_context_id(1, 1, 0);
	channel->contexts[1] = context;
	fastrpc_user_put(user);
	if (user->refs != 2)
		r = EBUSY;
	user->refs = 0;
	fastrpc_user_get(user);
	if (user->refs != 0)
		r = EBUSY;
	user->refs = 2;
	fastrpc_user_get(user);
	fastrpc_context_timeout(context);
	file close_file = {
		.private = user,
	};
	int close_result = fastrpc_device_close(&close_file);
	bool retained = channel->quarantine == context;
	if (close_result != ETIMEDOUT || !retained || channel->contexts[1] != NULL ||
	    channel->timed_out != 1 || channel->refs != 2 || user->refs != 2)
		r = EBUSY;
	if (retained) {
		context->completed = true;
		fastrpc_context_free(context);
	}
	if (channel->quarantine || channel->timed_out || user->refs != 1)
		r = EBUSY;
	fastrpc_user replacement = {
		.channel = channel,
		.refs = 1,
	};
	fastrpc_context blocked = {
		.channel = channel,
		.user = &replacement,
	};
	channel->rpdev = (rpmsg_device *)(uintptr_t)1;
	channel->timed_out = FASTRPC_MAX_TIMED_OUT_CONTEXTS;
	if (fastrpc_context_add(&blocked) != EBUSY)
		r = EBUSY;
	channel->timed_out = 0;
	channel->refs = 1;
	fastrpc_channel_put(channel);
	return r;
}

static size_t fastrpc_metadata_size(size_t scalars)
{
	return scalars * (sizeof(fastrpc_remote_arg) +
			  sizeof(fastrpc_invoke_buf) +
			  sizeof(fastrpc_phy_page)) +
	       FASTRPC_MAX_FDLIST * sizeof(uint64_t) +
	       FASTRPC_MAX_CRCLIST * sizeof(uint32_t) + sizeof(uint32_t);
}

static int fastrpc_user_read(mm_struct *mm, void *destination,
			     uint64_t address, size_t length)
{
	if (!mm || !fastrpc_user_range_valid(address, length) ||
	    mm_copy_from_user(mm, destination, (uintn_t)address, length))
		return EFAULT;
	return 0;
}

static int fastrpc_user_write(mm_struct *mm, uint64_t address,
			      const void *source, size_t length)
{
	if (!mm || !fastrpc_user_range_valid(address, length) ||
	    mm_copy_to_user(mm, (uintn_t)address, source, length))
		return EFAULT;
	return 0;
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
	size_t inbufs = FASTRPC_SCALARS_INBUFS(scalars);
	size_t nbufs = inbufs + FASTRPC_SCALARS_OUTBUFS(scalars);
	size_t data_size = 0, metadata, inline_base, pages = 0;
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
	if (!fastrpc_user_get(user)) {
		free(context);
		return ESHUTDOWN;
	}
	INIT_DELAYED_WORK(&context->reaper, fastrpc_context_reap);
	context->nscalars = nscalars;
	context->buffers = calloc(nscalars, sizeof(*context->buffers));
	if (!context->buffers)
		goto fail;
	for (size_t i = 0; i < nbufs; i++) {
		size_t count;

		if (args[i].fd != -1) {
			r = ENOTSUP;
			goto fail;
		}
		if (!args[i].length)
			continue;
		if (!kernel) {
			r = fastrpc_user_buffer_check(args[i].ptr, args[i].length,
						      args[i].fd);
			if (r)
				goto fail;
		}
		count = (args[i].length + PAGE_SIZE - 1U) / PAGE_SIZE;
		if (unlikely(args[i].length > FASTRPC_MAX_BUFFER_SIZE ||
			     count > FASTRPC_MAX_PAGES - pages ||
			     round_up(args[i].length, PAGE_SIZE) >
				 FASTRPC_MAX_BUFFER_SIZE - data_size)) {
			r = E2BIG;
			goto fail;
		}
		pages += count;
		data_size += round_up(args[i].length, PAGE_SIZE);
	}
	if (!pages) {
		r = EINVAL;
		goto fail;
	}
	context->pages = calloc(nscalars, sizeof(*context->pages));
	if (!context->pages)
		goto fail;
	metadata = fastrpc_metadata_size(nscalars);
	inline_base = round_up(metadata, PAGE_SIZE);
	context->payload_size = inline_base + data_size;
	context->payload_allocation = round_up(context->payload_size, PAGE_SIZE);
	if (channel->pool.gen) {
		context->payload = gen_pool_dma_zalloc_align(
		    channel->pool.gen, context->payload_allocation,
		    &context->payload_dma, PAGE_SIZE);
		context->payload_pool = context->payload != NULL;
	} else
		context->payload = dma_alloc_noncontiguous(
		    channel->dev, context->payload_allocation,
		    &context->payload_dma);
	if (!context->payload) {
		r = errno ?: ENOMEM;
		goto fail;
	}
	size_t inline_offset = inline_base;

	for (size_t i = 0; i < nbufs; i++) {
		fastrpc_buffer_map *buffer = &context->buffers[i];

		buffer->user = args[i].ptr;
		buffer->length = args[i].length;
		buffer->input = i < inbufs;
		if (!buffer->length)
			continue;
		buffer->offset = inline_offset;
		inline_offset += round_up(buffer->length, PAGE_SIZE);
		if (context->payload_dma > UINT64_MAX - buffer->offset) {
			r = EOVERFLOW;
			goto fail;
		}
		context->pages[i] = context->payload_dma + buffer->offset;
		if (!buffer->input)
			continue;
		if (kernel)
			memcpy((uint8_t *)context->payload + buffer->offset,
			       (const void *)(uintptr_t)buffer->user,
			       buffer->length);
		else if (mm_copy_from_user(
			     mm,
			     (uint8_t *)context->payload + buffer->offset,
			     (uintn_t)buffer->user, buffer->length)) {
			r = EFAULT;
			goto fail;
		}
	}
	buffers = calloc(nbufs ?: 1, sizeof(*buffers));
	if (!buffers)
		goto fail;
	for (size_t i = 0; i < nbufs; i++) {
		fastrpc_buffer_map *buffer = &context->buffers[i];
		buffers[i] = (fastrpc_protocol_buffer){
		    .remote_address =
			buffer->length
			    ? context->payload_dma + buffer->offset
			    : 0,
		    .length = buffer->length,
		};
	}
	fastrpc_protocol_layout layout;

	r = fastrpc_protocol_layout_init(&layout, context->payload,
					 context->payload_size, scalars, nscalars);
	if (r)
		goto fail;
	r = fastrpc_protocol_populate(&layout, scalars, buffers, nbufs,
				      context->pages, nscalars);
	if (r)
		goto fail;
	cache_wb_data(context->payload, context->payload_allocation);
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

static int fastrpc_copy_outputs(fastrpc_context *context, bool kernel,
				mm_struct *mm)
{
	cache_inv_data(context->payload, context->payload_allocation);
	for (size_t i = 0; i < context->nscalars; i++) {
		fastrpc_buffer_map *buffer = &context->buffers[i];

		if (buffer->input || !buffer->length)
			continue;
		if (kernel)
			memcpy((void *)(uintptr_t)buffer->user,
			       (const uint8_t *)context->payload + buffer->offset,
			       buffer->length);
		else if (!mm || mm_copy_to_user(
			     mm, (uintn_t)buffer->user,
			     (const uint8_t *)context->payload + buffer->offset,
			     buffer->length))
			return EFAULT;
	}
	return 0;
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
	if (r) {
		/* The DSP may still access the payload after the wait fails. */
		fastrpc_context_timeout(context);
		schedule_delayed_work(&context->reaper, FASTRPC_REAP_GRACE_MS);
	}
	return r;
}

static int fastrpc_invoke(fastrpc_user *user,
			  bool kernel,
			  uint32_t handle,
			  uint32_t scalars,
			  const struct fastrpc_invoke_args *args,
			  int32_t *remote_status)
{
	fastrpc_channel *channel = user->channel;
	fastrpc_context *context = NULL;
	mm_struct *mm = !kernel && task_current() ?
			    task_current()->mm : NULL;
	int32_t status = 0;
	int r;

	if (!fastrpc_invoke_allowed(kernel, user->attached, handle))
		return EPERM;
	r = mutex_lock_uninterruptible(&channel->tx_lock);
	if (r)
		return r;
	if (channel->removing || !channel->rpdev || !channel->rpdev->endpoint) {
		mutex_unlock(&channel->tx_lock);
		return ENOTCONN;
	}
	r = fastrpc_prepare_context(user, kernel, scalars, args, &context);
	if (!r) {
		mem_barrier();
		r = fastrpc_send_context(context, handle, scalars, kernel);
		mem_barrier();
		if (!r && context->completed)
			r = fastrpc_copy_outputs(context, kernel, mm);
		if (!r)
			status = fastrpc_remote_status(context->remote_result);
		if (!context->timed_out)
			fastrpc_context_free(context);
	}
	mutex_unlock(&channel->tx_lock);
	if (remote_status)
		*remote_status = status;
	return r;
}

static int fastrpc_get_dsp_info(fastrpc_user *user, mm_struct *mm,
				uint64_t value)
{
	struct fastrpc_ioctl_capability capability;
	struct fastrpc_invoke_args args[2];
	uint32_t *attributes = NULL;
	uint32_t input_value, input_length, output_length;
	int32_t status;
	int r;

	r = fastrpc_user_read(mm, &capability, value, sizeof(capability));
	if (r)
		return r;
	if (!fastrpc_capability_reserved_zero(&capability))
		return EINVAL;
	if (capability.attribute_id >= FASTRPC_MAX_DSP_ATTRIBUTES)
		return EOVERFLOW;
	r = fastrpc_dsp_info_lengths(FASTRPC_MAX_DSP_ATTRIBUTES, &input_value,
				     &input_length, &output_length);
	if (r)
		return r;
	attributes = calloc(FASTRPC_MAX_DSP_ATTRIBUTES, sizeof(*attributes));
	if (!attributes)
		return ENOMEM;
	args[0] = (struct fastrpc_invoke_args){
	    .ptr = (uintptr_t)&input_value,
	    .length = sizeof(input_length),
	    .fd = -1,
	};
	args[1] = (struct fastrpc_invoke_args){
	    .ptr = (uintptr_t)&attributes[1],
	    .length = output_length,
	    .fd = -1,
	};
	r = fastrpc_invoke(user, true, FASTRPC_DSP_UTILITIES_HANDLE,
			   FASTRPC_SCALARS(0, 1, 1), args, &status);
	if (!r)
		r = fastrpc_remote_errno(status);
	if (!r) {
		capability.capability = attributes[capability.attribute_id];
		r = fastrpc_user_write(mm, value, &capability,
				       sizeof(capability));
	}
	free(attributes);
	return r;
}

static int fastrpc_init_attach(fastrpc_user *user, unsigned int process_domain)
{
	struct fastrpc_invoke_args args[1];
	uint32_t scalars = FASTRPC_SCALARS(FASTRPC_INIT_ATTACH_METHOD, 1, 0);
	int32_t client_id = user->client_id;
	int32_t status;
	int r;

	user->process_domain = process_domain;
	args[0] = (struct fastrpc_invoke_args){
	    .ptr = (uintptr_t)&client_id,
	    .length = sizeof(client_id),
	    .fd = -1,
	};
	r = fastrpc_invoke(user, true, FASTRPC_INIT_HANDLE, scalars, args,
			   &status);
	if (!r)
		r = fastrpc_remote_errno(status);
	if (r)
		return r;
	user->attached = true;
	return 0;
}

static int fastrpc_init_release(fastrpc_user *user)
{
	struct fastrpc_invoke_args args[1];
	uint32_t scalars = FASTRPC_SCALARS(FASTRPC_INIT_RELEASE_METHOD, 1, 0);
	int32_t client_id = user->client_id;
	int32_t status;
	int r;

	if (!user->attached)
		return fastrpc_user_pending_context(user) ? ETIMEDOUT : 0;
	args[0] = (struct fastrpc_invoke_args){
	    .ptr = (uintptr_t)&client_id,
	    .length = sizeof(client_id),
	    .fd = -1,
	};
	r = fastrpc_invoke(user, true, FASTRPC_INIT_HANDLE, scalars, args,
			   &status);
	user->attached = false;
	if (r)
		return r;
	return fastrpc_remote_errno(status);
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
	if (fastrpc_test_open_hook)
		fastrpc_test_open_hook(channel);
	if (fastrpc_test_open_alloc_failure) {
		fastrpc_test_open_alloc_failure = false;
		user = NULL;
	} else
		user = zalloc(sizeof(*user));
	if (!user) {
		fastrpc_channel_put(channel);
		return ENOMEM;
	}
	user->channel = channel;
	user->refs = 1;
	user->client_id = (int32_t)__atomic_add_fetch(
	    &channel->next_client, 1, __ATOMIC_RELAXED);
	mutex_init(&user->dma_lock, "qcom-fastrpc-dma");
	fastrpc_user_publish(user);
	fo->private = user;
	return 0;
}

static void fastrpc_channel_put(fastrpc_channel *channel)
{
	bool free_channel = false, orphan;
	uint64_t flags = spinlock_lock_irqsave(&channel->lock);

	if (!--channel->refs)
		free_channel = true;
	orphan = channel->orphan;
	spinlock_unlock_irqrestore(&channel->lock, flags);
	if (!free_channel) {
		if (orphan)
			fastrpc_orphan_reap();
		else if (fastrpc_test_channel_put_hook)
			fastrpc_test_channel_put_hook(channel);
		return;
	}
	if (fastrpc_channel_claim_release(channel) <= 0)
		return;
	(void)fastrpc_channel_release_owned(channel);
}

static int fastrpc_device_close(file *fo)
{
	fastrpc_user *user = fo ? fo->private : NULL;
	int release_error;
	uint64_t flags;

	if (!user)
		return 0;
	release_error = fastrpc_init_release(user);
	if (release_error)
		dev_warn(user->channel->dev, "FastRPC release failed: %s",
			 strerror(release_error));
	flags = spinlock_lock_irqsave(&user->channel->lock);
	user->closing = true;
	spinlock_unlock_irqrestore(&user->channel->lock, flags);
	fastrpc_context_drop_user(user, !release_error);
	(void)mutex_lock_uninterruptible(&user->dma_lock);
	for (size_t i = 0; i < user->dma_count; i++) {
		fastrpc_dma_entry_release(&user->dma[i]);
	}
	user->dma_count = 0;
	mutex_unlock(&user->dma_lock);
	fo->private = NULL;
	fastrpc_user_put(user);
	return release_error;
}

static int fastrpc_alloc_dma(fastrpc_user *user, mm_struct *mm, uint64_t value)
{
	struct fastrpc_alloc_dma_buf request;
	task *task = task_current();
	fd_table *table = task && task->files ? fdtable_ref(task->files) : NULL;
	file *dma_file = NULL;
	int fd, r;

	r = fastrpc_user_read(mm, &request, value, sizeof(request));
	if (r)
		goto unlock_table;
	if (request.flags || !request.size ||
	    request.size > FASTRPC_MAX_BUFFER_SIZE)
		goto invalid;
	if (!table) {
		r = EBADF;
		goto unlock_table;
	}
	r = fdtable_register_teardown_hook(fastrpc_dma_table_teardown);
	if (r)
		goto unlock_table;
	r = mutex_lock_uninterruptible(&user->dma_lock);
	if (r)
		goto unlock_table;
	for (size_t i = 0; i < user->dma_count;) {
		file *current = NULL;

		if (user->dma[i].table == table)
			current = fd_get(user->dma[i].fd);

		if (current)
			file_unref(current);
		if (!fastrpc_dma_entry_stale(&user->dma[i], table, current)) {
			i++;
			continue;
		}
		fastrpc_dma_entry_release(&user->dma[i]);
		user->dma_count--;
		memmove(&user->dma[i], &user->dma[i + 1],
			(user->dma_count - i) * sizeof(user->dma[0]));
	}
	if (user->dma_count == ARRAY_SIZE(user->dma)) {
		r = EMFILE;
		goto unlock;
	}
	r = shmem_file_create("fastrpc-dma", (size_t)request.size,
			      FILE_READ | FILE_WRITE, &dma_file);
	if (r)
		goto unlock;
	fd = fd_reserve(0);
	if (fd < 0) {
		file_unref(dma_file);
		r = -fd;
		goto unlock;
	}
	fastrpc_dma_entry_init(&user->dma[user->dma_count], table,
				       dma_file, fd);
	user->dma_count++;
	request.fd = fd;
	if (fastrpc_user_write(mm, value, &request, sizeof(request))) {
		r = EFAULT;
		goto fail;
	}
	r = fd_install_reserved(fd, dma_file, FD_CLOEXEC);
	if (r < 0) {
		r = -r;
		goto fail;
	}
	r = 0;
	goto unlock;
fail:
	fd_unreserve(fd);
	fastrpc_dma_entry_release(&user->dma[user->dma_count - 1]);
	user->dma_count--;
	file_unref(dma_file);
unlock:
	mutex_unlock(&user->dma_lock);
	fdtable_unref(table);
	return r;
invalid:
	r = EINVAL;
unlock_table:
	fdtable_unref(table);
	return r;
}

static int fastrpc_free_dma(fastrpc_user *user, int fd)
{
	task *task = task_current();
	fd_table *table = task && task->files ? fdtable_ref(task->files) : NULL;
	int r = EBADF;

	if (!table)
		return EBADF;
	if (mutex_lock_uninterruptible(&user->dma_lock)) {
		fdtable_unref(table);
		return EBUSY;
	}
	for (size_t i = 0; i < user->dma_count; i++) {
		if (user->dma[i].fd != fd || user->dma[i].table != table)
			continue;
		r = fd_close_exact(fd, user->dma[i].file);
		if (r)
			break;
		fastrpc_dma_entry_release(&user->dma[i]);
		user->dma_count--;
		memmove(&user->dma[i], &user->dma[i + 1],
			(user->dma_count - i) * sizeof(user->dma[0]));
		break;
	}
	mutex_unlock(&user->dma_lock);
	fdtable_unref(table);
	return r;
}

static int fastrpc_user_invoke(fastrpc_user *user, mm_struct *mm,
			       uint64_t value, intn_t *result)
{
	struct fastrpc_invoke request;
	struct fastrpc_invoke_args *args = NULL;
	size_t nscalars, args_size;
	int32_t status;
	int r;

	r = fastrpc_user_read(mm, &request, value, sizeof(request));
	if (r)
		return r;
	nscalars = FASTRPC_SCALARS_LENGTH(request.sc);
	if (!nscalars || nscalars > FASTRPC_MAX_ARGS ||
	    FASTRPC_SCALARS_INHANDLES(request.sc) ||
	    FASTRPC_SCALARS_OUTHANDLES(request.sc))
		return EINVAL;
	if (!fastrpc_user_array_size((uint32_t)nscalars, sizeof(*args),
				      &args_size) ||
	    !fastrpc_user_range_valid(request.args, args_size))
		return EFAULT;
	args = calloc(1, args_size);
	if (!args)
		return ENOMEM;
	if (mm_copy_from_user(mm, args, (uintn_t)request.args, args_size)) {
		free(args);
		return EFAULT;
	}
	r = fastrpc_invoke(user, false, request.handle, request.sc, args, &status);
	free(args);
	if (!r)
		r = fastrpc_remote_result(status, result);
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
	if (!fastrpc_ioctl_supported(command))
		return ENOTTY;
	*result = 0;
	switch (command) {
	case FASTRPC_IOCTL_INIT_ATTACH:
		return fastrpc_init_attach(user, FASTRPC_ROOT_PD);
	case FASTRPC_IOCTL_INIT_ATTACH_SNS:
		return fastrpc_init_attach(user, FASTRPC_SENSORS_PD);
	case FASTRPC_IOCTL_INVOKE:
		return fastrpc_user_invoke(user, mm, value, result);
	case FASTRPC_IOCTL_GET_DSP_INFO:
		return fastrpc_get_dsp_info(user, mm, value);
	case FASTRPC_IOCTL_ALLOC_DMA_BUFF:
		return fastrpc_alloc_dma(user, mm, value);
	case FASTRPC_IOCTL_FREE_DMA_BUFF:
		r = fastrpc_user_read(mm, &dma_fd, value, sizeof(dma_fd));
		if (r)
			return r;
		return fastrpc_free_dma(user, (int)dma_fd);
	default:
		return ENOTTY;
	}
}

static const file_operations fastrpc_device_ops = {
	.open = fastrpc_device_open,
	.close = fastrpc_device_close,
	.ioctl = fastrpc_device_ioctl,
};

static int fastrpc_register_node(const char *name, dev_t devt, bool secure,
				 void *data)
{
	return devfs_register_owned(name, FILE_CHAR, devt, fastrpc_device_mode(secure),
				    &fastrpc_device_ops, data, 0,
				    secure ? 0 : DEVICE_GID_FASTRPC);
}

#ifdef CONFIG_FULL_SELFTEST
int fastrpc_test_register_node(const char *name, dev_t devt, bool secure)
{
	return fastrpc_register_node(name, devt, secure, NULL);
}
#endif

static int fastrpc_rpmsg_probe(rpmsg_device *rpdev)
{
	fastrpc_channel *channel;
	fastrpc_direct_config direct;
	fastrpc_domain_desc domain;
	const of_node *domain_node;
	uint64_t flags;
	int r, written;

	fastrpc_orphan_reap();

	if (unlikely(!rpdev || !rpdev->parent || !rpdev->endpoint))
		return EINVAL;
	domain_node = rpdev->of;
	if (!domain_node && rpdev->parent)
		domain_node = &rpdev->parent->of;
	r = fastrpc_select_domain(domain_node, &domain);
	if (r)
		return r;
	r = fastrpc_select_direct_config(domain_node, domain.domain, &direct);
	if (r == ENOENT)
		memzero(&direct, sizeof(direct));
	else if (r)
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
	r = dma_set_mask_and_coherent(channel->dev, UINT32_MAX);
	if (r)
		goto unlink;
	r = fastrpc_attach_iommu(channel);
	if (r)
		goto unlink;
	if (!channel->iommu_attached ||
	    iommu_device_dma_direct(channel->dev)) {
		r = fastrpc_pool_init(channel, &direct);
		if (r)
			goto detach;
		r = fastrpc_pool_assign(channel);
		if (r)
			goto detach;
	}
	r = fastrpc_register_node(channel->node_name, channel->devt,
				  channel->domain.secure, channel);
	if (r)
		goto detach;
	channel->devfs_registered = true;
	dev_info(channel->dev,
		 "FastRPC %s transport ready at /dev/%s%s",
		 domain.name,
		 channel->node_name,
		 channel->iommu_attached ? ", SMMU" : ", direct");
	return 0;
detach:
	if (fastrpc_pool_free(channel)) {
		fastrpc_channel_unpublish(channel);
		spinlock_lock(&channel->lock);
		channel->refs = 0;
		spinlock_unlock(&channel->lock);
		fastrpc_channel_orphan(channel);
		fastrpc_orphan_reap();
		return r;
	}
	if (channel->iommu_owned)
		(void)iommu_detach_device(channel->dev);
unlink:
	fastrpc_channel_unpublish(channel);
fail:
	free(channel);
	return r;
}

static int fastrpc_unregister_devfs(fastrpc_channel *channel)
{
	int r;

	if (!channel->devfs_registered)
		return 0;
	do {
		r = devfs_unregister(channel->node_name, FILE_CHAR,
				      channel->devt);
		if (!r)
			break;
		if (r != EBUSY && r != ENODEV) {
			dev_warn(channel->dev,
				 "cannot unregister FastRPC device: %s",
				 strerror(r));
			return r;
		}
		if (r == ENODEV)
			break;
#ifdef CONFIG_FULL_SELFTEST
		fastrpc_test_devfs_busy_seen++;
#endif
		task_yield();
	} while (true);
	channel->devfs_registered = false;
	return 0;
}

static void fastrpc_rpmsg_remove(rpmsg_device *rpdev)
{
	fastrpc_channel *channel = NULL;
	uint64_t flags;

	if (!rpdev)
		return;
	flags = spinlock_lock_irqsave(&fastrpc_lock);
	for (fastrpc_channel *at = fastrpc_channels; at; at = at->next)
		if (at->rpdev == rpdev) {
			channel = at;
			break;
		}
	spinlock_unlock_irqrestore(&fastrpc_lock, flags);
	if (!channel)
		return;
	fastrpc_channel_unpublish(channel);
	(void)mutex_lock_uninterruptible(&channel->tx_lock);
	flags = spinlock_lock_irqsave(&channel->lock);
	channel->removing = true;
	channel->rpdev = NULL;
	spinlock_unlock_irqrestore(&channel->lock, flags);
	mutex_unlock(&channel->tx_lock);
	fastrpc_channel_orphan(channel);
	for (;;) {
		fastrpc_context *pending[FASTRPC_CTX_MAX];
		size_t count = fastrpc_context_drain(channel, pending,
			ARRAY_SIZE(pending));

		if (!count)
			break;
		for (size_t i = 0; i < count; i++)
			fastrpc_context_destroy(pending[i]);
	}
	(void)fastrpc_unregister_devfs(channel);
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
int fastrpc_test_remove_reaps_all(void)
{
	enum { CONTEXTS = FASTRPC_CTX_MAX + 1U };
	fastrpc_channel *channel = zalloc(sizeof(*channel));
	fastrpc_user *user = zalloc(sizeof(*user));
	fastrpc_context **all = calloc(CONTEXTS, sizeof(*all));
	rpmsg_device *rpdev = (rpmsg_device *)(uintptr_t)1;
	int r = 0;

	if (!channel || !user || !all) {
		free(all);
		free(user);
		free(channel);
		return ENOMEM;
	}
	channel->lock = (spinlock)spinlock_initiator;
	mutex_init(&channel->tx_lock, "qcom-fastrpc-remove-all");
	channel->refs = 2;
	channel->rpdev = rpdev;
	user->channel = channel;
	user->refs = CONTEXTS + 1U;
	for (size_t i = 0; i < CONTEXTS; i++) {
		fastrpc_context *context = zalloc(sizeof(*context));

		if (!context) {
			for (size_t j = 0; j < i; j++)
				free(all[j]);
			free(all);
			free(user);
			free(channel);
			return ENOMEM;
		}
		all[i] = context;
		context->channel = channel;
		context->user = user;
		context->id = fastrpc_context_id(
			i < FASTRPC_CTX_MAX - 1U ? i + 1U : 1U,
			i + 1U, 0);
		INIT_DELAYED_WORK(&context->reaper, fastrpc_context_reap);
		if (i < FASTRPC_CTX_MAX - 1U)
			channel->contexts[i + 1U] = context;
		else {
			context->quarantined = true;
			context->next_quarantine = channel->quarantine;
			channel->quarantine = context;
		}
	}
	spinlock_lock(&fastrpc_lock);
	channel->next = fastrpc_channels;
	fastrpc_channels = channel;
	spinlock_unlock(&fastrpc_lock);
	fastrpc_rpmsg_remove(rpdev);
	for (size_t i = 1; i < ARRAY_SIZE(channel->contexts); i++)
		if (channel->contexts[i])
			r = EIO;
	if (channel->quarantine)
		r = EIO;
	for (size_t i = 1; i < ARRAY_SIZE(channel->contexts); i++) {
		fastrpc_context *context = channel->contexts[i];

		if (!context)
			continue;
		channel->contexts[i] = NULL;
		fastrpc_context_destroy(context);
	}
	while (channel->quarantine)
		fastrpc_context_destroy(channel->quarantine);
	free(all);
	if (user->refs != 1)
		r = EIO;
	fastrpc_test_release_count = 0;
	fastrpc_test_channel_put_hook = fastrpc_test_note_channel_put;
	fastrpc_user_put(user);
	fastrpc_test_channel_put_hook = NULL;
	if (fastrpc_test_release_count != 1)
		r = EIO;
	return r;
}

int fastrpc_test_late_response_callback(void)
{
	fastrpc_channel *channel = zalloc(sizeof(*channel));
	fastrpc_context *old = zalloc(sizeof(*old));
	fastrpc_context *current = zalloc(sizeof(*current));
	rpmsg_device *rpdev = (rpmsg_device *)(uintptr_t)1;
	fastrpc_wire_response response = {0};
	int r = 0;

	if (!channel || !old || !current) {
		free(current);
		free(old);
		free(channel);
		return ENOMEM;
	}
	channel->lock = (spinlock)spinlock_initiator;
	channel->refs = 2;
	channel->rpdev = rpdev;
	old->channel = channel;
	old->id = fastrpc_context_id(1, 1, 0);
	old->quarantined = true;
	completion_init(&old->done, "qcom-fastrpc-late-old");
	channel->quarantine = old;
	current->channel = channel;
	current->id = fastrpc_context_id(1, 2, 0);
	completion_init(&current->done, "qcom-fastrpc-late-current");
	channel->contexts[1] = current;
	response.ctx = old->id;
	response.result = 17;
	spinlock_lock(&fastrpc_lock);
	channel->next = fastrpc_channels;
	fastrpc_channels = channel;
	spinlock_unlock(&fastrpc_lock);
	if (fastrpc_response_callback(rpdev, &response, sizeof(response),
				      NULL, 0) ||
		!old->completed || current->completed || old->remote_result != 17)
		r = EIO;
	fastrpc_channel_unpublish(channel);
	channel->contexts[1] = NULL;
	channel->quarantine = NULL;
	free(current);
	free(old);
	channel->rpdev = NULL;
	channel->refs = 1;
	fastrpc_channel_put(channel);
	return r;
}

int fastrpc_test_dma_table_reclaim(void)
{
	const uintn_t address = UINT64_C(0x12000000);
	task *current = task_current();
	fd_table *original;
	fd_table *owner = NULL;
	mm_struct *mm = NULL;
	fastrpc_channel *channel = NULL;
	fastrpc_user *user = NULL;
	bool published = false;
	struct fastrpc_alloc_dma_buf request = {
		.size = PAGE_SIZE,
	};
	int r = EIO;

	if (!current)
		return ENOMEM;
	original = current->files;
	owner = fdtable_new();
	mm = mm_new();
	channel = zalloc(sizeof(*channel));
	user = zalloc(sizeof(*user));
	if (!owner || !mm || !channel || !user)
		goto out;
	channel->lock = (spinlock)spinlock_initiator;
	channel->refs = 1;
	user->channel = channel;
	user->refs = 1;
	mutex_init(&user->dma_lock, "qcom-fastrpc-dma-reclaim");
	fastrpc_user_publish(user);
	published = true;
	if (mm_map_area(mm, address, PAGE_SIZE, VM_READ | VM_WRITE,
			VM_PRIVATE | VM_ANON, NULL, 0) ||
	    mm_write_user(mm, address, &request, sizeof(request)))
		goto cleanup;
	current->files = owner;
	r = fastrpc_alloc_dma(user, mm, address);
	current->files = original;
	if (r || user->dma_count != 1) {
		r = EIO;
		goto cleanup;
	}
	fdtable_unref(owner);
	owner = NULL;
	r = user->dma_count ? EIO : 0;
cleanup:
	current->files = original;
	if (owner)
		fdtable_unref(owner);
	while (user->dma_count)
		fastrpc_dma_entry_release(&user->dma[--user->dma_count]);
	if (published) {
		fastrpc_user_unpublish(user);
		fastrpc_user_put(user);
		user = NULL;
		channel = NULL;
	}
out:
	if (mm)
		mm_unref(mm);
	if (user)
		free(user);
	if (channel)
		free(channel);
	if (owner)
		fdtable_unref(owner);
	return r;
}

#ifdef CONFIG_FULL_SELFTEST
int fastrpc_test_devfs_terminal_error(void)
{
	const char *name = "fastrpc-selftest-terminal";
	const dev_t registered = makedev(FASTRPC_CHAR_MAJOR, 253);
	fastrpc_channel *channel = zalloc(sizeof(*channel));
	file *root = NULL;
	file *node = NULL;
	bool retained = false, opened = false;
	int r, cleanup;

	if (!channel)
		return ENOMEM;
	r = devfs_register(name, FILE_CHAR, registered, 0400,
			   &fastrpc_test_devfs_ops, channel);
	if (r)
		goto free_channel;
	if (file_open(NULL, &root, "/dev", FILE_READ) ||
	    filesystem_test_set_superblock_readonly(root, true)) {
		r = EIO;
		goto out;
	}
	strlcpy(channel->node_name, name, sizeof(channel->node_name));
	channel->devt = registered;
	channel->devfs_registered = true;
	fastrpc_test_devfs_open_data = NULL;
	r = fastrpc_unregister_devfs(channel);
	retained = r == EROFS && channel->devfs_registered;
	if (root)
		(void)filesystem_test_set_superblock_readonly(root, false);
	if (retained &&
	    !file_open(NULL, &node, "/dev/fastrpc-selftest-terminal",
			FILE_READ) && node)
		opened = fastrpc_test_devfs_open_data == channel;
	if (!retained || !opened)
		r = EIO;
	else
		r = 0;
	if (node)
		file_unref(node);
out:
	if (root) {
		(void)filesystem_test_set_superblock_readonly(root, false);
		file_unref(root);
	}
	cleanup = devfs_unregister(name, FILE_CHAR, registered);
	if (cleanup && cleanup != ENODEV && !r)
		r = cleanup;
free_channel:
	free(channel);
	return r;
}
	#endif
