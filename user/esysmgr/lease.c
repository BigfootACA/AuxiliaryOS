#include "esysmgr.h"
#include <errno.h>
#include <ipcbus.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct service_leases service_leases;
typedef struct lease {
	list node;
	uint64_t owner, id;
	uid_t uid;
	char *path;
	ipcbus_call *call;
} lease;

struct service_leases {
	list node;
	char *unit;
	uint64_t idle;
	bool lease_started;
	mgr_timer timer;
	list_queue leases;
};

static list_queue services = list_queue_initiator;
static uint64_t next_id;

static int32_t lease_error(ipcbus_call *call, int error)
{
	(void)ipcbus_reply_error(call, -error, "org.auxiliaryos.esysmgr.Error.Failed",
				 strerror(error));
	return -error;
}

static unit *find_service(const char *path)
{
	unit *found = NULL;
	if (!path || strncmp(path, "/apps/", 6) || !path[6] || strchr(path + 6, '/'))
		return NULL;
	for (list *node = units.head; node; node = list_next(node)) {
		unit *target = container_of(node, unit, node);
		char **paths = service_bus_owned(target);
		for (size_t index = 0; paths && paths[index]; index++)
			if (!strcmp(path, paths[index])) {
				if (found && found != target)
					return NULL;
				found = target;
			}
	}
	return found;
}

static service_leases *find_state(const char *name)
{
	for (list *node = services.head; node; node = list_next(node)) {
		service_leases *state = container_of(node, service_leases, node);
		if (!strcmp(state->unit, name))
			return state;
	}
	return NULL;
}

static bool active_requirers(unit *target)
{
	size_t count = unit_deps(target, DEP_REQUIRES, true, NULL, 0);
	for (size_t i = 0; i < count; i++)
		if (!unit_inactive(unit_dep_at(target, DEP_REQUIRES, true, i)) ||
			unit_dep_at(target, DEP_REQUIRES, true, i)->restarting)
			return true;
	return false;
}

static void required_unit_changed(unit *changed)
{
	size_t count = unit_deps(changed, DEP_REQUIRES, false, NULL, 0);
	for (size_t i = 0; i < count; i++) {
		unit *required = unit_dep_at(changed, DEP_REQUIRES, false, i);
		service_leases *state = find_state(required->name);
		if (!state || state->leases.head || !state->lease_started)
			continue;
		timer_cancel(&state->timer);
		if (!active_requirers(required))
			timer_arm_in(&state->timer, state->idle);
	}
}

static void idle_fire(mgr_timer *timer)
{
	service_leases *state = timer->ctx;
	unit *target = unit_find(state->unit);
	if (state->leases.head)
		return;
	if (state->lease_started && target && service_lease_idle(target, NULL)) {
		if (active_requirers(target))
			return;
		if (!unit_inactive(target) || target->restarting) {
			(void)unit_stop_for_lease(target);
			return;
		}
	} else if (target && (!unit_inactive(target) || target->restarting))
		return;
	list_queue_remove(&services, &state->node);
	free(state->unit);
	free(state);
}

static void idle_schedule(service_leases *state)
{
	if (!state->leases.head && !state->timer.armed)
		timer_arm_in(&state->timer, state->idle);
}

static service_leases *state_for(unit *target, uint64_t idle)
{
	service_leases *state = find_state(target->name);
	if (state) {
		state->idle = idle;
		return state;
	}
	state = calloc(1, sizeof(*state));
	if (!state)
		return NULL;
	state->unit = strdup(target->name);
	if (!state->unit) {
		free(state);
		return NULL;
	}
	state->idle = idle;
	state->timer.fn = idle_fire;
	state->timer.ctx = state;
	list_queue_push(&services, &state->node);
	return state;
}

static void remove_lease(service_leases *state, lease *entry, int error)
{
	uint64_t owner = entry->owner;
	list_queue_remove(&state->leases, &entry->node);
	if (entry->call)
		(void)ipcbus_reply(entry->call, -error, NULL);
	free(entry->path);
	free(entry);
	bus_client_unlink(owner);
	idle_schedule(state);
}

static void settle(service_leases *state, unit *target)
{
	list *next;
	for (list *node = state->leases.head; node; node = next) {
		lease *entry = container_of(node, lease, node);
		ipcbus_writer writer;
		int result;
		next = list_next(node);
		if (!entry->call)
			continue;
		if (target->status == STAT_STOPPED && !target->restart_after_stop &&
		    !target->restarting) {
			remove_lease(state, entry, EIO);
			continue;
		}
		if (!unit_active(target))
			continue;
		ipcbus_writer_init(&writer, NULL, 0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer, "lease");
		ipcbus_write_int(&writer, (int64_t)entry->id);
		ipcbus_write_map_end(&writer);
		if (writer.error) {
			ipcbus_writer_fini(&writer);
			remove_lease(state, entry, ENOMEM);
			continue;
		}
		result = ipcbus_reply_writer(entry->call, 0, &writer);
		entry->call = NULL;
		ipcbus_writer_fini(&writer);
		if (result < 0)
			remove_lease(state, entry, ECANCELED);
	}
}

int32_t lease_acquire(int bus, ipcbus_call *call, const ipcbus_message *msg, void *userdata)
{
	const char *path = ipcbus_view_string(ipcbus_view_get(msg->value, "path"), NULL);
	service_leases *state;
	unit *target;
	lease *entry;
	uint64_t idle, id;
	int error;
	(void)bus;
	(void)userdata;
	if ((msg->flags & IPCBUS_MSGF_NOREPLY) || ipcbus_view_count(msg->value) != 1 || !path)
		return lease_error(call, EINVAL);
	if (!msg->bus || !bus_client_watched(msg->bus))
		return lease_error(call, EACCES);
	bus_client_hold(msg->bus);
	target = find_service(path);
	if (!target) {
		bus_client_unlink(msg->bus);
		return lease_error(call, ENOENT);
	}
	if (!target->loaded || !service_lease_idle(target, &idle)) {
		bus_client_unlink(msg->bus);
		return lease_error(call, ENOTSUP);
	}
	if (!service_lease_authorized(target, msg)) {
		bus_client_unlink(msg->bus);
		return lease_error(call, EACCES);
	}
	if (next_id >= INT64_MAX)
	{
		bus_client_unlink(msg->bus);
		return lease_error(call, EOVERFLOW);
	}
	state = state_for(target, idle);
	if (!state) {
		bus_client_unlink(msg->bus);
		return lease_error(call, ENOMEM);
	}
	{
		size_t total = 0, owned = 0, unprivileged = 0;
		for (list *node = state->leases.head; node; node = list_next(node)) {
			lease *existing = container_of(node, lease, node);
			total++;
			if (existing->uid == msg->uid)
				owned++;
			if (existing->uid)
				unprivileged++;
		}
		if (service_lease_quota_reached(total, owned, unprivileged, msg->uid)) {
			idle_schedule(state);
			bus_client_unlink(msg->bus);
			return lease_error(call, ENOSPC);
		}
	}
	entry = calloc(1, sizeof(*entry));
	if (!entry) {
		idle_schedule(state);
		bus_client_unlink(msg->bus);
		return lease_error(call, ENOMEM);
	}
	entry->path = strdup(path);
	if (!entry->path) {
		free(entry);
		idle_schedule(state);
		bus_client_unlink(msg->bus);
		return lease_error(call, ENOMEM);
	}
	entry->call = ipcbus_defer(call);
	if (!entry->call) {
		free(entry->path);
		free(entry);
		idle_schedule(state);
		bus_client_unlink(msg->bus);
		return lease_error(call, ENOMEM);
	}
	id = entry->id = ++next_id;
	entry->owner = msg->bus;
	entry->uid = msg->uid;
	timer_cancel(&state->timer);
	list_queue_push(&state->leases, &entry->node);
	error = unit_start_for_lease(target);
	if (error) {
		for (list *node = state->leases.head; node; node = list_next(node)) {
			entry = container_of(node, lease, node);
			if (entry->id == id) {
				remove_lease(state, entry, error);
				break;
			}
		}
	} else
		settle(state, target);
	return 0;
}

int32_t lease_release(int bus, ipcbus_call *call, const ipcbus_message *msg, void *userdata)
{
	const char *path = ipcbus_view_string(ipcbus_view_get(msg->value, "path"), NULL);
	int64_t id;
	(void)bus;
	(void)userdata;
	if (ipcbus_view_count(msg->value) != 2 || !path ||
	    !ipcbus_view_int(ipcbus_view_get(msg->value, "lease"), &id) || id <= 0)
		return lease_error(call, EINVAL);
	for (list *node = services.head; node; node = list_next(node)) {
		service_leases *state = container_of(node, service_leases, node);
		for (list *item = state->leases.head; item; item = list_next(item)) {
			lease *entry = container_of(item, lease, node);
			if (entry->id == (uint64_t)id && entry->owner == msg->bus && !entry->call &&
			    !strcmp(entry->path, path)) {
				remove_lease(state, entry, 0);
				bus_client_unlink(msg->bus);
				return 0;
			}
		}
	}
	return lease_error(call, ENOENT);
}

int32_t lease_release_all(int bus, ipcbus_call *call, const ipcbus_message *msg,
			  void *userdata)
{
	(void)bus;
	(void)userdata;
	if (!msg->bus || (msg->flags & IPCBUS_MSGF_NOREPLY) ||
	    ipcbus_view_type(msg->value) != IPCBUS_TYPE_MAP ||
	    ipcbus_view_count(msg->value))
		return lease_error(call, EINVAL);
	for (list *node = services.head; node; node = list_next(node)) {
		service_leases *state = container_of(node, service_leases, node);
		list *item, *next;
		for (item = state->leases.head; item; item = next) {
			lease *entry = container_of(item, lease, node);
			next = list_next(item);
			if (entry->owner == msg->bus)
				remove_lease(state, entry, ECANCELED);
		}
	}
	bus_client_unlink(msg->bus);
	return 0;
}

void lease_cancel(int bus, int handle, const ipcbus_message *msg, void *userdata)
{
	(void)bus;
	(void)handle;
	(void)userdata;
	for (list *node = services.head; node; node = list_next(node)) {
		service_leases *state = container_of(node, service_leases, node);
		for (list *item = state->leases.head; item; item = list_next(item)) {
			lease *entry = container_of(item, lease, node);
			if (entry->call && ipcbus_call_id(entry->call) == msg->call_id) {
				remove_lease(state, entry, ECANCELED);
				return;
			}
		}
	}
}

bool lease_owner_has(uint64_t owner)
{
	for (list *node = services.head; node; node = list_next(node)) {
		service_leases *state = container_of(node, service_leases, node);
		for (list *item = state->leases.head; item; item = list_next(item))
			if (container_of(item, lease, node)->owner == owner)
				return true;
	}
	return false;
}

void lease_client_died(uint64_t owner)
{
	for (list *node = services.head; node; node = list_next(node)) {
		service_leases *state = container_of(node, service_leases, node);
		list *next;
		for (list *item = state->leases.head; item; item = next) {
			lease *entry = container_of(item, lease, node);
			next = list_next(item);
			if (entry->owner == owner)
				remove_lease(state, entry, ECANCELED);
		}
	}
}

void lease_external_start(unit *target)
{
	uint64_t idle;
	service_leases *state;
	if (!service_lease_idle(target, &idle))
		return;
	state = state_for(target, idle);
	if (state) {
		state->lease_started = false;
		timer_cancel(&state->timer);
	}
}

void lease_start(unit *target, unit_start_origin origin)
{
	service_leases *state;
	uint64_t idle;
	if (origin != UNIT_START_LEASE || !service_lease_idle(target, &idle))
		return;
	state = state_for(target, idle);
	if (!state)
		return;
	if (!target->wanted)
		state->lease_started = true;
	idle_schedule(state);
}

bool lease_unit_tracked(unit *target)
{
	return target && find_state(target->name);
}

void lease_unit_changed(unit *target)
{
	service_leases *state = find_state(target->name);
	required_unit_changed(target);
	if (!state)
		return;
	settle(state, target);
	if (!state->leases.head && target->status == STAT_STOPPED &&
	    !target->restarting) {
		timer_cancel(&state->timer);
		timer_arm_in(&state->timer, 0);
	}
}

void lease_recheck_all(void)
{
	for (list *node = services.head; node; node = list_next(node)) {
		service_leases *state = container_of(node, service_leases, node);
		unit *target = unit_find(state->unit);
		if (!target || state->leases.head || !state->lease_started)
			continue;
		timer_cancel(&state->timer);
		if (!active_requirers(target))
			timer_arm_in(&state->timer, state->idle);
	}
}
