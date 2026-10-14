// SPDX-License-Identifier: LGPL-3.0-or-later
/* Exclusive remote addresses share the native adapter/client registry lock. */
#include "i2c-core-private.h"
#include <kernel/core/device-handoff.h>

struct i2c_remote_connection {
	i2c_adapter *adapter;
	device *consumer;
	uint16_t address;
	unsigned int active;
	bool closing;
	i2c_remote_connection *next;
};

static i2c_remote_connection *remote_connections;

bool i2c_remote_addr_busy_locked(i2c_adapter *adapter, uint16_t address)
{
	i2c_remote_connection *connection;

	for (connection = remote_connections; connection; connection = connection->next)
		if (connection->adapter == adapter && connection->address == address)
			return true;
	return false;
}

bool i2c_remote_adapter_busy_locked(i2c_adapter *adapter)
{
	i2c_remote_connection *connection;

	for (connection = remote_connections; connection; connection = connection->next)
		if (connection->adapter == adapter)
			return true;
	return false;
}

int i2c_remote_connection_acquire(device *consumer, const of_node *node,
				  uint16_t address, i2c_remote_connection **out)
{
	i2c_remote_connection *connection;
	i2c_adapter *adapter, *found = NULL;
	i2c_client *client;
	of_node adapter_node;
	fdt tree;
	int r;

	if (!out)
		return EINVAL;
	*out = NULL;
	if (!consumer || !node || address < 0x08 || address > 0x77)
		return EINVAL;
	if (!consumer->driver || consumer->status != DEVICE_PROBING ||
	    consumer->unregistering || consumer->remove_pending)
		return EBUSY;
	adapter_node = *node;
	tree = of_node_get_fdt(&consumer->of);
	if (!tree || tree != of_node_get_fdt(&adapter_node) || fdt_check_header(tree) ||
	    node->node < 0 || !fdt_get_name(tree, node->node, NULL) ||
	    consumer->of.node < 0 || !fdt_get_name(tree, consumer->of.node, NULL))
		return EINVAL;
	r = device_handoff_mutation_begin();
	if (r)
		return r;
	if (device_find_by_id(consumer->id) != consumer ||
	    device_find_by_node(tree, consumer->of.node) != consumer ||
	    !fdt_is_enabled(tree, consumer->of.node) || !fdt_is_enabled(tree, node->node)) {
		r = ENODEV;
		goto done;
	}
	connection = zalloc(sizeof(*connection));
	if (!connection) {
		r = ENOMEM;
		goto done;
	}
	spinlock_lock(&i2c_lock);
	for (adapter = i2c_adapters; adapter; adapter = adapter->next) {
		if (!adapter->of_node || adapter->of_node->node != node->node ||
		    of_node_get_fdt(adapter->of_node) != tree)
			continue;
		if (found) {
			r = EEXIST;
			goto unlock;
		}
		found = adapter;
	}
	adapter = found;
	if (!adapter || !adapter->registered || adapter->unregistering || !adapter->dev ||
	    !adapter->dev->driver || adapter->dev->status != DEVICE_STARTED ||
	    adapter->dev->unregistering || adapter->dev->remove_pending) {
		r = EPROBE_DEFER;
		goto unlock;
	}
	if (of_node_get_fdt(&adapter->dev->of) != tree || adapter->dev->of.node != node->node ||
	    device_find_by_id(adapter->dev->id) != adapter->dev ||
	    device_find_by_node(tree, node->node) != adapter->dev) {
		r = EINVAL;
		goto unlock;
	}
	for (client = clients; client; client = client->next)
		if (client->registered && client->adapter == adapter && client->addr == address)
			break;
	if (client || i2c_remote_addr_busy_locked(adapter, address)) {
		r = EBUSY;
		goto unlock;
	}
	if (adapter->users == UINT_MAX) {
		r = EOVERFLOW;
		goto unlock;
	}
	adapter->users++;
	connection->adapter = adapter;
	connection->consumer = consumer;
	connection->address = address;
	connection->next = remote_connections;
	remote_connections = connection;
	*out = connection;
	r = 0;
unlock:
	spinlock_unlock(&i2c_lock);
	if (r)
		free(connection);
done:
	device_handoff_mutation_end();
	return r;
}

int i2c_remote_transfer(i2c_remote_connection *connection, i2c_msg *messages,
			int count, int *done)
{
	i2c_remote_connection *at;
	i2c_adapter *adapter;
	int r;

	if (!done)
		return EINVAL;
	*done = 0;
	if (!connection || !messages || count <= 0)
		return EINVAL;
	r = device_handoff_mutation_begin();
	if (r)
		return r;
	spinlock_lock(&i2c_lock);
	for (at = remote_connections; at && at != connection; at = at->next)
		;
	if (!at) {
		r = ENOENT;
		goto unlock;
	}
	if (connection->closing) {
		r = EBUSY;
		goto unlock;
	}
	for (int i = 0; i < count; i++)
		if (messages[i].addr != connection->address || (messages[i].flags & I2C_M_TEN)) {
			r = EINVAL;
			goto unlock;
		}
	if (connection->active == UINT_MAX) {
		r = EOVERFLOW;
		goto unlock;
	}
	connection->active++;
	adapter = connection->adapter;
	spinlock_unlock(&i2c_lock);
	r = i2c_transfer(adapter, messages, count, done);
	spinlock_lock(&i2c_lock);
	connection->active--;
unlock:
	spinlock_unlock(&i2c_lock);
	device_handoff_mutation_end();
	return r;
}

int i2c_remote_connection_release(i2c_remote_connection *connection)
{
	i2c_remote_connection **at;
	i2c_adapter *adapter;
	int r;

	if (!connection)
		return EINVAL;
	r = device_handoff_mutation_begin();
	if (r)
		return r;
	spinlock_lock(&i2c_lock);
	for (at = &remote_connections; *at && *at != connection; at = &(*at)->next)
		;
	if (!*at) {
		r = ENOENT;
		goto unlock;
	}
	connection->closing = true;
	if (connection->active) {
		r = EBUSY;
		goto unlock;
	}
	*at = connection->next;
	adapter = connection->adapter;
	spinlock_unlock(&i2c_lock);
	i2c_put_adapter(adapter);
	free(connection);
	device_handoff_mutation_end();
	return 0;
unlock:
	spinlock_unlock(&i2c_lock);
	device_handoff_mutation_end();
	return r;
}
