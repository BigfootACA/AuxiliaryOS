// SPDX-License-Identifier: LGPL-3.0-or-later
/* Typed transport association for generic OF functional devices. */

#include "i2c-core-private.h"
#include<kernel/core/of.h>

int i2c_device_init(device *dev, i2c_device *connection)
{
	i2c_client *client;
	i2c_adapter *adapter;
	uint32_t address;
	int parent, r = 0;
	fdt tree;

	if (!dev || !connection)
		return EINVAL;
	if (connection->dev || connection->client)
		return EALREADY;
	if (!dev->driver || dev->status != DEVICE_PROBING ||
	    dev->unregistering || dev->remove_pending)
		return EBUSY;
	tree = of_node_get_fdt(&dev->of);
	if (!tree || dev->of.node < 0 ||
	    device_find_by_node(tree, dev->of.node) != dev ||
	    !fdt_is_enabled(tree, dev->of.node))
		return ENODEV;
	parent = of_parent_offset(tree, dev->of.node);
	if (parent < 0 || of_count_u32(&dev->of, "reg") != 1 ||
	    of_read_u32(&dev->of, "reg", &address) || address > 0x7f)
		return EINVAL;

	spinlock_lock(&i2c_lock);
	for (client = clients; client; client = client->next)
		if (client->registered && client->of_node.node == dev->of.node &&
		    of_node_get_fdt(&client->of_node) == tree)
			break;
	adapter = client ? client->adapter : NULL;
	if (!adapter || !adapter->registered || adapter->unregistering) {
		r = EPROBE_DEFER;
	} else if (!adapter->dev || adapter->dev != dev->parent ||
		 !adapter->of_node || adapter->of_node->node != parent ||
		 of_node_get_fdt(adapter->of_node) != tree ||
		 client->addr != address || (client->flags & I2C_M_TEN)) {
		r = EINVAL;
	} else if (adapter->dev->status != DEVICE_STARTED ||
		 adapter->dev->unregistering || adapter->dev->remove_pending) {
		r = EPROBE_DEFER;
	} else if (client->driver || client->probing ||
		 (client->owned_users && client->dev != dev)) {
		r = EBUSY;
	} else if (!!client->dev != !!client->owned_users) {
		r = EINVAL;
	} else if (client->owned_users == UINT_MAX) {
		r = EOVERFLOW;
	} else {
		client->dev = dev;
		client->owned_users++;
		connection->dev = dev;
		connection->client = client;
	}
	spinlock_unlock(&i2c_lock);
	return r;
}

int i2c_device_release(i2c_device *connection)
{
	i2c_client *client;
	int r = 0;

	if (!connection)
		return EINVAL;
	if (!connection->dev && !connection->client)
		return 0;
	if (!connection->dev || !connection->client)
		return EINVAL;
	spinlock_lock(&i2c_lock);
	for (client = clients; client && client != connection->client;
	     client = client->next)
		;
	if (!client || !client->registered) {
		r = ENOENT;
	} else if (client->dev != connection->dev || !client->owned_users) {
		r = EINVAL;
	} else {
		if (!--client->owned_users)
			client->dev = NULL;
		connection->client = NULL;
		connection->dev = NULL;
	}
	spinlock_unlock(&i2c_lock);
	return r;
}
