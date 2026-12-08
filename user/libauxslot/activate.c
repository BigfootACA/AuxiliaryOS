// SPDX-License-Identifier: LGPL-3.0-or-later
#include <auxinstall/meta.h>
#include <auxinstall/slot-backend.h>
#include <errno.h>
#include <fcntl.h>
#include <ipcbus.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

static const char *const activation_partitions[] = {
	"boot", "init_boot", "vendor_boot", "dtbo", "vbmeta",
};

struct activation_context {
	struct aux_slot_backend *backend;
	int fd;
	int bus;
	int meta;
	int journal;
	bool journal_locked;
	bool open;
};

struct activation_state {
	struct activation_context context;
	struct aux_slot_activation_record activation;
	struct aux_slot_journal_record journal;
	struct aux_slot_transaction transaction;
};

static int target_slot(const struct aux_slot_activate_req *req,
		       unsigned int *slot)
{
	if (!req || !slot)
		return -EINVAL;
	if (req->target_slot != 'a' && req->target_slot != 'b')
		return -EINVAL;
	*slot = (unsigned int)(req->target_slot - 'a');
	return 0;
}

static int validate_partitions(const struct aux_slot_activate_req *req)
{
	if (!req->partitions || req->partition_count !=
		sizeof(activation_partitions) / sizeof(*activation_partitions))
		return -EINVAL;
	for (size_t index = 0; index < req->partition_count; index++) {
		const struct aux_slot_activate_partition *partition =
			&req->partitions[index];
		const char *name = activation_partitions[index];
		size_t length = strlen(name);

		if (!partition->name || partition->name_length != length ||
		    memcmp(partition->name, name, length) ||
			!partition->image_bytes || !partition->partition_bytes ||
			partition->image_bytes > partition->partition_bytes)
			return -EINVAL;
	}
	return 0;
}

static int activation_record_make(struct aux_slot_activation_record *record,
				  const struct aux_slot_activate_req *req,
				  unsigned int target,
	uint64_t generation, unsigned int state)
{
	if (!record || !req || target >= AUX_SLOT_COUNT)
		return -EINVAL;
	*record = (struct aux_slot_activation_record){
		.generation = generation,
		.target_slot = (uint8_t)target,
		.state = (uint8_t)state,
	};
	memcpy(record->install_id, req->install_id,
	       sizeof(record->install_id));
	memcpy(record->manifest_sha256, req->manifest_sha256,
	       sizeof(record->manifest_sha256));
	aux_slot_activation_seal(record);
	return 0;
}

static bool activation_matches(const struct aux_slot_activation_record *record,
			       const struct aux_slot_activate_req *req,
			       unsigned int target)
{
	return record && req && record->target_slot == target &&
		!memcmp(record->install_id, req->install_id,
			sizeof(record->install_id)) &&
		!memcmp(record->manifest_sha256, req->manifest_sha256,
			sizeof(record->manifest_sha256));
}

static bool activation_id_matches(const struct aux_slot_activation_record *record,
				  const struct aux_slot_activate_req *req)
{
	return record && req && !memcmp(record->install_id, req->install_id,
		sizeof(record->install_id));
}

static bool activation_manifest_matches(
	const struct aux_slot_activation_record *record,
	const struct aux_slot_activate_req *req)
{
	return record && req && !memcmp(record->manifest_sha256,
		req->manifest_sha256, sizeof(record->manifest_sha256));
}

static bool pending_activation_stale(
	const struct aux_slot_transaction_ops *ops,
	const struct aux_slot_activation_record *record)
{
	struct aux_slot_journal_record journal;
	int error;

	if (!ops || !record || !ops->journal_read)
		return false;
	error = ops->journal_read(ops->opaque, &journal);
	return error == -ENOENT ||
		(!error && journal.generation < record->generation);
}

static int activation_complete_state(const struct aux_slot_transaction_ops *ops,
		unsigned int target, bool *target_active)
{
	uint64_t attributes[AUX_SLOT_COUNT];
	uint8_t lun;
	struct aux_slot_attributes decoded;
	unsigned int active;
	int error;

	if (target_active)
		*target_active = false;
	if (!ops || target >= AUX_SLOT_COUNT || !ops->gpt_read ||
		!ops->boot_lun_read)
		return -ENOTSUP;
	error = ops->gpt_read(ops->opaque, attributes);
	if (error)
		return error;
	error = ops->boot_lun_read(ops->opaque, &lun);
	if (error)
		return error;
	if (aux_slot_decode_attributes(attributes[target], &decoded))
		return -EUCLEAN;
	if (target_active)
		*target_active = decoded.active && lun == target + 1U;
	active = decoded.active ? target : AUX_SLOT_COUNT;
	if (active >= AUX_SLOT_COUNT)
		for (unsigned int index = 0; index < AUX_SLOT_COUNT; index++) {
			if (index == target ||
				aux_slot_decode_attributes(attributes[index], &decoded))
				continue;
			if (decoded.active) {
				active = index;
				break;
			}
		}
	if (active >= AUX_SLOT_COUNT || lun != active + 1U ||
		aux_slot_validate_pair(attributes, active))
		return -EUCLEAN;
	if (active == target && decoded.unbootable)
		return -EUCLEAN;
	return 0;
}

static int map_transaction_error(int error)
{
	int mapped;

	if (!error)
		return 0;
	if (error == -ENOTSUP)
		mapped = ENOTSUP;
	else if (error == -EINVAL || error == -EPERM)
		mapped = EINVAL;
	else
		mapped = EIO;
	return mapped;
}

static int public_error(int error)
{
	return error;
}

static void activation_context_close(struct activation_context *context)
{
	if (!context)
		return;
	if (context->open)
		aux_slot_backend_close(context->backend);
	free(context->backend);
	context->backend = NULL;
	if (context->journal_locked)
		(void)flock(context->journal, LOCK_UN);
	if (context->journal >= 0)
		close(context->journal);
	if (context->meta >= 0)
		close(context->meta);
	if (context->bus >= 0)
		ipcbus_destroy(context->bus);
	if (context->fd >= 0)
		close(context->fd);
	context->open = false;
}

static int activation_finish(struct activation_state *state, int result)
{
	if (state) {
		activation_context_close(&state->context);
		free(state);
	}
	return result;
}

static int activation_context_open(const char *device_path,
				   struct activation_context *context,
	struct aux_slot_transaction_ops *operations)
{
	char block_path[128];
	const char *name;
	ipcbus_result result = {0};
	int64_t instance;
	int error;

	if (!device_path || !context || !operations)
		return -EINVAL;
	*context = (struct activation_context){.fd = -1, .bus = -1,
		.meta = -1, .journal = -1};
	context->backend = calloc(1, sizeof(*context->backend));
	if (!context->backend)
		return -ENOMEM;
	context->fd = open(device_path, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
	if (context->fd < 0) {
		error = -errno;
		goto error;
	}
	name = strrchr(device_path, '/');
	name = name ? name + 1 : device_path;
	if (!*name || strchr(name, '/') || snprintf(block_path,
						    sizeof(block_path), "/kernel/block/%s", name) >=
		(int)sizeof(block_path)) {
		error = -EINVAL;
		goto error;
	}
	context->bus = ipcbus_create();
	if (context->bus < 0) {
		error = ENOTSUP;
		goto error;
	}
	if (ipcbus_read_property(context->bus, block_path, "Instance",
				 &result) < 0 || !ipcbus_view_int(result.value, &instance) ||
		instance < 0) {
		ipcbus_result_release(context->bus, &result);
		error = ENOTSUP;
		goto error;
	}
	ipcbus_result_release(context->bus, &result);
	context->meta = open(AUX_INSTALL_META_PATH,
			     O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (context->meta < 0) {
		error = ENOTSUP;
		goto error;
	}
	context->journal = openat(context->meta, "slot-transaction.journal",
				  O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (context->journal < 0) {
		error = errno;
		goto error;
	}
	if (flock(context->journal, LOCK_EX | LOCK_NB) < 0) {
		error = errno == EWOULDBLOCK ? -EBUSY : -errno;
		goto error;
	}
	context->journal_locked = true;
	error = aux_slot_backend_init(context->backend, context->fd,
				      context->bus, (uint64_t)instance, context->journal, name);
	if (error)
		goto error;
	*operations = aux_slot_backend_operations(context->backend);
	context->open = true;
	return 0;
error:
	if (context->backend) {
		aux_slot_backend_close(context->backend);
		free(context->backend);
	}
	if (context->journal_locked)
		(void)flock(context->journal, LOCK_UN);
	if (context->journal >= 0)
		close(context->journal);
	if (context->meta >= 0)
		close(context->meta);
	if (context->bus >= 0)
		ipcbus_destroy(context->bus);
	if (context->fd >= 0)
		close(context->fd);
	*context = (struct activation_context){.fd = -1, .bus = -1,
		.meta = -1, .journal = -1};
	return error < 0 ? error : -error;
}

static int activation_plan(const struct aux_slot_transaction_ops *operations,
			   unsigned int target, struct aux_slot_transaction *transaction)
{
	uint64_t attributes[AUX_SLOT_COUNT];
	uint8_t lun;
	unsigned int source;
	int error;

	if (!operations || !transaction || !operations->gpt_read ||
	    !operations->boot_lun_read)
		return -ENOTSUP;
	error = operations->gpt_read(operations->opaque, attributes);
	if (error)
		return error;
	error = operations->boot_lun_read(operations->opaque, &lun);
	if (error)
		return error;
	for (source = 0; source < AUX_SLOT_COUNT; source++) {
		struct aux_slot_attributes decoded;

		if (aux_slot_decode_attributes(attributes[source], &decoded))
			return -EINVAL;
		if (decoded.active)
			break;
	}
	if (source >= AUX_SLOT_COUNT || source == target)
		return -EINVAL;
	return aux_slot_plan_verified_activation(attributes, source, target, lun,
		transaction);
}

int aux_slot_activate_verified(const struct aux_slot_activate_req *req,
			       struct aux_slot_activate_result *out)
{
	struct aux_slot_transaction_ops injected = {0};
	struct aux_slot_transaction_ops *operations = &injected;
	struct activation_state *state;
	struct activation_context *context;
	struct aux_slot_activation_record *activation;
	struct aux_slot_journal_record *journal;
	struct aux_slot_transaction *transaction;
	unsigned int target;
	bool have_activation = false;
	bool resume = false;
	int activation_error;
	int error;

	if (out)
		*out = (struct aux_slot_activate_result){0};
	if (!req || !out)
		return public_error(EINVAL);
	if (target_slot(req, &target) || validate_partitions(req))
		return public_error(EINVAL);
	state = calloc(1, sizeof(*state));
	if (!state)
		return public_error(EIO);
	state->context = (struct activation_context){
		.fd = -1, .bus = -1, .meta = -1, .journal = -1};
	context = &state->context;
	activation = &state->activation;
	journal = &state->journal;
	transaction = &state->transaction;
	if (req->operations) {
		injected = *req->operations;
		operations = &injected;
		if (!operations->activation_read || !operations->activation_write)
			return activation_finish(state, public_error(ENOTSUP));
	} else {
		error = activation_context_open(req->device_path, context,
						operations);
		if (error) {
			int status = error == -ENOTSUP ? ENOTSUP :
				error == -EBUSY ? EBUSY :
				(error == -EINVAL || error == -EPERM) ? EINVAL : EIO;

			return activation_finish(state, public_error(status));
		}
	}
	activation_error = operations->activation_read(operations->opaque,
		activation);
	if (activation_error == 0)
		have_activation = true;
	else if (activation_error != -ENOENT)
		return activation_finish(state, public_error(EIO));
	if (have_activation) {
		if (!activation_matches(activation, req, target)) {
			if (activation->state == AUX_SLOT_ACTIVATION_PENDING) {
				if (activation_id_matches(activation, req) &&
					!activation_manifest_matches(activation, req))
					return activation_finish(state, public_error(EINVAL));
				if (pending_activation_stale(operations, activation)) {
					have_activation = false;
					resume = false;
				} else {
				int status = activation_id_matches(activation, req) ?
					EINVAL : EBUSY;

				return activation_finish(state, public_error(status));
				}
			}
			if (have_activation && activation_id_matches(activation, req) &&
				!activation_manifest_matches(activation, req))
				return activation_finish(state, public_error(EINVAL));
			if (have_activation && activation_id_matches(activation, req) &&
				activation->target_slot == target)
				return activation_finish(state, public_error(EINVAL));
		} else if (activation->state == AUX_SLOT_ACTIVATION_COMPLETE) {
			bool target_active = false;

			if (!req->operations) {
				error = aux_slot_backend_verify_partitions(context->backend,
					req->partitions, req->partition_count, target);
				if (error)
					return activation_finish(state, public_error(EIO));
			}
				error = activation_complete_state(operations, target,
					&target_active);
			if (error)
				return activation_finish(state, public_error(EIO));
			if (target_active) {
					out->already_done = true;
					out->stage = AUX_SLOT_STAGE_COMPLETE;
					return activation_finish(state, 0);
				}
		} else if (activation->state == AUX_SLOT_ACTIVATION_PENDING) {
			resume = true;
		}
	}
	if (!req->operations) {
		error = aux_slot_backend_verify_partitions(context->backend,
							   req->partitions,
							   req->partition_count,
							   target);
		if (error) {
			error = map_transaction_error(error);
			return activation_finish(state, public_error(error));
		}
	}
	if (!have_activation || !resume) {
		uint64_t generation = have_activation ? activation->generation + 1U : 1U;
		struct aux_slot_journal_record previous;

		/* Validate the old completion and the new target before replacing AUXACT1. */
		if (have_activation && activation->state == AUX_SLOT_ACTIVATION_COMPLETE) {
				error = activation_complete_state(operations,
					activation->target_slot, NULL);
			if (error)
				return activation_finish(state, public_error(EIO));
		}
		error = activation_plan(operations, target, transaction);
		if (error)
			return activation_finish(state,
				public_error(map_transaction_error(error)));

		if (operations->journal_read &&
			!operations->journal_read(operations->opaque, &previous) &&
			previous.generation >= generation)
			generation = previous.generation + 1U;
		error = activation_record_make(activation, req, target,
					       generation,
			AUX_SLOT_ACTIVATION_PENDING);
		if (error || operations->activation_write(operations->opaque,
							  activation))
			return activation_finish(state, public_error(EIO));
	}
	if (resume) {
		if (operations->journal_read)
			error = operations->journal_read(operations->opaque, journal);
		else
			error = -ENOTSUP;
		if (!error) {
				if (journal->generation < activation->generation) {
					/* The pending record may predate a lost first journal write. */
					resume = false;
					error = 0;
				} else if (journal->target_slot != target ||
					journal->source_slot >= AUX_SLOT_COUNT ||
					journal->source_slot == target) {
					error = -EUCLEAN;
				} else if (journal->stage >= AUX_SLOT_STAGE_RECOVERY) {
				error = activation_plan(operations, target, transaction);
					if (!error) {
						transaction->generation = activation->generation ?
							activation->generation - 1U : 0;
					error = aux_slot_transaction_run(transaction,
									 operations, false);
					}
			} else {
				error = aux_slot_transaction_resume(transaction, journal,
								    operations);
			}
		} else if (error == -ENOENT) {
			resume = false;
		} else {
			resume = true;
		}
	}
	if (!resume) {
		error = activation_plan(operations, target, transaction);
		if (!error) {
			transaction->generation = activation->generation ?
				activation->generation - 1U : 0;
			error = aux_slot_transaction_run(transaction, operations, false);
		}
	}
	if (error) {
		out->stage = error == -EUCLEAN ? AUX_SLOT_STAGE_RECOVERY :
			AUX_SLOT_STAGE_NONE;
		error = map_transaction_error(error);
		return activation_finish(state, public_error(error));
	}
	activation->state = AUX_SLOT_ACTIVATION_COMPLETE;
	aux_slot_activation_seal(activation);
	if (operations->activation_write(operations->opaque, activation)) {
		out->stage = AUX_SLOT_STAGE_COMPLETE;
		return activation_finish(state, public_error(EIO));
	}
	out->stage = AUX_SLOT_STAGE_COMPLETE;
	return activation_finish(state, 0);
}
