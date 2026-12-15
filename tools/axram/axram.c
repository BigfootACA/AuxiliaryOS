// SPDX-License-Identifier: LGPL-3.0-or-later
// One-shot consumer of the firmware's deferred, host-owned RAM ranges.
#include <ntddk.h>
#include <stdlib.h>
#include <aux_klib.h>

typedef struct {
    ULONGLONG Start;
    ULONGLONG Pages;
} AXRM_RANGE;

typedef struct {
    UCHAR Header[36];
    ULONG Count;
    AXRM_RANGE Ranges[8192];
} AXRM_TABLE;

C_ASSERT(sizeof(AXRM_TABLE) == 131112);
typedef NTSTATUS (NTAPI *ADD_RAM)(PPHYSICAL_ADDRESS, PLARGE_INTEGER);

DRIVER_INITIALIZE DriverEntry;
DRIVER_UNLOAD AxramUnload;

VOID AxramUnload(PDRIVER_OBJECT Object)
{
    UNREFERENCED_PARAMETER(Object);
    // Memory accepted by the OS remains online.
}

static int __cdecl CompareRanges(const void *Left, const void *Right)
{
    ULONGLONG a = ((const AXRM_RANGE *)Left)->Start;
    ULONGLONG b = ((const AXRM_RANGE *)Right)->Start;
    return (a > b) - (a < b);
}

static BOOLEAN ValidateTable(AXRM_TABLE *Table)
{
    UCHAR sum = 0;
    ULONG length;
    ULONGLONG end = 0;
    RtlCopyMemory(&length, Table->Header + 4, sizeof(length));
    if (length != sizeof(*Table) || Table->Header[8] != 1 ||
        !RtlEqualMemory(Table->Header, "AXRM", 4) ||
        !RtlEqualMemory(Table->Header + 10, "CLSFUNAUXOSRAM", 14) ||
        Table->Count > RTL_NUMBER_OF(Table->Ranges)) return FALSE;
    for (ULONG i = 0; i < sizeof(*Table); ++i)
        sum = (UCHAR)(sum + ((UCHAR *)Table)[i]);
    if (sum) return FALSE;
    qsort(Table->Ranges, Table->Count, sizeof(AXRM_RANGE), CompareRanges);
    for (ULONG i = 0; i < Table->Count; ++i) {
        AXRM_RANGE r = Table->Ranges[i];
        if (!r.Start || (r.Start & (PAGE_SIZE - 1)) || r.Start < end ||
            r.Start >= MAXLONGLONG || !r.Pages ||
            r.Pages > (MAXLONGLONG - r.Start) / PAGE_SIZE) return FALSE;
        end = r.Start + r.Pages * PAGE_SIZE;
    }
    return TRUE;
}

// A service may request parity with an independently measured boot.
// Only a page budget is configurable. Addresses always come from AXRM.
static NTSTATUS ReadTarget(PUNICODE_STRING Path, PULONGLONG TargetPages)
{
    OBJECT_ATTRIBUTES attrs;
    UNICODE_STRING key = RTL_CONSTANT_STRING(L"TargetVisibleKiB");
    HANDLE handle;
    ULONG used;
    union {
        KEY_VALUE_PARTIAL_INFORMATION information;
        UCHAR bytes[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONGLONG)];
    } value;
    ULONGLONG kib;
    *TargetPages = 0;
    InitializeObjectAttributes(&attrs, Path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    NTSTATUS status = ZwOpenKey(&handle, KEY_QUERY_VALUE, &attrs);
    if (!NT_SUCCESS(status)) return status;
    status = ZwQueryValueKey(handle, &key, KeyValuePartialInformation,
                             &value, sizeof(value), &used);
    ZwClose(handle);
    if (status == STATUS_OBJECT_NAME_NOT_FOUND) return STATUS_SUCCESS;
    if (!NT_SUCCESS(status)) return status;
    if (value.information.Type != REG_QWORD || value.information.DataLength != sizeof(kib))
        return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(&kib, value.information.Data, sizeof(kib));
    if (!kib || kib % (PAGE_SIZE / 1024)) return STATUS_INVALID_PARAMETER;
    *TargetPages = kib / (PAGE_SIZE / 1024);
    return STATUS_SUCCESS;
}

// Check every range before making the first change. On a retry, skip
// complete ranges already online and refuse a partially overlapping run.
static NTSTATUS ExcludeOnline(AXRM_TABLE *Table, ULONGLONG TargetPages)
{
    PPHYSICAL_MEMORY_RANGE current = MmGetPhysicalMemoryRangesEx2(NULL, 0);
    if (!current) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS status = STATUS_SUCCESS;
    ULONGLONG online = 0;
    for (PPHYSICAL_MEMORY_RANGE p = current; p->NumberOfBytes.QuadPart; ++p)
        online += (ULONGLONG)p->NumberOfBytes.QuadPart / PAGE_SIZE;
    if (TargetPages && online >= TargetPages) {
        ExFreePool(current);
        Table->Count = 0;
        return online == TargetPages ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    }
    for (ULONG i = 0; i < Table->Count; ++i) {
        AXRM_RANGE *r = &Table->Ranges[i];
        ULONGLONG end = r->Start + r->Pages * PAGE_SIZE;
        for (PPHYSICAL_MEMORY_RANGE p = current; p->NumberOfBytes.QuadPart; ++p) {
            ULONGLONG start = (ULONGLONG)p->BaseAddress.QuadPart;
            ULONGLONG limit = start + (ULONGLONG)p->NumberOfBytes.QuadPart;
            if (start >= end || limit <= r->Start) continue;
            if (start <= r->Start && limit >= end) r->Pages = 0;
            else status = STATUS_CONFLICTING_ADDRESSES;
            break;
        }
        if (!NT_SUCCESS(status)) break;
    }
    ExFreePool(current);
    if (NT_SUCCESS(status) && TargetPages) {
        ULONGLONG remaining = TargetPages - online;
        for (ULONG i = 0; i < Table->Count; ++i) {
            AXRM_RANGE *r = &Table->Ranges[i];
            if (r->Pages > remaining) r->Pages = remaining;
            remaining -= r->Pages;
        }
        // No partial admission when this boot cannot meet the target.
        if (remaining) return STATUS_INSUFFICIENT_RESOURCES;
    }
    return status;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT Object, PUNICODE_STRING Path)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"MmAddPhysicalMemory");
    PVOID routine = MmGetSystemRoutineAddress(&name);
    ADD_RAM add;
    ULONG size = 0, accepted = 0;
    ULONGLONG pages = 0;
    ULONGLONG targetPages;
    RtlCopyMemory(&add, &routine, sizeof(add));
    if (!add) return STATUS_NOT_SUPPORTED;
    NTSTATUS status = ReadTarget(Path, &targetPages);
    if (!NT_SUCCESS(status)) return status;
    status = AuxKlibInitialize();
    if (!NT_SUCCESS(status)) return status;
    AXRM_TABLE *table = ExAllocatePool2(POOL_FLAG_PAGED, sizeof(*table), 'mRxA');
    if (!table) return STATUS_INSUFFICIENT_RESOURCES;
    // ACPI provider, little-endian AXRM ID. No external address input.
    status = AuxKlibGetSystemFirmwareTable(0x41435049, 0x4d525841, table, sizeof(*table), &size);
    if (!NT_SUCCESS(status)) goto Done;
    if (size != sizeof(*table) || !ValidateTable(table)) {
        status = STATUS_INVALID_PARAMETER;
        goto Done;
    }
    status = ExcludeOnline(table, targetPages);
    if (!NT_SUCCESS(status)) goto Done;
    for (ULONG i = 0; i < table->Count; ++i) {
        AXRM_RANGE r = table->Ranges[i];
        if (!r.Pages) continue;
        PHYSICAL_ADDRESS base;
        LARGE_INTEGER bytes;
        base.QuadPart = (LONGLONG)r.Start;
        bytes.QuadPart = (LONGLONG)(r.Pages * PAGE_SIZE);
        status = add(&base, &bytes);
        if (!NT_SUCCESS(status)) break;
        if ((ULONGLONG)base.QuadPart != r.Start ||
            (ULONGLONG)bytes.QuadPart != r.Pages * PAGE_SIZE) {
            status = STATUS_PARTIAL_COPY;
            break;
        }
        pages += r.Pages;
        ++accepted;
    }
Done:
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
        "AXRM: accepted %lu ranges, %llu KiB, status %08lx\n",
        accepted, pages * (PAGE_SIZE / 1024), status);
    ExFreePoolWithTag(table, 'mRxA');
    Object->DriverUnload = AxramUnload;
    return status;
}
