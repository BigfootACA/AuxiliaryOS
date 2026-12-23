/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "adb-tcp"
#include <kernel/ns/capable.h>
#include "adb.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/boot.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/initdata.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/net/netdevice.h>
#include <kernel/net/socket.h>
#include <kernel/task/handoff.h>
#include <kernel/task/workqueue.h>
#include <netinet/in.h>

struct adb_tcp_client {
	adb_state state;
	file *stream;
	mutex protocol;
	task *writer;
	uint8_t payload[ADB_MAX_PAYLOAD];
};

static mutex tcp_control = mutex_initiator("adb-tcp-control");
static spinlock tcp_lock = spinlock_initiator;
static file *tcp_listener, *tcp_stream;
static task *tcp_worker;
static workqueue *tcp_control_queue;
static bool tcp_stopping, tcp_wanted;
static uint16_t tcp_port = 5555;
static char tcp_interface[NETDEV_NAME_LEN] = "ncm0";
static uint32_t tcp_ifindex;
static ipcbus_kproperty *tcp_status;
static int tcp_error;
static uint64_t tcp_generation;
static int tcp_accept_error;
#ifndef CONFIG_AUXINSTALL_ENFORCING
static unsigned int tcp_test_accept_failures;
#endif
static void adb_tcp_update(work_struct *work);
static DECLARE_DELAYED_WORK(tcp_update, adb_tcp_update);
static struct {
	bool enabled;
	uint16_t port;
	char interface[NETDEV_NAME_LEN];
	uint64_t generation;
} tcp_request = { .port = 5555, .interface = "ncm0" };

static int adb_tcp_transfer(file *stream, void *data, size_t length, bool write)
{
	uint8_t *at = data;
	while (length) {
		size_t used = 0;
		int r = write ? file_write(stream, at, length, &used) :
				file_read(stream, at, length, &used);
		if (r)
			return r;
		if (!used)
			return ECONNRESET;
		at += used;
		length -= used;
	}
	return 0;
}

static void adb_tcp_notify(adb_state *state)
{
	wait_queue_wake_all(&state->changed);
}

static void adb_tcp_disconnect(struct adb_tcp_client *client)
{
	uintn_t flags = spinlock_lock_irqsave(&client->state.tx_lock);

	client->state.configured = false;
	spinlock_unlock_irqrestore(&client->state.tx_lock, flags);
	adb_auth_cancel(&client->state);
	(void)socket_shutdown(socket_from_file(client->stream), SHUT_RDWR);
	wait_queue_wake_all(&client->state.changed);
}

static int adb_tcp_writer(void *argument)
{
	struct adb_tcp_client *client = argument;
	adb_state *state = &client->state;

	for (;;) {
		uintn_t flags = spinlock_lock_irqsave(&state->tx_lock);
		adb_tx_frame *frame;
		bool authorize;
		int r = 0;

		while (state->configured && !state->tx_count && !state->auth_allow && !r)
			r = sched_handoff_wait(&state->changed, &state->tx_lock, &flags, 0);
		if (!state->configured || r) {
			spinlock_unlock_irqrestore(&state->tx_lock, flags);
			break;
		}
		authorize = state->auth_allow && state->tx_count < ADB_TX_QUEUE_DEPTH;
		frame = state->tx_count ? &state->tx_frames[state->tx_head] : NULL;
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		/* Receive may hold protocol while waiting for transmit space. */
		if (authorize && !mutex_trylock(&client->protocol)) {
			flags = spinlock_lock_irqsave(&state->tx_lock);
			bool room = state->tx_count < ADB_TX_QUEUE_DEPTH;
			spinlock_unlock_irqrestore(&state->tx_lock, flags);
			if (room && adb_auth_take(state)) {
				state->challenge_pending = false;
				(void)adb_protocol_authorized(state);
			}
			mutex_unlock(&client->protocol);
			continue;
		}
		if (!frame) {
			task_yield();
			continue;
		}
		r = adb_tcp_transfer(client->stream, &frame->message, sizeof(frame->message), true);
		if (!r && frame->payload_length)
			r = adb_tcp_transfer(client->stream, frame->payload, frame->payload_length, true);
		if (r)
			break;
		flags = spinlock_lock_irqsave(&state->tx_lock);
		state->tx_head = (state->tx_head + 1) % ADB_TX_QUEUE_DEPTH;
		state->tx_count--;
		state->tx_active = state->tx_count != 0;
		spinlock_unlock_irqrestore(&state->tx_lock, flags);
		wait_queue_wake_all(&state->changed);
	}
	adb_tcp_disconnect(client);
	return 0;
}

static void adb_tcp_session(file *stream)
{
	struct adb_tcp_client *client = zalloc(sizeof(*client));
	adb_state *state;
	int r;

	if (!client)
		return;
	client->stream = stream;
	state = &client->state;
	mutex_init(&client->protocol, "adb-tcp-protocol");
	spinlock_init(&state->tx_lock);
	adb_reverse_init(state);
	state->changed = (wait_queue)wait_queue_initiator("adb-tcp");
	completion_init(&state->rx_ready, "adb-tcp-auth");
	state->configured = true;
	state->tx_notify = adb_tcp_notify;
#ifndef CONFIG_AUXINSTALL_ENFORCING
	adb_state_register(state);
#endif
	if (adb_auth_init(state))
		goto done;
	client->writer = task_create_kernel_ex("adb-tcp-tx", adb_tcp_writer, client,
					      TASK_PRIORITY_DEFAULT, false);
	if (!client->writer)
		goto done;
	if (task_start(client->writer)) {
		task_free(client->writer);
		client->writer = NULL;
		goto done;
	}
	while (state->configured) {
		adb_message message;
		size_t length;
		uint32_t command, version, checksum = 0;

		if (adb_tcp_transfer(stream, &message, sizeof(message), false))
			break;
		command = usb_get_le32(&message.command);
		length = usb_get_le32(&message.data_length);
		if (usb_get_le32(&message.magic) != (command ^ UINT32_MAX) ||
		    length > sizeof(client->payload))
			break;
		if (length && adb_tcp_transfer(stream, client->payload, length, false))
			break;
		version = command == ADB_COMMAND_CNXN ? usb_get_le32(&message.arg0) : state->peer_version;
		if (version < ADB_PROTOCOL_VERSION) {
			for (size_t i = 0; i < length; i++)
				checksum += client->payload[i];
			if (checksum != usb_get_le32(&message.data_checksum))
				break;
		}
		(void)mutex_lock_uninterruptible(&client->protocol);
		r = adb_protocol_receive(state, &message, client->payload, length);
		mutex_unlock(&client->protocol);
		if (r && r != EACCES && r != ENOTSUP)
			break;
	}
done:
	adb_tcp_disconnect(client);
	(void)mutex_lock_uninterruptible(&client->protocol);
	adb_protocol_reset(state);
	mutex_unlock(&client->protocol);
	if (client->writer)
		(void)task_join(client->writer, NULL);
	adb_sessions_stop(state);
	if (__atomic_load_n(&state->worker_timeout, __ATOMIC_ACQUIRE))
		return;
#ifndef CONFIG_AUXINSTALL_ENFORCING
	adb_state_unregister(state);
#endif
	adb_auth_destroy(state);
	adb_tx_buffers_free(state);
	free(client);
}

static int adb_tcp_server(void *argument)
{
	file *listener = argument;
	while (!__atomic_load_n(&tcp_stopping, __ATOMIC_ACQUIRE)) {
		file *stream = NULL;
		int r;

#ifndef CONFIG_AUXINSTALL_ENFORCING
		if (tcp_test_accept_failures) {
			tcp_test_accept_failures--;
			r = ENOMEM;
		} else {
#endif
			r = socket_accept(socket_from_file(listener), 0, NULL, &stream);
#ifndef CONFIG_AUXINSTALL_ENFORCING
		}
#endif
		if (r) {
			if (!__atomic_load_n(&tcp_stopping, __ATOMIC_ACQUIRE)) {
				__atomic_store_n(&tcp_accept_error, r, __ATOMIC_RELEASE);
				mod_delayed_work(tcp_control_queue, &tcp_update, 0);
			}
			break;
		}
		spinlock_lock(&tcp_lock);
		if (!__atomic_load_n(&tcp_stopping, __ATOMIC_ACQUIRE))
			tcp_stream = file_ref(stream);
		spinlock_unlock(&tcp_lock);
		if (!__atomic_load_n(&tcp_stopping, __ATOMIC_ACQUIRE))
			adb_tcp_session(stream);
		spinlock_lock(&tcp_lock);
		file *held = tcp_stream;
		tcp_stream = NULL;
		spinlock_unlock(&tcp_lock);
		file_unref(held);
		file_unref(stream);
	}
	return 0;
}

static void adb_tcp_publish(void)
{
	uint64_t bytes[64];
	ipcbus_writer writer;
	const void *data;
	size_t length;
	ipcbus_writer_init(&writer, bytes, sizeof(bytes));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "enabled");
	ipcbus_write_bool(&writer, tcp_wanted);
	ipcbus_write_key(&writer, "generation");
	ipcbus_write_int(&writer, tcp_generation);
	ipcbus_write_key(&writer, "listening");
	ipcbus_write_bool(&writer, tcp_listener != NULL);
	ipcbus_write_key(&writer, "interface");
	ipcbus_write_string(&writer, tcp_interface);
	ipcbus_write_key(&writer, "port");
	ipcbus_write_int(&writer, tcp_port);
	ipcbus_write_key(&writer, "error");
	ipcbus_write_int(&writer, tcp_error);
	ipcbus_write_map_end(&writer);
	if (tcp_status && !ipcbus_writer_finish(&writer, &data, &length))
		(void)ipcbus_kproperty_set(tcp_status, data, length);
	ipcbus_writer_fini(&writer);
}

static void adb_tcp_stop_locked(void)
{
	file *stream;
	__atomic_store_n(&tcp_stopping, true, __ATOMIC_RELEASE);
	spinlock_lock(&tcp_lock);
	stream = file_ref(tcp_stream);
	spinlock_unlock(&tcp_lock);
	if (stream) {
		(void)socket_shutdown(socket_from_file(stream), SHUT_RDWR);
		file_unref(stream);
	}
	if (tcp_listener)
		(void)socket_shutdown(socket_from_file(tcp_listener), SHUT_RDWR);
	if (tcp_worker)
		(void)task_join(tcp_worker, NULL);
	__atomic_store_n(&tcp_accept_error, 0, __ATOMIC_RELEASE);
	tcp_worker = NULL;
	file_unref(tcp_listener);
	tcp_listener = NULL;
	tcp_ifindex = 0;
}

static int adb_tcp_start_locked(void)
{
	net_device *dev;
	socket *sock;
	struct sockaddr_in address = { .sin_family = AF_INET, .sin_port = htons(tcp_port) };
	socket_address bind_address = { .length = sizeof(address) };
	int r, reuse = 1;
	if (tcp_listener)
		return 0;
	dev = netdev_get_by_name(tcp_interface);
	if (!dev)
		return ENODEV;
	tcp_ifindex = dev->ifindex;
	netdev_put(dev);
	r = socket_create_file(AF_INET, SOCK_STREAM, IPPROTO_TCP, &tcp_listener);
	if (r)
		return r;
	sock = socket_from_file(tcp_listener);
	socket_buffer option = { .address = (uintptr_t)&reuse, .length = sizeof(reuse) };
	r = socket_setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &option);
	option = (socket_buffer) { .address = (uintptr_t)&tcp_ifindex, .length = sizeof(tcp_ifindex) };
	if (!r)
		r = socket_setsockopt(sock, SOL_SOCKET, SO_BINDTOIFINDEX, &option);
	memcpy(bind_address.data, &address, sizeof(address));
	if (!r)
		r = socket_bind(sock, &bind_address);
	if (!r)
		r = socket_listen(sock, 1);
	if (!r) {
		__atomic_store_n(&tcp_stopping, false, __ATOMIC_RELEASE);
		tcp_worker = task_create_kernel_ex("adb-tcp", adb_tcp_server, tcp_listener,
						 TASK_PRIORITY_DEFAULT, false);
		if (!tcp_worker)
			r = ENOMEM;
		else if ((r = task_start(tcp_worker))) {
			task_free(tcp_worker);
			tcp_worker = NULL;
		}
	}
	if (r)
		adb_tcp_stop_locked();
	return r;
}

static void adb_tcp_update(work_struct *work)
{
	typeof(tcp_request) request;
	int accept_error;
	(void)work;
	(void)mutex_lock_uninterruptible(&tcp_control);
	spinlock_lock(&tcp_lock);
	request = tcp_request;
	spinlock_unlock(&tcp_lock);
	accept_error = __atomic_exchange_n(&tcp_accept_error, 0, __ATOMIC_ACQ_REL);
	if (request.generation != tcp_generation) {
		adb_tcp_stop_locked();
		tcp_wanted = request.enabled;
		tcp_port = request.port;
		strcpy(tcp_interface, request.interface);
		tcp_generation = request.generation;
		tcp_error = 0;
		accept_error = 0;
	}
	if (tcp_wanted) {
		if (accept_error) {
			adb_tcp_stop_locked();
			tcp_error = accept_error;
		} else {
			net_device *dev = netdev_get_by_name(tcp_interface);
			if (!dev || (tcp_listener && dev->ifindex != tcp_ifindex))
				adb_tcp_stop_locked();
			if (dev)
				netdev_put(dev);
			tcp_error = adb_tcp_start_locked();
		}
	}
	adb_tcp_publish();
	if (tcp_wanted && tcp_error)
		queue_delayed_work(tcp_control_queue, &tcp_update, 1000);
	mutex_unlock(&tcp_control);
}

static void adb_tcp_link_changed(net_device *dev)
{
	(void)dev;
	mod_delayed_work(tcp_control_queue, &tcp_update, 0);
}

static netdev_unregister_notifier tcp_notifier = {
	.notify = adb_tcp_link_changed,
	.changed = adb_tcp_link_changed,
	.added = adb_tcp_link_changed,
};

static int adb_tcp_configure(ipcbus_kcall *call, void *priv)
{
	ipcbus_view value = ipcbus_kcall_request(call);
	const char *interface;
	int64_t port;
	int r = 0;
	bool start = priv != NULL;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	if (start) {
		interface = ipcbus_view_string(ipcbus_view_get(value, "interface"), NULL);
		if (!interface)
			interface = "ncm0";
		if (!*interface || strlen(interface) >= sizeof(tcp_interface))
			return -EINVAL;
		port = 5555;
		ipcbus_view field = ipcbus_view_get(value, "port");
		if (field.at && (!ipcbus_view_int(field, &port) || port < 1 || port > 65535))
			return -EINVAL;
	}
	spinlock_lock(&tcp_lock);
	tcp_request.enabled = start;
	if (start) {
		strcpy(tcp_request.interface, interface);
		tcp_request.port = port;
	}
	uint64_t generation = ++tcp_request.generation;
	spinlock_unlock(&tcp_lock);
	mod_delayed_work(tcp_control_queue, &tcp_update, 0);
	uint64_t bytes[8];
	ipcbus_writer writer;
	const void *data;
	size_t length;
	ipcbus_writer_init(&writer, bytes, sizeof(bytes));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "generation");
	ipcbus_write_int(&writer, generation);
	ipcbus_write_map_end(&writer);
	r = ipcbus_writer_finish(&writer, &data, &length);
	if (!r)
		r = ipcbus_kcall_reply(call, data, length);
	ipcbus_writer_fini(&writer);
	return -r;
}

static void adb_tcp_init(void)
{
	ipcbus_kmethod *method;
	uint64_t null = IPCBUS_TYPE_NULL;
	if (kernel_charger_mode())
		return;
	tcp_control_queue = alloc_workqueue("adb-tcp-control", WQ_ORDERED, 1);
	if (!tcp_control_queue)
		return;
	int r = ipcbus_kproperty_create("/kernel/adb", "Tcp", IPCBUS_PROP_READONLY,
				      &null, sizeof(null), NULL, NULL, &tcp_status);
	if (r)
		return;
	(void)ipcbus_kmethod_create_group("/kernel/adb", "TcpStart", 0, 0, 0700, adb_tcp_configure,
					  (void *)1, &method);
	(void)ipcbus_kmethod_create_group("/kernel/adb", "TcpStop", 0, 0, 0700, adb_tcp_configure,
					  NULL, &method);
#ifndef CONFIG_AUXINSTALL_ENFORCING
	char text[16];

	if (cmdline_get_value(text, sizeof(text), "adb_tcp_port")) {
		char *end;
		unsigned long port = strtoul(text, &end, 10);
		if (*text && !*end && port && port <= 65535) {
			tcp_request.port = port;
			tcp_request.enabled = true;
			tcp_request.generation++;
			if (cmdline_get_value(text, sizeof(text), "adb_tcp_interface"))
				strcpy(tcp_request.interface, text);
		}
	}
	if (cmdline_get_value(text, sizeof(text), "adb_tcp_test_accept_failures")) {
		char *end;
		unsigned long count = strtoul(text, &end, 10);

		if (*text && !*end && count <= 16)
			tcp_test_accept_failures = count;
	}
#endif
	(void)netdev_register_unregister_notifier(&tcp_notifier);
	mod_delayed_work(tcp_control_queue, &tcp_update, 0);
}
REGISTER_TASK_INIT(adb_tcp_init);
