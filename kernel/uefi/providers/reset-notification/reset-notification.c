/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "reset-notification-private.h"
#include "../call-private.h"
#include "../../execution/execution-private.h"
#include <kernel/core/reboot.h>
#include <kernel/firmware/efi-protocol.h>
#include <kernel/ns/capable.h>

typedef struct efi_reset_target {
	uintn_t function;
	efi_image_record *image;
} efi_reset_target;

typedef struct efi_reset_dispatch {
	efi_reset_target *targets;
	size_t count, index;
	uintn_t reset_type;
	uintn_t status;
	uintn_t data_size;
	uintn_t reset_data;
} efi_reset_dispatch;

static uint64_t reset_pc(const cpu_context *context)
{
#if defined(HAVE_cpu_context_aarch64)
	return context->arm64.elr;
#else
	(void)context;
	return 0;
#endif
}

static void clear_callbacks(efi_reset_notification_state *state)
{
	while (state->callbacks) {
		container_val(callback, list_first(state->callbacks),
			      efi_reset_notification_callback, node);
		list_obj_strip(&state->callbacks, &callback->node);
		efi_image_unref(callback->image);
		free(callback);
	}
}

static void destroy(efi_domain *domain, void *data)
{
	efi_reset_notification_state *state = data;
	if (!state)
		return;
	clear_callbacks(state);
	if (state->backing) {
		efi_protocol_remove_handle(domain, state->backing);
		(void)efi_domain_free_owned(domain, state->backing, 1);
	}
	if (state->stubs)
		(void)efi_domain_free_owned(domain, state->stubs, 1);
	free(state);
}

static int create(efi_domain *domain, void **data)
{
	efi_reset_notification_state *state = zalloc(sizeof(*state));
	if (!state)
		return ENOMEM;
	efi_status status =
	    efi_provider_stubs_create(domain, EFI_PROVIDER_RESET_NOTIFICATION,
				      EFI_RESET_NOTIFICATION_METHOD_COUNT, &state->stubs);
	if (status == EFI_SUCCESS)
		status = efi_domain_allocate_owned(domain, efi_bs_data, 1, VM_READ | VM_WRITE,
						   &state->backing);
	if (status != EFI_SUCCESS) {
		destroy(domain, state);
		return ENOMEM;
	}
	efi_reset_notification_protocol protocol = {
	    .register_reset_notify = (efi_register_reset_notify)state->stubs,
	    .unregister_reset_notify =
		(efi_unregister_reset_notify)(state->stubs + EFI_PROVIDER_STUB_SIZE),
	};
	if (mm_copy_to_user(domain->mm, state->backing, &protocol, sizeof(protocol))) {
		destroy(domain, state);
		return EFAULT;
	}
	efi_protocol_binding binding = {gEfiResetNotificationProtocolGuid, state->backing};
	status = efi_protocol_install_many(domain, &state->backing, &binding, 1, false, false, NULL,
					   NULL);
	if (status != EFI_SUCCESS) {
		destroy(domain, state);
		return status == EFI_OUT_OF_RESOURCES ? ENOMEM : EIO;
	}
	*data = state;
	return 0;
}

static efi_status reset_callback(efi_domain *domain, void *data, unsigned method,
				 const uint64_t *args)
{
	efi_reset_notification_state *state = data;
	if (method >= EFI_RESET_NOTIFICATION_METHOD_COUNT || args[0] != state->backing ||
	    !args[1] || !efi_guest_address_valid(domain->mm, args[1]))
		return EFI_INVALID_PARAMETER;
	for (list *l = list_first(state->callbacks); l; l = list_next(l)) {
		container_val(callback, l, efi_reset_notification_callback, node);
		if (callback->function == args[1]) {
			if (method == EFI_RESET_NOTIFICATION_UNREGISTER) {
				list_obj_strip(&state->callbacks, &callback->node);
				efi_image_unref(callback->image);
				free(callback);
				return EFI_SUCCESS;
			}
			return EFI_ALREADY_STARTED;
		}
	}
	if (method == EFI_RESET_NOTIFICATION_UNREGISTER)
		return EFI_INVALID_PARAMETER;
	efi_image_record *image = efi_image_code_owner_get(domain, args[1]);
	if (!image) {
		task *owner = task_current();
		if (owner && owner->exec_binding &&
		    owner->exec_binding->ops == &efi_execution_ops) {
			efi_execution *execution =
			    container_of(owner->exec_binding, efi_execution, binding);
			if (execution->domain == domain)
				image = efi_image_ref(execution->current);
		}
	}
	if (!image)
		return EFI_INVALID_PARAMETER;
	efi_reset_notification_callback *callback = zalloc(sizeof(*callback));
	if (!callback) {
		efi_image_unref(image);
		return EFI_OUT_OF_RESOURCES;
	}
	callback->function = args[1];
	callback->image = image;
	list_obj_add(&state->callbacks, &callback->node);
	return EFI_SUCCESS;
}

static void image_remove(efi_domain *domain, void *data, efi_image_record *image)
{
	(void)domain;
	efi_reset_notification_state *state = data;
	for (list *l = list_first(state->callbacks); l;) {
		list *next = list_next(l);
		container_val(callback, l, efi_reset_notification_callback, node);
		if (callback->image == image) {
			list_obj_strip(&state->callbacks, &callback->node);
			efi_image_unref(callback->image);
			free(callback);
		}
		l = next;
	}
}

static unsigned argument_count(unsigned method)
{
	return method < EFI_RESET_NOTIFICATION_METHOD_COUNT ? 2 : 0;
}

static efi_status invoke(efi_domain *domain, void *data, unsigned method, const uint64_t *args)
{
	return reset_callback(domain, data, method, args);
}

static void dispatch_release(void *data)
{
	efi_reset_dispatch *dispatch = data;
	for (size_t index = 0; index < dispatch->count; index++)
		if (dispatch->targets[index].image)
			efi_image_call_put(dispatch->targets[index].image);
	free(dispatch->targets);
	free(dispatch);
}

static noreturn void execute_reset(efi_execution *image, cpu_context *context, uintn_t type)
{
	kern_reboot_mode mode;
	switch (type) {
	case RESET_WARM:
		mode = REBOOT_REBOOT_WARM;
		break;
	case RESET_SHUTDOWN:
		mode = REBOOT_POWER_OFF;
		break;
	case RESET_COLD:
	case RESET_PLATFORM_SPECIFIC:
	default:
		mode = REBOOT_REBOOT_COLD;
		break;
	}
	(void)kern_reboot(mode);
	efi_execution_abort(image, reset_pc(context), "ResetSystem returned");
	task_exit(0);
}

static noreturn void finish_reset(efi_execution *image, cpu_context *context, uintn_t type)
{
	if (image->reset_to_runner) {
		efi_execution_abort(image, reset_pc(context), "ResetSystem");
		task_exit(0);
	}
	execute_reset(image, context, type);
}

static void dispatch_done(efi_execution *image, task *owner, cpu_context *context, void *data,
			  efi_status status);

static const efi_guest_call_ops dispatch_ops = {
	.complete = dispatch_done,
	.release = dispatch_release,
};

static void dispatch_done(efi_execution *image, task *owner, cpu_context *context, void *data,
			  efi_status status)
{
	efi_reset_dispatch *dispatch = data;
	(void)status;
	while (dispatch->index < dispatch->count) {
		efi_reset_target *target = &dispatch->targets[dispatch->index++];
		uintn_t function = target->function;
		if (!target->image)
			continue;
		if (!efi_guest_address_valid(image->domain->mm, function))
			continue;
		uintn_t args[] = {dispatch->reset_type, dispatch->status, dispatch->data_size,
				  dispatch->reset_data};
		efi_status next_status = efi_guest_upcall_begin_arguments(
		    image, owner, context, target->image, function, args, ARRAY_SIZE(args),
		    &dispatch_ops, dispatch);
		if (next_status == EFI_SUCCESS)
			return;
	}
	uintn_t type = dispatch->reset_type;
	dispatch_release(dispatch);
	finish_reset(image, context, type);
}

bool efi_reset_notification_begin(efi_execution *image, task *owner, cpu_context *context,
				  const uintn_t *args)
{
	/* A worker of the Runtime may be the kernel's, and call its image's code. */
	if (image->domain->private || !task_capable(owner, NS_CAP_SYS_BOOT)) {
		efi_execution_abort(image, reset_pc(context), "ResetSystem denied");
		task_exit(1);
	}
	efi_provider_instance *instance = efi_provider_call_get(
	    image->domain, EFI_PROVIDER_RESET_NOTIFICATION, EFI_PROVIDER_CALL_INVOKE);
	efi_reset_notification_state *state = instance ? instance->state : NULL;
	if (!state || state->resetting || !state->callbacks) {
		if (state)
			state->resetting = true;
		if (instance)
			efi_provider_call_put(image->domain, instance);
		finish_reset(image, context, args[0]);
	}
	state->resetting = true;
	efi_reset_dispatch *dispatch = zalloc(sizeof(*dispatch));
	if (!dispatch) {
		efi_provider_call_put(image->domain, instance);
		finish_reset(image, context, args[0]);
	}
	dispatch->count = list_count(state->callbacks);
	dispatch->targets = calloc(dispatch->count, sizeof(*dispatch->targets));
	if (!dispatch->targets) {
		efi_provider_call_put(image->domain, instance);
		free(dispatch);
		finish_reset(image, context, args[0]);
	}
	{
		size_t index = 0;
		for (list *l = list_first(state->callbacks); l; l = list_next(l)) {
			container_val(callback, l, efi_reset_notification_callback, node);
			dispatch->targets[index++] = (efi_reset_target){
			    .function = callback->function,
			    .image = efi_image_callback_pin(callback->image),
			};
		}
	}
	efi_provider_call_put(image->domain, instance);
	dispatch->reset_type = args[0];
	dispatch->status = args[1];
	dispatch->data_size = args[2];
	dispatch->reset_data = args[3];
	dispatch_done(image, owner, context, dispatch, EFI_SUCCESS);
	return true;
}

static const efi_provider_ops reset_notification_provider = {
	.type = EFI_PROVIDER_RESET_NOTIFICATION,
	.create = create,
	.destroy = destroy,
	.image_remove = image_remove,
	.argument_count = argument_count,
	.invoke = invoke,
};

REGISTER_EFI_PROVIDER(reset_notification_provider);
