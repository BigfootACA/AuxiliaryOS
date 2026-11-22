// SPDX-License-Identifier: LGPL-3.0-or-later
#include "vmmgrd.h"
#include <errno.h>
#include <limits.h>
#include <string.h>

int vmmgr_init(struct vmmgr *mgr, uint64_t epoch,
	       const struct vmmgr_hooks *hooks)
{
	if (!epoch || epoch > INT64_MAX)
		return EINVAL;
	memset(mgr, 0, sizeof(*mgr));
	mgr->epoch = epoch;
	mgr->allowed_count = 1;
	for (unsigned int i = 0; i < VMMGR_MAX_CLIENTS; i++)
		mgr->collection_revision[i] = 1;
	if (hooks)
		mgr->hooks = *hooks;
	return pthread_mutex_init(&mgr->lock, NULL);
}

static bool allowed_locked(const struct vmmgr *mgr, uid_t uid)
{
	for (unsigned int i = 0; i < mgr->allowed_count; i++)
		if (mgr->allowed[i] == uid)
			return true;
	return false;
}

bool vmmgr_allowed(struct vmmgr *mgr, uid_t uid)
{
	bool allowed;

	pthread_mutex_lock(&mgr->lock);
	allowed = allowed_locked(mgr, uid);
	pthread_mutex_unlock(&mgr->lock);
	return allowed;
}

static void totals_locked(struct vmmgr *mgr, const uid_t *uid,
			  struct vmmgr_totals *totals)
{
	memset(totals, 0, sizeof(*totals));
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++) {
		struct vmmgr_vm *vm = &mgr->vms[i];

		if (vm->state == VMMGR_EMPTY ||
		    (uid && vm->creator.uid != *uid))
			continue;
		totals->vms++;
		totals->cpus += vm->config.cpus;
		totals->memory += vm->config.memory;
	}
}

void vmmgr_totals(struct vmmgr *mgr, const uid_t *uid,
		  struct vmmgr_totals *totals)
{
	pthread_mutex_lock(&mgr->lock);
	totals_locked(mgr, uid, totals);
	pthread_mutex_unlock(&mgr->lock);
}

static int validate(const struct vmmgr_request *r)
{
	size_t len = strnlen(r->name, sizeof(r->name));

	if (!len || len == sizeof(r->name))
		return EINVAL;
	for (size_t i = 0; i < len; i++)
		if ((unsigned char)r->name[i] < 32 || r->name[i] == '/' ||
		    r->name[i] == 127)
			return EINVAL;
	if (!r->cpus || r->cpus > 2 || !r->pids || r->pids > 32 ||
	    r->quota_us < 1000 || r->quota_us > 100000)
		return ERANGE;
	if (r->ram < 2 * VMMGR_MIB || r->ram > 128 * VMMGR_MIB ||
	    r->ram % (2 * VMMGR_MIB) || r->memory > VMMGR_VM_MEMORY ||
	    r->memory % 4096 || r->memory < r->ram * 2 + 64 * VMMGR_MIB)
		return ERANGE;
	return 0;
}

static struct vmmgr_vm *find_locked(struct vmmgr *mgr, uint64_t instance)
{
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++)
		if (mgr->vms[i].state != VMMGR_EMPTY &&
		    mgr->vms[i].instance == instance)
			return &mgr->vms[i];
	return NULL;
}

static void collection_changed(struct vmmgr *mgr, uid_t uid)
{
	for (unsigned int i = 0; i < mgr->allowed_count; i++)
		if (mgr->allowed[i] == uid)
			mgr->collection_revision[i]++;
}

void vmmgr_list(struct vmmgr *mgr, uid_t uid, uint64_t *instances,
		 unsigned int *count, uint64_t *revision)
{
	*count = 0;
	*revision = 1;
	pthread_mutex_lock(&mgr->lock);
	for (unsigned int i = 0; i < mgr->allowed_count; i++)
		if (mgr->allowed[i] == uid)
			*revision = mgr->collection_revision[i];
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++) {
		struct vmmgr_vm *vm = &mgr->vms[i];
		unsigned int at = *count;

		if (!vm->announced || vm->creator.uid != uid)
			continue;
		while (at && instances[at - 1] > vm->instance) {
			instances[at] = instances[at - 1];
			at--;
		}
		instances[at] = vm->instance;
		(*count)++;
	}
	pthread_mutex_unlock(&mgr->lock);
}

static int authorize_locked(struct vmmgr *mgr, uid_t uid, uint64_t epoch,
			    uint64_t instance, struct vmmgr_vm **vm)
{
	*vm = find_locked(mgr, instance);
	if (!*vm)
		return ENOENT;
	if ((*vm)->creator.uid != uid)
		return EACCES;
	if (epoch != mgr->epoch)
		return ESTALE;
	return 0;
}

int vmmgr_get(struct vmmgr *mgr, uid_t uid, uint64_t epoch,
	      uint64_t instance, struct vmmgr_vm *copy)
{
	struct vmmgr_vm *vm;
	int error;

	pthread_mutex_lock(&mgr->lock);
	error = authorize_locked(mgr, uid, epoch, instance, &vm);
	if (!error && copy)
		*copy = *vm;
	pthread_mutex_unlock(&mgr->lock);
	return error;
}

/* The caller holds busy until resource ownership is either drained or retained. */
static int teardown(struct vmmgr *mgr, struct vmmgr_vm *vm)
{
	int error = 0;

	if (vm->prepared)
		error = mgr->hooks.release(mgr->hooks.data, vm);
	if (error) {
		pthread_mutex_lock(&mgr->lock);
		vm->state = VMMGR_QUARANTINED;
		vm->revision++;
		if (!vm->announced) {
			vm->announced = true;
			collection_changed(mgr, vm->creator.uid);
		}
		pthread_mutex_unlock(&mgr->lock);
		if (vm->publishing && mgr->hooks.update)
			mgr->hooks.update(mgr->hooks.objects, vm);
		pthread_mutex_lock(&mgr->lock);
		vm->busy = false;
		pthread_mutex_unlock(&mgr->lock);
		return error;
	}
	if (vm->publishing)
		mgr->hooks.unpublish(mgr->hooks.objects, vm);
	pthread_mutex_lock(&mgr->lock);
	if (vm->announced)
		collection_changed(mgr, vm->creator.uid);
	memset(vm, 0, sizeof(*vm));
	pthread_mutex_unlock(&mgr->lock);
	return 0;
}

static int create_continue(struct vmmgr *mgr, struct vmmgr_vm *vm,
			   uint64_t *instance)
{
	int error = mgr->hooks.peer_live(mgr->hooks.data, &vm->creator);

	if (error)
		goto owner_result;
	if (!vm->prepared) {
		pthread_mutex_lock(&mgr->lock);
		vm->prepared = true;
		pthread_mutex_unlock(&mgr->lock);
		error = mgr->hooks.prepare(mgr->hooks.data, vm);
		if (error)
			goto rollback;
	}
	if (!vm->publishing) {
		pthread_mutex_lock(&mgr->lock);
		vm->publishing = true;
		pthread_mutex_unlock(&mgr->lock);
		error = mgr->hooks.publish(mgr->hooks.objects, vm);
		if (error)
			goto rollback;
	}
	error = mgr->hooks.peer_live(mgr->hooks.data, &vm->creator);
	if (error)
		goto owner_result;
	pthread_mutex_lock(&mgr->lock);
	if (vm->retired) {
		pthread_mutex_unlock(&mgr->lock);
		error = ESRCH;
		goto rollback;
	}
	vm->state = VMMGR_STOPPED;
	vm->revision++;
	pthread_mutex_unlock(&mgr->lock);
	if (mgr->hooks.update) {
		error = mgr->hooks.update(mgr->hooks.objects, vm);
		if (error)
			goto rollback;
	}
	pthread_mutex_lock(&mgr->lock);
	if (vm->retired) {
		pthread_mutex_unlock(&mgr->lock);
		error = ESRCH;
		goto rollback;
	}
	vm->busy = false;
	vm->announced = true;
	collection_changed(mgr, vm->creator.uid);
	*instance = vm->instance;
	pthread_mutex_unlock(&mgr->lock);
	return 0;

owner_result:
	if (error == EAGAIN || error == EINPROGRESS) {
		pthread_mutex_lock(&mgr->lock);
		if (!vm->retired) {
			vm->busy = false;
			*instance = vm->instance;
			pthread_mutex_unlock(&mgr->lock);
			return EAGAIN;
		}
		pthread_mutex_unlock(&mgr->lock);
		error = ESRCH;
	}
rollback:
	{
		int cleanup = teardown(mgr, vm);

		if (cleanup)
			return cleanup;
		return error == EMFILE || error == ENFILE ? EAGAIN : error;
	}
}

int vmmgr_create(struct vmmgr *mgr, const struct vmmgr_caller *caller,
		 const struct vmmgr_request *request, uint64_t *instance)
{
	struct vmmgr_totals user, pool;
	struct vmmgr_vm *vm = NULL;
	int error;

	*instance = 0;
	pthread_mutex_lock(&mgr->lock);
	error = EACCES;
	if (!allowed_locked(mgr, caller->uid))
		goto unlock;
	error = ENOTSUP;
	if (!mgr->hooks.contained || !mgr->hooks.peer_live ||
	    !mgr->hooks.prepare || !mgr->hooks.release ||
	    !mgr->hooks.publish || !mgr->hooks.unpublish)
		goto unlock;
	error = EACCES;
	if (!caller->initial_userns || !caller->process || !caller->connection)
		goto unlock;
	error = validate(request);
	if (error)
		goto unlock;
	totals_locked(mgr, &caller->uid, &user);
	totals_locked(mgr, NULL, &pool);
	error = ENOSPC;
	if (user.vms >= 2 || user.cpus + request->cpus > 4 ||
	    user.memory + request->memory > VMMGR_UID_MEMORY ||
	    pool.vms >= VMMGR_MAX_VMS || pool.cpus + request->cpus > 8 ||
	    pool.memory + request->memory > VMMGR_POOL_MEMORY ||
	    mgr->next_instance == INT64_MAX)
		goto unlock;
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++) {
		if (mgr->vms[i].state != VMMGR_EMPTY)
			continue;
		vm = &mgr->vms[i];
		memset(vm, 0, sizeof(*vm));
		vm->instance = ++mgr->next_instance;
		vm->revision = 1;
		vm->creator = *caller;
		memcpy(&vm->config, request, sizeof(*request));
		vm->state = VMMGR_CREATING;
		vm->busy = true;
		break;
	}
	pthread_mutex_unlock(&mgr->lock);
	return create_continue(mgr, vm, instance);
unlock:
	pthread_mutex_unlock(&mgr->lock);
	return error;
}

int vmmgr_recheck(struct vmmgr *mgr, uid_t uid, uint64_t epoch, uint64_t instance)
{
	struct vmmgr_vm *vm;
	struct vmmgr_caller creator;
	int error;

	pthread_mutex_lock(&mgr->lock);
	error = authorize_locked(mgr, uid, epoch, instance, &vm);
	if (!error && vm->busy)
		error = EBUSY;
	if (!error && vm->retired)
		error = ESRCH;
	if (!error) {
		vm->busy = true;
		creator = vm->creator;
	}
	pthread_mutex_unlock(&mgr->lock);
	if (error)
		return error;
	if (vm->state == VMMGR_CREATING)
		return create_continue(mgr, vm, &instance);
	error = mgr->hooks.peer_live(mgr->hooks.data, &creator);
	pthread_mutex_lock(&mgr->lock);
	vm->busy = false;
	bool retired = vm->retired;
	pthread_mutex_unlock(&mgr->lock);
	if (retired) {
		vmmgr_revoke(mgr, creator.process, 0);
		return ESRCH;
	}
	return error;
}

int vmmgr_destroy(struct vmmgr *mgr, uid_t uid, uint64_t epoch,
		  uint64_t instance)
{
	struct vmmgr_vm *vm;
	int error;

	pthread_mutex_lock(&mgr->lock);
	error = authorize_locked(mgr, uid, epoch, instance, &vm);
	if (!error && vm->busy)
		error = EBUSY;
	if (!error) {
		vm->busy = true;
		vm->state = VMMGR_DESTROYING;
	}
	pthread_mutex_unlock(&mgr->lock);
	return error ? error : teardown(mgr, vm);
}

int vmmgr_revoke(struct vmmgr *mgr, uint64_t process, uint64_t connection)
{
	int error = 0;

	if (!process && !connection)
		return EINVAL;
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++) {
		struct vmmgr_vm *vm = &mgr->vms[i];
		bool cleanup = false;

		pthread_mutex_lock(&mgr->lock);
		if (vm->state != VMMGR_EMPTY &&
		    ((process && vm->creator.process == process) ||
		     (connection && vm->creator.connection == connection))) {
			vm->retired = true;
			if (!vm->busy) {
				vm->busy = true;
				vm->state = VMMGR_DESTROYING;
				cleanup = true;
			}
		}
		pthread_mutex_unlock(&mgr->lock);
		if (cleanup) {
			int result = teardown(mgr, vm);

			if (result)
				error = result;
		}
	}
	return error;
}

int vmmgr_fini(struct vmmgr *mgr)
{
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++)
		if (mgr->vms[i].state != VMMGR_EMPTY)
			return EBUSY;
	return pthread_mutex_destroy(&mgr->lock);
}

const char *vmmgr_state_name(enum vmmgr_state state)
{
	switch (state) {
	case VMMGR_EMPTY: return "destroyed";
	case VMMGR_CREATING: return "creating";
	case VMMGR_STOPPED: return "stopped";
	case VMMGR_RUNNING:
		return "running";
	case VMMGR_FAILED:
		return "failed";
	case VMMGR_DESTROYING: return "destroying";
	case VMMGR_QUARANTINED: return "quarantined";
	}
	return "failed";
}
