// SPDX-License-Identifier: LGPL-3.0-or-later
/* Generic device ownership for opt-in PCI function drivers. */

#define TAG "pci-function"
#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/device-handoff.h>
#include <kernel/core/spinlock.h>
#include <kernel/pci/function.h>

enum function_driver_state {
	FUNCTION_REGISTERING,
	FUNCTION_LIVE,
	FUNCTION_UNREGISTERING,
	FUNCTION_RETIRED,
};

struct function_driver_record {
	const pci_function_driver *descriptor;
	pci_driver pci;
	driver generic;
	driver_probe probe;
	driver_remove remove;
	enum function_driver_state state;
	pci_function_owner *owners;
	struct function_driver_record *next;
};

struct pci_function_owner {
	struct function_driver_record *driver;
	pci_dev *pci;
	device *dev;
	device *parent;
	void *fdt;
	int node;
	unsigned int users;
	bool published;
	bool probing;
	bool callback;
	bool callback_probe;
	bool quiescing;
	bool unregistering;
	bool draining_children;
	bool released;
	pci_function_child *children;
	pci_function_owner *next;
};

struct pci_function_child {
	const pci_function_child_driver *descriptor;
	pci_function_owner *owner;
	driver generic;
	driver_probe probe;
	driver_remove remove;
	device *dev;
	unsigned int users;
	bool published;
	bool publishing;
	bool probing;
	bool callback;
	bool draining;
	bool unregistering;
	bool released;
	pci_function_child *next;
};

/* Records follow the existing generic-device and PCI tombstone lifetime. */
static struct function_driver_record *function_drivers;
static spinlock function_lock = spinlock_initiator;

static bool child_role_valid(enum pci_function_role role)
{
	return role == PCI_FUNCTION_GPIO || role == PCI_FUNCTION_MAC;
}

static struct function_driver_record *find_driver(const pci_function_driver *drv)
{
	struct function_driver_record *record;

	for (record = function_drivers; record; record = record->next)
		if (record->descriptor == drv && record->state != FUNCTION_RETIRED)
			return record;
	return NULL;
}

static pci_function_owner *find_owner(device *dev)
{
	struct function_driver_record *record;
	pci_function_owner *owner;

	for (record = function_drivers; record; record = record->next)
		for (owner = record->owners; owner; owner = owner->next)
			if (owner->dev == dev)
				return owner;
	return NULL;
}

static pci_function_owner *find_pci_owner(pci_dev *pci)
{
	struct function_driver_record *record;
	pci_function_owner *owner;

	for (record = function_drivers; record; record = record->next)
		for (owner = record->owners; owner; owner = owner->next)
			if (owner->pci == pci && !owner->released)
				return owner;
	return NULL;
}

static pci_function_child *find_child(device *dev)
{
	struct function_driver_record *record;
	pci_function_owner *owner;
	pci_function_child *child;

	for (record = function_drivers; record; record = record->next)
		for (owner = record->owners; owner; owner = owner->next)
			for (child = owner->children; child; child = child->next)
				if (child->dev == dev)
					return child;
	return NULL;
}

static bool owner_has_children(const pci_function_owner *owner)
{
	pci_function_child *child;

	for (child = owner->children; child; child = child->next)
		if (!child->released)
			return true;
	return false;
}

static int function_unregister_device(device *dev)
{
	bool orphan, done;

	orphan = device_find_by_id(dev->id) != dev;
	spinlock_lock(&dev->lock);
	orphan = orphan && !dev->parent;
	done = orphan && dev->status == DEVICE_STOPPED &&
		!dev->unregistering && !dev->remove_pending;
	spinlock_unlock(&dev->lock);
	if (done)
		return 0;
	/* A rejected probe of an unregistered tombstone can leave FAILED state. */
	return orphan ? driver_call_remove(dev) : device_unregister(dev);
}

static int owner_drain_children(pci_function_owner *owner)
{
	pci_function_child *child;
	int r = 0;

	spinlock_lock(&function_lock);
	if (owner->draining_children || owner->probing) {
		spinlock_unlock(&function_lock);
		return EBUSY;
	}
	owner->draining_children = true;
	child = owner->children;
	spinlock_unlock(&function_lock);
	for (; child; child = child->next) {
		r = pci_function_child_unregister(child);
		if (r)
			break;
	}
	spinlock_lock(&function_lock);
	owner->draining_children = false;
	spinlock_unlock(&function_lock);
	return r;
}

static int function_probe_check(device *dev)
{
	pci_function_owner *owner;
	pci_host_bridge *host;
	int r = 0;

	spinlock_lock(&function_lock);
	owner = find_owner(dev);
	if (!owner || owner->released || !owner->published || owner->pci->removed ||
	    dev->driver != &owner->driver->generic ||
	    owner->pci->driver != &owner->driver->pci ||
	    !owner->pci->bus || !owner->pci->bus->domain) {
		r = ENODEV;
	} else if (owner->quiescing || owner->unregistering || owner->callback ||
		   owner->driver->state != FUNCTION_LIVE) {
		r = EBUSY;
	} else {
		host = owner->pci->bus->domain->host;
		if (!host || host->dev != owner->parent || dev->parent != owner->parent ||
		    device_find_by_id(dev->id) != dev ||
		    device_find_by_id(owner->parent->id) != owner->parent)
			r = ENODEV;
	}
	spinlock_unlock(&function_lock);
	return r;
}

static int owner_callback(device *dev, bool probe)
{
	pci_function_owner *owner;
	struct function_driver_record *record;
	bool retained = false;
	int r;

	spinlock_lock(&function_lock);
	owner = find_owner(dev);
	if (!owner || owner->released || !owner->published) {
		r = ENODEV;
		goto unlock;
	}
	record = owner->driver;
	if (probe && (owner->pci->removed || dev->parent != owner->parent ||
		      device_find_by_id(dev->id) != dev)) {
		owner->quiescing = true;
		r = ENODEV;
		goto unlock;
	}
	if (owner->callback || (probe && (owner->quiescing ||
					 record->state != FUNCTION_LIVE))) {
		r = EBUSY;
		goto unlock;
	}
	if (!probe) {
		owner->quiescing = true;
		if (owner->probing || owner->draining_children) {
			r = EBUSY;
			goto unlock;
		}
	}
	owner->callback = true;
	owner->callback_probe = probe;
	spinlock_unlock(&function_lock);
	if (probe) {
		r = record->probe(dev);
	} else {
		r = owner_drain_children(owner);
		spinlock_lock(&function_lock);
		if (!r && (owner_has_children(owner) || owner->users))
			r = EBUSY;
		spinlock_unlock(&function_lock);
		if (!r && record->remove)
			r = record->remove(dev);
	}
	spinlock_lock(&function_lock);
	if (probe && r && owner_has_children(owner))
		retained = true;
	owner->callback = false;
	owner->callback_probe = false;
	spinlock_unlock(&function_lock);
	if (retained) {
		spinlock_lock(&dev->lock);
		dev->remove_pending = true;
		dev->remove_detach_only = false;
		spinlock_unlock(&dev->lock);
	}
	return r;
unlock:
	spinlock_unlock(&function_lock);
	return r;
}

static int function_probe(device *dev)
{
	return owner_callback(dev, true);
}

static int function_remove(device *dev)
{
	return owner_callback(dev, false);
}

static int function_pci_probe(pci_dev *pci, const struct pci_device_id *id)
{
	struct function_driver_record *record;
	pci_function_owner *owner, *other;
	pci_host_bridge *host;
	device *parent, *existing;
	of_node node;
	bool available;
	int r;

	if (!pci || !id || pci->removed || !pci->bus || !pci->bus->domain)
		return ENODEV;
	host = pci->bus->domain->host;
	if (!host || !host->dev)
		return ENODEV;
	parent = host->dev;
	if (!parent->driver || !pci_dma_device(pci) ||
	    device_find_by_id(parent->id) != parent)
		return ENODEV;
	r = pci_of_function_node(pci, &node, &available);
	if (r && r != ENOENT)
		return r;
	if (!r && !available)
		return ENODEV;
	if (!r) {
		existing = device_find_owner_by_node(of_node_get_fdt(&node), node.node);
		if (existing)
			return EEXIST;
	}
	owner = zalloc(sizeof(*owner));
	if (!owner)
		return ENOMEM;
	owner->pci = pci;
	owner->parent = parent;
	owner->node = r == ENOENT ? -1 : node.node;
	owner->fdt = r == ENOENT ? NULL : of_node_get_fdt(&node);
	spinlock_lock(&function_lock);
	for (record = function_drivers; record; record = record->next)
		if (&record->pci == pci->driver)
			break;
	if (!record || (record->state != FUNCTION_REGISTERING &&
			record->state != FUNCTION_LIVE) || find_pci_owner(pci)) {
		r = EBUSY;
		goto discard;
	}
	for (struct function_driver_record *at = function_drivers; at; at = at->next)
		for (other = at->owners; other; other = other->next)
			if (!other->released && owner->fdt &&
			    other->fdt == owner->fdt && other->node == owner->node) {
				r = EEXIST;
				goto discard;
			}
	owner->driver = record;
	owner->probing = true;
	owner->next = record->owners;
	record->owners = owner;
	spinlock_unlock(&function_lock);
	owner->dev = device_create_by_driver(&record->generic);
	if (!owner->dev) {
		spinlock_lock(&function_lock);
		owner->released = true;
		owner->probing = false;
		spinlock_unlock(&function_lock);
		return errno ? errno : ENOMEM;
	}
	snprintf(owner->dev->id, sizeof(owner->dev->id), "pci-function-%04x:%02x:%02x.%u",
		 pci->bus->domain->number, pci->bus->number, PCI_SLOT(pci->devfn),
		 PCI_FUNC(pci->devfn));
	if (owner->fdt) {
		owner->dev->of.fdt = &owner->fdt;
		owner->dev->of.node = owner->node;
	}
	r = device_register(parent, owner->dev);
	spinlock_lock(&function_lock);
	owner->published = !r;
	owner->released = r != 0;
	owner->probing = false;
	spinlock_unlock(&function_lock);
	return r;
discard:
	spinlock_unlock(&function_lock);
	free(owner);
	return r;
}

static int function_pci_quiesce(pci_dev *pci)
{
	pci_function_owner *owner;
	int r;

	spinlock_lock(&function_lock);
	owner = find_pci_owner(pci);
	if (!owner) {
		spinlock_unlock(&function_lock);
		return 0;
	}
	owner->quiescing = true;
	if (owner->probing || owner->callback || owner->unregistering ||
	    owner->draining_children) {
		spinlock_unlock(&function_lock);
		return EBUSY;
	}
	owner->unregistering = true;
	spinlock_unlock(&function_lock);
	r = owner_drain_children(owner);
	spinlock_lock(&function_lock);
	if (!r && (owner_has_children(owner) || owner->users))
		r = EBUSY;
	spinlock_unlock(&function_lock);
	if (!r && owner->published)
		r = function_unregister_device(owner->dev);
	spinlock_lock(&function_lock);
	owner->unregistering = false;
	if (!r)
		owner->published = false;
	spinlock_unlock(&function_lock);
	return r;
}

static void function_pci_remove(pci_dev *pci)
{
	pci_function_owner *owner;

	spinlock_lock(&function_lock);
	owner = find_pci_owner(pci);
	if (owner) {
		assert(!owner->published && !owner->users && !owner->callback &&
		       !owner->draining_children && !owner_has_children(owner));
		owner->released = true;
	}
	spinlock_unlock(&function_lock);
}

int pci_function_probe_pending(const pci_function_driver *drv)
{
	struct function_driver_record *record;
	pci_function_owner *owner;
	pci_function_child *child;
	int r, result = 0;

	r = device_handoff_mutation_begin();
	if (r)
		return r;
	spinlock_lock(&function_lock);
	record = find_driver(drv);
	if (!record || record->state != FUNCTION_LIVE) {
		spinlock_unlock(&function_lock);
		result = ENODEV;
		goto done;
	}
	owner = record->owners;
	spinlock_unlock(&function_lock);
	for (; owner; owner = owner->next) {
		spinlock_lock(&function_lock);
		if (owner->released || !owner->published || owner->quiescing ||
		    owner->probing || owner->callback || record->state != FUNCTION_LIVE ||
		    owner->dev->status == DEVICE_STARTED) {
			spinlock_unlock(&function_lock);
			continue;
		}
		owner->probing = true;
		spinlock_unlock(&function_lock);
		r = driver_call_probe(owner->dev);
		spinlock_lock(&function_lock);
		owner->probing = false;
		spinlock_unlock(&function_lock);
		if (r && r != EALREADY && !result)
			result = r;
	}
	for (owner = record->owners; owner; owner = owner->next) {
		for (child = owner->children; child; child = child->next) {
			spinlock_lock(&function_lock);
			if (owner->released || !owner->published || owner->quiescing ||
			    owner->probing || owner->callback ||
			    record->state != FUNCTION_LIVE ||
			    owner->dev->status != DEVICE_STARTED ||
			    owner->dev->remove_pending || owner->dev->unregistering ||
			    child->released || !child->published || child->publishing ||
			    child->draining || child->unregistering || child->callback ||
			    child->probing || child->dev->remove_pending ||
			    child->dev->status == DEVICE_STARTED) {
				spinlock_unlock(&function_lock);
				continue;
			}
			child->probing = true;
			spinlock_unlock(&function_lock);
			r = driver_call_probe(child->dev);
			spinlock_lock(&function_lock);
			child->probing = false;
			spinlock_unlock(&function_lock);
			if (r && r != EALREADY && !result)
				result = r;
		}
	}
done:
	device_handoff_mutation_end();
	return result;
}

int pci_function_driver_register(const pci_function_driver *drv)
{
	struct function_driver_record *record;
	int r;

	if (!drv || !drv->owner_driver || !drv->id_table ||
	    !drv->owner_driver->id[0] || !drv->owner_driver->probe ||
	    drv->owner_driver->probe_check ||
	    !memchr(drv->owner_driver->id, 0, sizeof(drv->owner_driver->id)) ||
	    drv->owner_driver->type != DRIVER_GENERIC || drv->owner_driver->of ||
	    drv->owner_driver->features.mmio || drv->owner_driver->features.irq ||
	    drv->owner_driver->features.translatable)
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
	record->generic = *drv->owner_driver;
	record->probe = record->generic.probe;
	record->remove = record->generic.remove;
	record->generic.probe = function_probe;
	record->generic.remove = function_remove;
	record->generic.probe_check = function_probe_check;
	record->pci = (pci_driver) {
		.name = record->generic.id,
		.id_table = drv->id_table,
		.probe = function_pci_probe,
		.quiesce = function_pci_quiesce,
		.remove = function_pci_remove,
		.handoff = drv->handoff,
	};
	spinlock_lock(&function_lock);
	if (find_driver(drv)) {
		spinlock_unlock(&function_lock);
		free(record);
		r = EEXIST;
		goto done;
	}
	record->next = function_drivers;
	function_drivers = record;
	spinlock_unlock(&function_lock);
	r = pci_register_driver(&record->pci);
	spinlock_lock(&function_lock);
	record->state = r ? FUNCTION_RETIRED : FUNCTION_LIVE;
	spinlock_unlock(&function_lock);
	if (!r)
		(void)pci_function_probe_pending(drv);
done:
	device_handoff_mutation_end();
	return r;
}

int pci_function_driver_unregister(const pci_function_driver *drv)
{
	struct function_driver_record *record;
	int r;

	r = device_handoff_mutation_begin();
	if (r)
		return r;
	spinlock_lock(&function_lock);
	record = find_driver(drv);
	if (!record || record->state != FUNCTION_LIVE) {
		spinlock_unlock(&function_lock);
		r = record ? EBUSY : ENOENT;
		goto done;
	}
	record->state = FUNCTION_UNREGISTERING;
	spinlock_unlock(&function_lock);
	r = pci_try_unregister_driver(&record->pci);
	spinlock_lock(&function_lock);
	record->state = r ? FUNCTION_LIVE : FUNCTION_RETIRED;
	spinlock_unlock(&function_lock);
done:
	device_handoff_mutation_end();
	return r;
}

static int owner_get(device *dev, const pci_function_driver *drv,
		     enum pci_function_role role, pci_function_owner **out, bool ready)
{
	pci_function_owner *owner;
	int r = 0;

	if (out)
		*out = NULL;
	if (!dev || !drv || !out || role != PCI_FUNCTION_OWNER)
		return EINVAL;
	spinlock_lock(&function_lock);
	owner = find_owner(dev);
	if (!owner || owner->driver->descriptor != drv ||
	    dev->driver != &owner->driver->generic || owner->released) {
		r = ENODEV;
	} else if (!ready && !owner->callback) {
		r = EBUSY;
	} else if (ready && (!owner->published || owner->quiescing ||
			     owner->driver->state != FUNCTION_LIVE ||
			     dev->status != DEVICE_STARTED || dev->remove_pending ||
			     dev->unregistering || owner->pci->removed)) {
		r = EPROBE_DEFER;
	} else if (ready && owner->users == UINT_MAX) {
		r = EOVERFLOW;
	} else {
		if (ready)
			owner->users++;
		*out = owner;
	}
	spinlock_unlock(&function_lock);
	return r;
}

int pci_function_for_callback(device *dev, const pci_function_driver *drv,
			      enum pci_function_role role, pci_function_owner **out)
{
	return owner_get(dev, drv, role, out, false);
}

int pci_function_get_ready(device *dev, const pci_function_driver *drv,
			   enum pci_function_role role, pci_function_owner **out)
{
	return owner_get(dev, drv, role, out, true);
}

void pci_function_put(pci_function_owner *owner)
{
	if (!owner)
		return;
	spinlock_lock(&function_lock);
	assert(owner->users);
	owner->users--;
	spinlock_unlock(&function_lock);
}

device *pci_function_dma_device(const pci_function_owner *owner)
{
	return owner && !owner->released ? pci_dma_device(owner->pci) : NULL;
}

pci_dev *pci_function_pci_device(const pci_function_owner *owner)
{
	return owner && !owner->released ? owner->pci : NULL;
}

static int child_probe_check_locked(pci_function_child *child, device *dev)
{
	pci_function_owner *owner;
	pci_host_bridge *host;

	if (!child || child->released || !child->published ||
	    dev->driver != &child->generic)
		return ENODEV;
	owner = child->owner;
	if (owner->released || !owner->published || owner->pci->removed ||
	    owner->dev->driver != &owner->driver->generic ||
	    owner->pci->driver != &owner->driver->pci ||
	    !owner->pci->bus || !owner->pci->bus->domain)
		return ENODEV;
	if (child->draining || child->publishing || child->unregistering ||
	    child->callback || owner->quiescing || owner->unregistering ||
	    owner->callback || owner->driver->state != FUNCTION_LIVE ||
	    owner->dev->remove_pending || owner->dev->unregistering)
		return EBUSY;
	host = owner->pci->bus->domain->host;
	if (!host || host->dev != owner->parent || dev->parent != owner->dev ||
	    owner->dev->parent != owner->parent ||
	    device_find_by_id(dev->id) != dev ||
	    device_find_by_id(owner->dev->id) != owner->dev ||
	    device_find_by_id(owner->parent->id) != owner->parent)
		return ENODEV;
	return 0;
}

static int child_probe_check(device *dev)
{
	int r;

	spinlock_lock(&function_lock);
	r = child_probe_check_locked(find_child(dev), dev);
	spinlock_unlock(&function_lock);
	return r;
}

static int child_callback(device *dev, bool probe)
{
	pci_function_child *child;
	int r;

	spinlock_lock(&function_lock);
	child = find_child(dev);
	if (!child || child->released || !child->published ||
	    child->owner->released || dev->driver != &child->generic) {
		r = ENODEV;
		goto unlock;
	}
	if (child->callback || child->publishing) {
		r = EBUSY;
		goto unlock;
	}
	if (probe) {
		r = child_probe_check_locked(child, dev);
		if (r)
			goto unlock;
	} else {
		child->draining = true;
		if (child->users || child->probing) {
			r = EBUSY;
			goto unlock;
		}
	}
	child->callback = true;
	spinlock_unlock(&function_lock);
	r = probe ? child->probe(dev) : (child->remove ? child->remove(dev) : 0);
	spinlock_lock(&function_lock);
	child->callback = false;
unlock:
	spinlock_unlock(&function_lock);
	return r;
}

static int child_probe(device *dev)
{
	return child_callback(dev, true);
}

static int child_remove(device *dev)
{
	return child_callback(dev, false);
}

int pci_function_child_publish(pci_function_owner *owner,
			       const pci_function_child_driver *drv,
			       const void *init, size_t init_size,
			       pci_function_child **out)
{
	pci_function_child *child, *other;
	const driver *generic;
	int r;

	if (out)
		*out = NULL;
	if (!owner || !drv || !out || !child_role_valid(drv->role) ||
	    !drv->child_driver)
		return EINVAL;
	generic = drv->child_driver;
	if (!generic->id[0] || !generic->probe || generic->probe_check ||
	    !memchr(generic->id, 0, sizeof(generic->id)) ||
	    generic->type != DRIVER_GENERIC || generic->of ||
	    generic->features.mmio || generic->features.irq ||
	    generic->features.translatable ||
	    (!!init != !!init_size) ||
	    (init && (init_size != generic->data_size || generic->data_init)))
		return EINVAL;
	r = device_handoff_mutation_begin();
	if (r)
		return r;
	child = zalloc(sizeof(*child));
	if (!child) {
		r = ENOMEM;
		goto done;
	}
	child->descriptor = drv;
	child->owner = owner;
	child->generic = *generic;
	child->probe = generic->probe;
	child->remove = generic->remove;
	child->generic.probe = child_probe;
	child->generic.remove = child_remove;
	child->generic.probe_check = child_probe_check;
	spinlock_lock(&function_lock);
	if (owner->released || !owner->published || owner->quiescing ||
	    owner->unregistering || !owner->callback || !owner->callback_probe ||
	    owner->driver->state != FUNCTION_LIVE ||
	    owner->dev->status != DEVICE_PROBING) {
		r = EBUSY;
		goto discard;
	}
	for (other = owner->children; other; other = other->next) {
		if (!other->released && other->descriptor->role == drv->role) {
			r = EEXIST;
			goto discard;
		}
	}
	child->publishing = true;
	child->next = owner->children;
	owner->children = child;
	spinlock_unlock(&function_lock);
	child->dev = device_create_by_driver(&child->generic);
	if (!child->dev) {
		r = errno ? errno : ENOMEM;
		goto published;
	}
	if (init)
		memcpy(child->dev->data, init, init_size);
	snprintf(child->dev->id, sizeof(child->dev->id),
		 "pci-%s-%04x:%02x:%02x.%u",
		 drv->role == PCI_FUNCTION_MAC ? "mac" : "gpio",
		 owner->pci->bus->domain->number, owner->pci->bus->number,
		 PCI_SLOT(owner->pci->devfn), PCI_FUNC(owner->pci->devfn));
	r = device_register(owner->dev, child->dev);
published:
	spinlock_lock(&function_lock);
	child->published = !r;
	child->released = r != 0;
	child->publishing = false;
	if (!r)
		*out = child;
	spinlock_unlock(&function_lock);
done:
	device_handoff_mutation_end();
	return r;
discard:
	spinlock_unlock(&function_lock);
	free(child);
	goto done;
}

int pci_function_child_for_callback(device *dev,
				    const pci_function_child_driver *drv,
				    enum pci_function_role role,
				    pci_function_child **out)
{
	pci_function_child *child;
	int r = 0;

	if (out)
		*out = NULL;
	if (!dev || !drv || !out || !child_role_valid(role) ||
	    drv->role != role)
		return EINVAL;
	spinlock_lock(&function_lock);
	child = find_child(dev);
	if (!child || child->released || child->descriptor != drv ||
	    dev->driver != &child->generic)
		r = ENODEV;
	else if (!child->callback)
		r = EBUSY;
	else
		*out = child;
	spinlock_unlock(&function_lock);
	return r;
}

pci_function_owner *pci_function_child_parent(const pci_function_child *child)
{
	return child && !child->released && !child->owner->released ? child->owner : NULL;
}

device *pci_function_child_device(const pci_function_child *child)
{
	return child && !child->released ? child->dev : NULL;
}

int pci_function_child_get_ready(device *parent,
				 const pci_function_driver *parent_driver,
				 const pci_function_child_driver *child_driver,
				 enum pci_function_role role,
				 pci_function_child **out)
{
	pci_function_owner *owner;
	pci_function_child *child;
	int r = ENODEV;

	if (out)
		*out = NULL;
	if (!parent || !parent_driver || !child_driver || !out ||
	    !child_role_valid(role) || child_driver->role != role)
		return EINVAL;
	spinlock_lock(&function_lock);
	owner = find_owner(parent);
	if (!owner || owner->released || owner->driver->descriptor != parent_driver ||
	    parent->driver != &owner->driver->generic)
		goto unlock;
	for (child = owner->children; child; child = child->next) {
		if (child->released || child->descriptor != child_driver)
			continue;
		if (child_probe_check_locked(child, child->dev) ||
		    parent->status != DEVICE_STARTED ||
		    child->dev->status != DEVICE_STARTED ||
		    child->dev->remove_pending || child->dev->unregistering)
			r = EPROBE_DEFER;
		else if (child->users == UINT_MAX)
			r = EOVERFLOW;
		else {
			child->users++;
			*out = child;
			r = 0;
		}
		break;
	}
unlock:
	spinlock_unlock(&function_lock);
	return r;
}

void pci_function_child_put(pci_function_child *child)
{
	if (!child)
		return;
	spinlock_lock(&function_lock);
	assert(child->users);
	child->users--;
	spinlock_unlock(&function_lock);
}

int pci_function_child_unregister(pci_function_child *child)
{
	int r;

	if (!child)
		return EINVAL;
	r = device_handoff_mutation_begin();
	if (r)
		return r;
	spinlock_lock(&function_lock);
	if (child->released) {
		r = 0;
		goto unlock;
	}
	child->draining = true;
	if (child->publishing || child->probing || child->callback || child->unregistering) {
		r = EBUSY;
		goto unlock;
	}
	child->unregistering = true;
	spinlock_unlock(&function_lock);
	/* Native removal closes provider admission before the typed-ref check. */
	r = function_unregister_device(child->dev);
	spinlock_lock(&function_lock);
	child->unregistering = false;
	if (!r) {
		assert(!child->users);
		child->published = false;
		child->released = true;
	}
unlock:
	spinlock_unlock(&function_lock);
	device_handoff_mutation_end();
	return r;
}
