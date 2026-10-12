set pagination off
info threads
set $efi_trace_count = *(unsigned long*)$efi_trace_sequence_address
set $efi_trace_storage = (efi_service_trace_record*)$efi_trace_storage_address
set $efi_trace_first = $efi_trace_count > 128 ? $efi_trace_count - 128 : 0
printf "EFI trace records=%lu\n", $efi_trace_count
set $efi_trace_index = $efi_trace_first
while $efi_trace_index < $efi_trace_count
set $efi_trace_record = &$efi_trace_storage[$efi_trace_index % 1024]
if $efi_trace_record->phase == EFI_SERVICE_TRACE_HANDOFF
printf "seq=%lu domain=%lu ", $efi_trace_record->sequence, $efi_trace_record->domain
output $efi_trace_record->handoff_stage
printf " status=%#lx error=%d key=%lu inventory=%lu\n", $efi_trace_record->handoff_status, $efi_trace_record->handoff_error, $efi_trace_record->memory_map_key, $efi_trace_record->inventory_version
if $efi_trace_record->blocking_task != 0
printf "blocking task=%ld reason=", $efi_trace_record->blocking_task
output $efi_trace_record->blocking_reason
printf "\n"
end
end
set $efi_trace_index = $efi_trace_index + 1
end
set $efi_handoff_task_node = sched_tasks
set $efi_handoff_task_count = 0
while $efi_handoff_task_node != 0 && $efi_handoff_task_count < 128
set $efi_handoff_task = (task*)((char*)$efi_handoff_task_node - (long)&((task*)0)->all)
printf "task=%ld name=%s state=", $efi_handoff_task->pid, $efi_handoff_task->name
output $efi_handoff_task->state
printf " oncpu=%d waitable=%d frozen=%d queue=", $efi_handoff_task->oncpu, $efi_handoff_task->handoff_waitable, $efi_handoff_task->handoff_frozen
output $efi_handoff_task->queue_kind
printf "\n"
set $efi_handoff_task_node = $efi_handoff_task_node->next
set $efi_handoff_task_count = $efi_handoff_task_count + 1
end
detach
