// SPDX-License-Identifier: LGPL-3.0-or-later
#include "bus.h"
#include "runtime.h"
#include <errno.h>
#include <stdlib.h>

int vmmgr_transition(struct vmmgr_server *server, uid_t uid, uint64_t epoch,
		     uint64_t instance, bool start, uint64_t revision,
		     unsigned int timeout)
{
	struct vmmgr *mgr = &server->manager;
	struct vmmgr_vm *snapshot = malloc(sizeof(*snapshot)), *vm = NULL;

	if (!snapshot)
		return ENOMEM;
	int error = vmmgr_get(mgr, uid, epoch, instance, snapshot);

	free(snapshot);

	if (error)
		return error;
	pthread_mutex_lock(&mgr->lock);
	for (unsigned int i = 0; i < VMMGR_MAX_VMS; i++)
		if (mgr->vms[i].instance == instance &&
		    mgr->vms[i].state != VMMGR_EMPTY)
			vm = &mgr->vms[i];
	if (!vm)
		error = ENOENT;
	else if (vm->busy)
		error = EBUSY;
	else if (vm->retired)
		error = ESRCH;
	else if (start && revision != vm->revision)
		error = ESTALE;
	else if (start && vm->state == VMMGR_RUNNING)
		error = EALREADY;
	else if (start && vm->state != VMMGR_STOPPED)
		error = EBUSY;
	if (!error)
		vm->busy = true;
	pthread_mutex_unlock(&mgr->lock);
	if (error)
		return error;
	error = mgr->hooks.peer_live(mgr->hooks.data, &vm->creator);
	if (error == EAGAIN) {
		pthread_mutex_lock(&mgr->lock);
		vm->busy = false;
		bool retired = vm->retired;
		pthread_mutex_unlock(&mgr->lock);
		if (retired)
			vmmgr_revoke(mgr, vm->creator.process, 0);
		return error;
	}
	if (!error)
		error = vmmgr_worker_call(server, instance,
					  start ? "Start" : "Stop", timeout,
					  NULL);
	pthread_mutex_lock(&mgr->lock);
	vm->state = error ? VMMGR_FAILED :
		    start ? VMMGR_RUNNING :
			    VMMGR_STOPPED;
	vm->revision++;
	pthread_mutex_unlock(&mgr->lock);
	if (mgr->hooks.update)
		mgr->hooks.update(mgr->hooks.objects, vm);
	pthread_mutex_lock(&mgr->lock);
	vm->busy = false;
	bool retired = vm->retired;
	pthread_mutex_unlock(&mgr->lock);
	if (retired)
		vmmgr_revoke(mgr, vm->creator.process, 0);
	return error;
}
