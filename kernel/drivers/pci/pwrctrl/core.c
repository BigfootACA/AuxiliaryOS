// SPDX-License-Identifier: LGPL-3.0-or-later
/* Explicit external-supplier controls and checked pre-scan power ownership. */

#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/device-handoff.h>
#include <kernel/core/spinlock.h>
#include <kernel/pci/pwrctrl.h>

struct pwrctrl_driver_record {
	const pci_pwrctrl_driver *descriptor;
	unsigned int users;
	bool registered;
	struct pwrctrl_driver_record *next;
};

struct pwrctrl_control {
	struct pwrctrl_driver_record *driver;
	pci_host_bridge *host;
	device *dev;
	device *parent;
	driver generic;
	void *tree;
	int node, target;
	bool callback, probing, draining, released;
	struct pwrctrl_control *next;
};

struct pci_pwrctrl_provider {
	device *dev;
	void *tree;
	int target;
	const struct pci_pwrctrl_ops *ops;
	void *private;
	unsigned int users;
	enum pci_pwrctrl_state state;
	bool registered, draining, busy;
	struct pci_pwrctrl_provider *next;
};

struct pwrctrl_entry {
	int target;
	pci_pwrctrl_provider *provider;
	struct pwrctrl_control *control;
	bool attempted;
};

struct pci_pwrctrl_group {
	pci_host_bridge *host;
	void *tree;
	int host_node;
	struct pwrctrl_entry *entries;
	size_t count;
	enum pci_pwrctrl_state state;
	bool ready, busy, draining, released;
	struct pci_pwrctrl_group *next;
};

static spinlock pwrctrl_lock = spinlock_initiator;
static struct pwrctrl_driver_record *pwrctrl_drivers;
static struct pwrctrl_control *pwrctrl_controls;
static pci_pwrctrl_provider *pwrctrl_providers;
static pci_pwrctrl_group *pwrctrl_groups;

typedef int (*pwrctrl_visit)(pci_host_bridge *, int, void *);

static bool property_present(void *tree, int node, const char *name)
{
	return fdt_getprop(tree, node, name, NULL) != NULL;
}

static int requirement_node(void *tree, int node, bool *required)
{
	const struct fdt_property *property;
	const char *compatible, *name;
	const fdt32_t *value;
	int length, offset;
	bool pci = false;

	*required = false;
	compatible = fdt_getprop(tree, node, "compatible", &length);
	if (compatible) {
		if (length < 1 || compatible[length - 1])
			return EINVAL;
		for (int at = 0; at < length; at += strlen(compatible + at) + 1)
			if (!strncmp(compatible + at, "pci", 3))
				pci = true;
	}
	if (!pci)
		return 0;
	fdt_for_each_property_offset(offset, tree, node) {
		property = fdt_get_property_by_offset(tree, offset, &length);
		if (!property)
			return EINVAL;
		name = fdt_string(tree, fdt32_to_cpu(property->nameoff));
		if (!name)
			return EINVAL;
		if (strlen(name) > 7 && !strcmp(name + strlen(name) - 7, "-supply")) {
			value = (const fdt32_t *)property->data;
			if (length != sizeof(*value) ||
			    of_node_offset_by_phandle(tree, fdt32_to_cpu(*value)) < 0)
				return EINVAL;
			*required = true;
		}
	}
	if (offset != -FDT_ERR_NOTFOUND)
		return EINVAL;
	if (property_present(tree, node, "i2c-parent"))
		*required = true;
	return 0;
}

static int walk_requirements(pci_host_bridge *host, int parent, unsigned int depth,
			     pwrctrl_visit visit, void *context)
{
	int node, r;
	bool required;

	if (depth > 64)
		return ELOOP;
	fdt_for_each_subnode(node, host->of_fdt, parent) {
		if (!fdt_is_enabled(host->of_fdt, node))
			continue;
		r = requirement_node(host->of_fdt, node, &required);
		if (r)
			return r;
		if (required) {
			r = visit(host, node, context);
			if (r)
				return r;
		}
		r = walk_requirements(host, node, depth + 1, visit, context);
		if (r)
			return r;
	}
	return node == -FDT_ERR_NOTFOUND ? 0 : EINVAL;
}

static int requirements(pci_host_bridge *host, pwrctrl_visit visit, void *context)
{
	struct pwrctrl_driver_record *record;
	const fdt32_t *adapter;
	int length, r;
	bool required = false;

	if (!host)
		return EINVAL;
	if (!host->of_fdt)
		return 0;
	if (host->of_node < 0 || fdt_check_header(host->of_fdt) ||
	    !fdt_get_name(host->of_fdt, host->of_node, NULL))
		return EINVAL;
	adapter = fdt_getprop(host->of_fdt, host->of_node, "pcie-i2c-phandle", &length);
	if (adapter) {
		if (length != sizeof(*adapter) ||
		    of_node_offset_by_phandle(host->of_fdt, fdt32_to_cpu(*adapter)) < 0)
			return EINVAL;
		required = true;
	}
	for (record = pwrctrl_drivers; record; record = record->next) {
		bool external = false;

		spinlock_lock(&pwrctrl_lock);
		/* Firmware requirements outlive an unregistered control factory. */
		if (!record->descriptor->host_requirement) {
			spinlock_unlock(&pwrctrl_lock);
			continue;
		}
		if (record->users == UINT_MAX) {
			spinlock_unlock(&pwrctrl_lock);
			return EBUSY;
		}
		record->users++;
		spinlock_unlock(&pwrctrl_lock);
		r = record->descriptor->host_requirement(host, &external);
		spinlock_lock(&pwrctrl_lock);
		record->users--;
		spinlock_unlock(&pwrctrl_lock);
		if (r)
			return r;
		required |= external;
	}
	if (required) {
		r = visit(host, host->of_node, context);
		if (r)
			return r;
	}
	return walk_requirements(host, host->of_node, 0, visit, context);
}

static struct pwrctrl_control *find_control(const device *dev)
{
	struct pwrctrl_control *control;

	for (control = pwrctrl_controls; control; control = control->next)
		if (control->dev == dev)
			return control;
	return NULL;
}

static pci_pwrctrl_provider *find_provider(void *tree, int target)
{
	pci_pwrctrl_provider *provider;

	for (provider = pwrctrl_providers; provider; provider = provider->next)
		if (provider->registered && provider->tree == tree && provider->target == target)
			return provider;
	return NULL;
}

static bool provider_ready(pci_pwrctrl_provider *provider)
{
	device *dev = provider->dev;

	return provider->registered && !provider->draining && !provider->busy &&
		dev->status == DEVICE_STARTED && !dev->remove_pending &&
		!dev->unregistering && dev->parent && dev->parent->status == DEVICE_STARTED &&
		!dev->parent->remove_pending && !dev->parent->unregistering &&
		device_find_by_id(dev->parent->id) == dev->parent &&
		device_find_by_id(dev->id) == dev;
}

static int control_probe_check(device *dev)
{
	struct pwrctrl_control *control;
	int r = 0;

	spinlock_lock(&pwrctrl_lock);
	control = find_control(dev);
	if (!control || control->released || dev->driver != &control->generic ||
	    dev->parent != control->parent || device_find_by_id(dev->id) != dev ||
	    device_find_by_id(control->parent->id) != control->parent)
		r = ENODEV;
	else if (control->draining || control->callback ||
		 control->parent->remove_pending || control->parent->unregistering ||
		 !control->driver->registered || !control->host->dev ||
		 control->host->dev->remove_pending || control->host->dev->unregistering ||
		 device_find_by_id(control->host->dev->id) != control->host->dev)
		r = EBUSY;
	spinlock_unlock(&pwrctrl_lock);
	return r;
}

static int control_callback(device *dev, bool probe)
{
	struct pwrctrl_control *control;
	pci_pwrctrl_provider *provider;
	const driver *original;
	bool retained;
	int r;

	spinlock_lock(&pwrctrl_lock);
	control = find_control(dev);
	if (!control || control->released || control->callback) {
		r = EBUSY;
		goto unlock;
	}
	original = control->driver->descriptor->control_driver;
	provider = find_provider(control->tree, control->target);
	if (!probe) {
		control->draining = true;
		if (provider && (provider->users || provider->busy ||
				provider->state == PCI_PWRCTRL_ACTIVE ||
				provider->state == PCI_PWRCTRL_ROLLBACK_PENDING)) {
			provider->draining = true;
			r = EBUSY;
			goto unlock;
		}
	}
	control->callback = true;
	spinlock_unlock(&pwrctrl_lock);
	r = probe ? original->probe(dev) : (original->remove ? original->remove(dev) : 0);
	spinlock_lock(&pwrctrl_lock);
	provider = find_provider(control->tree, control->target);
	retained = probe && r && provider && provider->dev == dev;
	if (!probe && !r && provider && provider->dev == dev)
		provider->registered = false;
	control->callback = false;
	spinlock_unlock(&pwrctrl_lock);
	if (retained) {
		dev->remove_pending = true;
		dev->remove_detach_only = false;
	}
	return r;
unlock:
	spinlock_unlock(&pwrctrl_lock);
	return r;
}

static int control_probe(device *dev)
{
	return control_callback(dev, true);
}

static int control_remove(device *dev)
{
	return control_callback(dev, false);
}

int pci_pwrctrl_driver_register(const pci_pwrctrl_driver *drv)
{
	struct pwrctrl_driver_record *record;
	const driver *generic;
	int r;

	if (!drv || !drv->resolve || !drv->control_driver)
		return EINVAL;
	generic = drv->control_driver;
	if (!generic->id[0] || !memchr(generic->id, 0, sizeof(generic->id)) ||
	    generic->type != DRIVER_GENERIC || !generic->probe || !generic->remove ||
	    generic->of || generic->probe_check || generic->features.mmio ||
	    generic->features.irq || generic->features.translatable)
		return EINVAL;
	r = device_handoff_mutation_begin();
	if (r)
		return r;
	record = zalloc(sizeof(*record));
	if (!record) {
		r = ENOMEM;
		goto done;
	}
	record->descriptor = drv;
	record->registered = true;
	spinlock_lock(&pwrctrl_lock);
	for (struct pwrctrl_driver_record *at = pwrctrl_drivers; at; at = at->next)
		if (at->descriptor == drv && at->registered) {
			spinlock_unlock(&pwrctrl_lock);
			free(record);
			r = EEXIST;
			goto done;
		}
	record->next = pwrctrl_drivers;
	pwrctrl_drivers = record;
	spinlock_unlock(&pwrctrl_lock);
	r = 0;
done:
	device_handoff_mutation_end();
	return r;
}

int pci_pwrctrl_driver_unregister(const pci_pwrctrl_driver *drv)
{
	struct pwrctrl_driver_record *record;
	int r = ENOENT;
	int mutation;

	mutation = device_handoff_mutation_begin();
	if (mutation)
		return mutation;
	spinlock_lock(&pwrctrl_lock);
	for (record = pwrctrl_drivers; record; record = record->next) {
		if (record->descriptor != drv || !record->registered)
			continue;
		if (record->users)
			r = EBUSY;
		else {
			record->registered = false;
			r = 0;
		}
		break;
	}
	spinlock_unlock(&pwrctrl_lock);
	device_handoff_mutation_end();
	return r;
}

int pci_pwrctrl_control_target(device *dev, of_node *target)
{
	struct pwrctrl_control *control;
	int r = 0;

	if (!dev || !target)
		return EINVAL;
	spinlock_lock(&pwrctrl_lock);
	control = find_control(dev);
	if (!control || control->released || !control->callback)
		r = ENODEV;
	else
		*target = (of_node) {.fdt = &control->tree, .node = control->target};
	spinlock_unlock(&pwrctrl_lock);
	return r;
}

bool pci_pwrctrl_is_control(const device *dev)
{
	bool found;

	if (!dev)
		return false;
	spinlock_lock(&pwrctrl_lock);
	found = find_control(dev) != NULL;
	spinlock_unlock(&pwrctrl_lock);
	return found;
}

int pci_pwrctrl_register(device *dev, const of_node *target,
			 const struct pci_pwrctrl_ops *ops, void *private,
			 pci_pwrctrl_provider **out)
{
	pci_pwrctrl_provider *provider;
	struct pwrctrl_control *control;
	of_node target_copy = target ? *target : (of_node) {0};
	void *tree = target ? of_node_get_fdt(&target_copy) : NULL;
	int r;

	if (out)
		*out = NULL;
	if (!dev || !out || !ops || !ops->power_on || !ops->power_off || !tree ||
	    target->node < 0 || !fdt_get_name(tree, target->node, NULL) ||
	    of_node_get_fdt(&dev->of) != tree || !dev->driver)
		return EINVAL;
	if (dev->status != DEVICE_PROBING || dev->unregistering || dev->remove_pending ||
	    !dev->parent || dev->parent->status != DEVICE_STARTED ||
	    device_find_by_id(dev->id) != dev)
		return EBUSY;
	r = device_handoff_mutation_begin();
	if (r)
		return r;
	provider = zalloc(sizeof(*provider));
	if (!provider) {
		r = ENOMEM;
		goto done;
	}
	provider->dev = dev;
	provider->tree = tree;
	provider->target = target->node;
	provider->ops = ops;
	provider->private = private;
	provider->registered = true;
	spinlock_lock(&pwrctrl_lock);
	control = find_control(dev);
	if (control && (!control->callback || control->released ||
			control->tree != tree || control->target != target->node)) {
		spinlock_unlock(&pwrctrl_lock);
		free(provider);
		r = EINVAL;
		goto done;
	}
	if (find_provider(tree, target->node)) {
		spinlock_unlock(&pwrctrl_lock);
		free(provider);
		r = EEXIST;
		goto done;
	}
	for (pci_pwrctrl_provider *at = pwrctrl_providers; at; at = at->next)
		if (at->registered && at->dev == dev) {
			spinlock_unlock(&pwrctrl_lock);
			free(provider);
			r = EEXIST;
			goto done;
		}
	provider->next = pwrctrl_providers;
	pwrctrl_providers = provider;
	*out = provider;
	spinlock_unlock(&pwrctrl_lock);
	r = 0;
done:
	device_handoff_mutation_end();
	return r;
}

int pci_pwrctrl_unregister(pci_pwrctrl_provider *provider)
{
	int r = 0;

	if (!provider)
		return EINVAL;
	r = device_handoff_mutation_begin();
	if (r)
		return r;
	spinlock_lock(&pwrctrl_lock);
	provider->draining = true;
	if (provider->users || provider->busy || provider->state == PCI_PWRCTRL_ACTIVE ||
	    provider->state == PCI_PWRCTRL_ROLLBACK_PENDING)
		r = EBUSY;
	else
		provider->registered = false;
	spinlock_unlock(&pwrctrl_lock);
	device_handoff_mutation_end();
	return r;
}

void *pci_pwrctrl_get_data(const pci_pwrctrl_provider *provider)
{
	return provider ? provider->private : NULL;
}

static int count_requirement(pci_host_bridge *host, int node, void *context)
{
	size_t *count = context;

	(void)host;
	(void)node;
	if (*count == SIZE_MAX / sizeof(struct pwrctrl_entry))
		return EOVERFLOW;
	(*count)++;
	return 0;
}

static int save_requirement(pci_host_bridge *host, int node, void *context)
{
	pci_pwrctrl_group *group = context;

	(void)host;
	group->entries[group->count++].target = node;
	return 0;
}

static int create_control(pci_pwrctrl_group *group, struct pwrctrl_entry *entry)
{
	struct pwrctrl_driver_record *record, *chosen = NULL;
	struct pwrctrl_control *control;
	struct device *existing;
	of_node requirement = {.fdt = &group->tree, .node = entry->target}, node = {0};
	device *parent = NULL;
	unsigned int depth = 0;
	int r;

	for (record = pwrctrl_drivers; record; record = record->next) {
		of_node candidate = {0};
		device *candidate_parent = NULL;

		spinlock_lock(&pwrctrl_lock);
		if (!record->registered || record->users == UINT_MAX) {
			spinlock_unlock(&pwrctrl_lock);
			continue;
		}
		record->users++;
		spinlock_unlock(&pwrctrl_lock);
		r = record->descriptor->resolve(group->host, &requirement, &candidate,
						&candidate_parent);
		if (r || chosen) {
			spinlock_lock(&pwrctrl_lock);
			record->users--;
			spinlock_unlock(&pwrctrl_lock);
		}
		if (r == ENOENT)
			continue;
		if (r)
			goto release;
		if (chosen) {
			r = EEXIST;
			goto release;
		}
		chosen = record;
		node = candidate;
		parent = candidate_parent;
	}
	if (!chosen)
		return EPROBE_DEFER;
	if (of_node_get_fdt(&node) != group->tree || node.node < 0 ||
	    !fdt_get_name(group->tree, node.node, NULL) ||
	    !fdt_is_enabled(group->tree, node.node)) {
		r = EINVAL;
		goto release;
	}
	if (!parent || device_find_by_id(parent->id) != parent ||
	    parent->status != DEVICE_STARTED || parent->remove_pending || parent->unregistering) {
		r = EPROBE_DEFER;
		goto release;
	}
	for (device *at = parent; at; at = at->parent)
		if (++depth > 64 || at == group->host->dev) {
			r = ELOOP;
			goto release;
		}
	/* Existing controls are borrowed only through their own registered provider. */
	existing = device_find_owner_by_node(group->tree, node.node);
	if (existing) {
		r = EPROBE_DEFER;
		goto release;
	}
	control = zalloc(sizeof(*control));
	if (!control) {
		r = ENOMEM;
		goto release;
	}
	control->driver = chosen;
	control->host = group->host;
	control->parent = parent;
	control->tree = group->tree;
	control->node = node.node;
	control->target = entry->target;
	control->generic = *chosen->descriptor->control_driver;
	control->generic.probe = control_probe;
	control->generic.remove = control_remove;
	control->generic.probe_check = control_probe_check;
	control->probing = true;
	spinlock_lock(&pwrctrl_lock);
	control->next = pwrctrl_controls;
	pwrctrl_controls = control;
	entry->control = control;
	spinlock_unlock(&pwrctrl_lock);
	control->dev = device_create_by_driver(&control->generic);
	if (!control->dev) {
		r = errno ? errno : ENOMEM;
		goto fail;
	}
	control->dev->of = (of_node) {.fdt = &control->tree, .node = control->node};
	snprintf(control->dev->id, sizeof(control->dev->id), "pci-pwrctrl-%u-%d",
		 group->host->domain.number, control->node);
	r = device_register(parent, control->dev);
	if (!r) {
		control->probing = false;
		return 0;
	}
fail:
	spinlock_lock(&pwrctrl_lock);
	control->probing = false;
	control->released = true;
	chosen->users--;
	spinlock_unlock(&pwrctrl_lock);
	return r;
release:
	if (chosen) {
		spinlock_lock(&pwrctrl_lock);
		chosen->users--;
		spinlock_unlock(&pwrctrl_lock);
	}
	return r;
}

int pci_pwrctrl_prepare(pci_host_bridge *host, pci_pwrctrl_group **out)
{
	pci_pwrctrl_group *group;
	pci_pwrctrl_provider *provider;
	size_t count = 0;
	int r;

	if (!host || !out)
		return EINVAL;
	r = device_handoff_mutation_begin();
	if (r)
		return r;
	group = *out;
	if (!group) {
		r = requirements(host, count_requirement, &count);
		if (r)
			goto done;
		group = zalloc(sizeof(*group));
		if (!group) {
			r = ENOMEM;
			goto done;
		}
		if (count) {
			group->entries = zalloc(count * sizeof(*group->entries));
			if (!group->entries) {
				free(group);
				r = ENOMEM;
				goto done;
			}
		}
		group->host = host;
		group->tree = host->of_fdt;
		group->host_node = host->of_node;
		r = requirements(host, save_requirement, group);
		if (r) {
			free(group->entries);
			free(group);
			goto done;
		}
		spinlock_lock(&pwrctrl_lock);
		for (pci_pwrctrl_group *at = pwrctrl_groups; at; at = at->next)
			if (at->host == host && !at->released) {
				spinlock_unlock(&pwrctrl_lock);
				free(group->entries);
				free(group);
				r = EEXIST;
				goto done;
			}
		group->next = pwrctrl_groups;
		pwrctrl_groups = group;
		*out = group;
		spinlock_unlock(&pwrctrl_lock);
	}
	spinlock_lock(&pwrctrl_lock);
	if (group->host != host || group->released || group->busy || group->draining ||
	    group->tree != host->of_fdt || group->host_node != host->of_node) {
		spinlock_unlock(&pwrctrl_lock);
		r = EBUSY;
		goto done;
	}
	group->busy = true;
	spinlock_unlock(&pwrctrl_lock);
	r = 0;
	for (size_t i = 0; i < group->count; i++) {
		struct pwrctrl_entry *entry = &group->entries[i];

		if (entry->provider)
			continue;
		spinlock_lock(&pwrctrl_lock);
		provider = find_provider(group->tree, entry->target);
		spinlock_unlock(&pwrctrl_lock);
		if (!provider && (!entry->control || entry->control->released)) {
			r = create_control(group, entry);
			if (r)
				break;
		}
		if (!provider && entry->control && !entry->control->released) {
			entry->control->probing = true;
			r = driver_call_probe(entry->control->dev);
			entry->control->probing = false;
			if (r && r != EALREADY)
				break;
		}
		spinlock_lock(&pwrctrl_lock);
		provider = find_provider(group->tree, entry->target);
		if (!provider || !provider_ready(provider))
			r = EPROBE_DEFER;
		else if (provider->users)
			r = EBUSY;
		else {
			provider->users++;
			entry->provider = provider;
			r = 0;
		}
		spinlock_unlock(&pwrctrl_lock);
		if (r)
			break;
	}
	spinlock_lock(&pwrctrl_lock);
	group->busy = false;
	group->ready = !r;
	spinlock_unlock(&pwrctrl_lock);
done:
	device_handoff_mutation_end();
	return r;
}

static int call_power(pci_pwrctrl_provider *provider, bool on, bool *attempted)
{
	int r;

	spinlock_lock(&pwrctrl_lock);
	if (provider->busy || !provider->registered || (on && !provider_ready(provider))) {
		spinlock_unlock(&pwrctrl_lock);
		return EBUSY;
	}
	provider->busy = true;
	if (attempted)
		*attempted = true;
	provider->state = on ? PCI_PWRCTRL_ENABLING : PCI_PWRCTRL_ROLLBACK_PENDING;
	spinlock_unlock(&pwrctrl_lock);
	r = on ? provider->ops->power_on(provider) : provider->ops->power_off(provider);
	if (r < 0)
		r = -r;
	spinlock_lock(&pwrctrl_lock);
	provider->busy = false;
	provider->state = r ? PCI_PWRCTRL_ROLLBACK_PENDING :
		(on ? PCI_PWRCTRL_ACTIVE : PCI_PWRCTRL_OFF);
	spinlock_unlock(&pwrctrl_lock);
	return r;
}

static int power_off_entries(pci_pwrctrl_group *group)
{
	bool unknown = false;
	int r;

	for (size_t i = group->count; i; i--) {
		struct pwrctrl_entry *entry = &group->entries[i - 1];

		if (!entry->provider || !entry->attempted)
			continue;
		r = call_power(entry->provider, false, NULL);
		if (r) {
			group->state = PCI_PWRCTRL_ROLLBACK_PENDING;
			return r;
		}
		entry->attempted = false;
	}
	for (size_t i = 0; i < group->count; i++)
		if (!group->entries[i].provider ||
		    group->entries[i].provider->state != PCI_PWRCTRL_OFF)
			unknown = true;
	group->state = unknown ? PCI_PWRCTRL_UNKNOWN : PCI_PWRCTRL_OFF;
	return 0;
}

static int reserve_power(pci_pwrctrl_group *group)
{
	if (!group || group->released)
		return EINVAL;
	if (group->busy || group->host->root_bus || group->host->registering ||
	    group->host->scan_users)
		return EBUSY;
	group->busy = true;
	return 0;
}

int pci_pwrctrl_power_on(pci_pwrctrl_group *group)
{
	int r = device_handoff_mutation_begin();

	if (r)
		return r;
	spinlock_lock(&pwrctrl_lock);
	r = reserve_power(group);
	if (!r && (!group->ready || group->draining ||
		   group->state == PCI_PWRCTRL_ROLLBACK_PENDING)) {
		group->busy = false;
		r = EBUSY;
	}
	spinlock_unlock(&pwrctrl_lock);
	if (r)
		goto done;
	if (group->state == PCI_PWRCTRL_ACTIVE) {
		spinlock_lock(&pwrctrl_lock);
		group->busy = false;
		spinlock_unlock(&pwrctrl_lock);
		goto done;
	}
	group->state = PCI_PWRCTRL_ENABLING;
	for (size_t i = 0; i < group->count; i++) {
		struct pwrctrl_entry *entry = &group->entries[i];

		r = call_power(entry->provider, true, &entry->attempted);
		if (r) {
			int rollback = power_off_entries(group);

			if (rollback)
				r = rollback;
			break;
		}
	}
	if (!r)
		group->state = PCI_PWRCTRL_ACTIVE;
	spinlock_lock(&pwrctrl_lock);
	group->busy = false;
	spinlock_unlock(&pwrctrl_lock);
done:
	device_handoff_mutation_end();
	return r;
}

int pci_pwrctrl_power_off(pci_pwrctrl_group *group)
{
	int r = device_handoff_mutation_begin();

	if (r)
		return r;
	spinlock_lock(&pwrctrl_lock);
	r = reserve_power(group);
	spinlock_unlock(&pwrctrl_lock);
	if (!r) {
		r = power_off_entries(group);
		spinlock_lock(&pwrctrl_lock);
		group->busy = false;
		spinlock_unlock(&pwrctrl_lock);
	}
	device_handoff_mutation_end();
	return r;
}

static int unregister_control(struct pwrctrl_control *control)
{
	device *dev = control->dev;
	bool orphan, done;
	int r;

	if (control->released)
		return 0;
	control->draining = true;
	if (control->callback || control->probing)
		return EBUSY;
	orphan = device_find_by_id(dev->id) != dev && !dev->parent;
	done = orphan && dev->status == DEVICE_STOPPED &&
		!dev->unregistering && !dev->remove_pending;
	r = done ? 0 : (orphan ? driver_call_remove(dev) : device_unregister(dev));
	if (!r) {
		spinlock_lock(&pwrctrl_lock);
		control->released = true;
		assert(control->driver->users);
		control->driver->users--;
		spinlock_unlock(&pwrctrl_lock);
	}
	return r;
}

int pci_pwrctrl_destroy(pci_pwrctrl_group *group)
{
	int r = device_handoff_mutation_begin();

	if (r)
		return r;
	spinlock_lock(&pwrctrl_lock);
	if (group && group->released) {
		spinlock_unlock(&pwrctrl_lock);
		goto done;
	}
	r = reserve_power(group);
	if (!r) {
		group->draining = true;
		for (size_t i = 0; i < group->count; i++)
			if (group->entries[i].attempted) {
				group->busy = false;
				r = EBUSY;
				break;
			}
	}
	spinlock_unlock(&pwrctrl_lock);
	if (r)
		goto done;
	for (size_t i = group->count; i; i--) {
		struct pwrctrl_entry *entry = &group->entries[i - 1];

		spinlock_lock(&pwrctrl_lock);
		if (entry->provider) {
			if (entry->control)
				entry->provider->draining = true;
			assert(entry->provider->users);
			entry->provider->users--;
			entry->provider = NULL;
		}
		spinlock_unlock(&pwrctrl_lock);
		if (entry->control) {
			r = unregister_control(entry->control);
			if (r)
				break;
		}
	}
	spinlock_lock(&pwrctrl_lock);
	group->busy = false;
	if (!r) {
		group->released = true;
		group->ready = false;
	}
	spinlock_unlock(&pwrctrl_lock);
done:
	device_handoff_mutation_end();
	return r;
}

enum pci_pwrctrl_state pci_pwrctrl_get_state(const pci_pwrctrl_group *group)
{
	return group ? group->state : PCI_PWRCTRL_UNKNOWN;
}

bool pci_pwrctrl_has_requirements(const pci_pwrctrl_group *group)
{
	return group && group->count;
}

static int check_requirement(pci_host_bridge *host, int node, void *context)
{
	pci_pwrctrl_group *group = context;
	int r = EPROBE_DEFER;

	(void)host;
	spinlock_lock(&pwrctrl_lock);
	if (!group || group->released || !group->ready || group->busy || group->draining ||
	    group->state != PCI_PWRCTRL_ACTIVE)
		goto unlock;
	for (size_t i = 0; i < group->count; i++) {
		struct pwrctrl_entry *entry = &group->entries[i];

		if (entry->target == node && entry->provider &&
		    entry->provider->state == PCI_PWRCTRL_ACTIVE &&
		    provider_ready(entry->provider)) {
			r = 0;
			break;
		}
	}
unlock:
	spinlock_unlock(&pwrctrl_lock);
	return r;
}

int pci_pwrctrl_check_ready(pci_host_bridge *host)
{
	pci_pwrctrl_group *group;
	size_t count = 0;
	int r;

	r = requirements(host, count_requirement, &count);
	if (r || !count)
		return r;
	spinlock_lock(&pwrctrl_lock);
	for (group = pwrctrl_groups; group; group = group->next)
		if (group->host == host && !group->released && group->tree == host->of_fdt &&
		    group->host_node == host->of_node)
			break;
	spinlock_unlock(&pwrctrl_lock);
	return requirements(host, check_requirement, group);
}
