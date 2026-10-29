set pagination off
info threads
if $_isvoid($efi_trace_capacity)
set $efi_trace_capacity = 1024
end
set $efi_trace_count = *(unsigned long*)$efi_trace_sequence_address
set $efi_trace_storage = (efi_service_trace_record*)$efi_trace_storage_address
set $efi_trace_first = $efi_trace_count > $efi_trace_capacity ? $efi_trace_count - $efi_trace_capacity : 0
printf "EFI trace records=%lu\n", $efi_trace_count
set $efi_trace_index = $efi_trace_first
while $efi_trace_index < $efi_trace_count
set $efi_trace_record = &$efi_trace_storage[$efi_trace_index % $efi_trace_capacity]
set $efi_r = $efi_trace_record
if $efi_trace_record->phase == EFI_SERVICE_TRACE_HANDOFF
printf "seq=%lu domain=%lu ", $efi_trace_record->sequence, $efi_trace_record->domain
output $efi_trace_record->handoff_stage
printf " timestamp=%lu", $efi_r->timestamp
printf " status=%#lx error=%d", $efi_r->handoff_status, $efi_r->handoff_error
printf " key=%lu inventory=%lu\n", $efi_r->memory_map_key, $efi_r->inventory_version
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
set $efi_task = $efi_handoff_task
printf "task=%ld name=%s state=", $efi_handoff_task->pid, $efi_handoff_task->name
output $efi_handoff_task->state
printf " oncpu=%#lx waitable=%d frozen=%d queue=", (unsigned long)$efi_task->oncpu, $efi_task->handoff_waitable, $efi_task->handoff_frozen
output $efi_handoff_task->queue_kind
printf "\n"
set $efi_handoff_task_node = $efi_handoff_task_node->next
set $efi_handoff_task_count = $efi_handoff_task_count + 1
end
python
import gdb
try:
    failure = gdb.parse_and_eval('sched_handoff_last_failure')
except gdb.error:
    failure = None
if failure is not None and int(failure['sequence']):
    gdb.write('FREEZE_BEFORE_CANCEL: ' + str(failure) + '\n')
    for index in range(int(failure['frame_count'])):
        gdb.write('  #' + str(index) + ' ' + gdb.format_address(int(failure['frames'][index])) + '\n')
end
detach
