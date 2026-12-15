# EFI configuration tables and DevicePath contract

Runtime properties describe the services available after ExitBootServices.
GetVariable, GetNextVariableName, GetNextHighMonotonicCount and QueryVariableInfo
are advertised. GetTime is advertised when a platform RTC snapshot is available.
The retained implementation snapshots
runtime variables and maintains its own clock and monotonic counter.
SetTime is advertised when the retained counter is readable. It re-anchors the
retained clock to the given time, keeps its TimeZone and Daylight, and also
starts a clock that had no RTC snapshot. The time lasts for the current boot
only and is not written back to the RTC. SetWakeupTime and SetVariable are
write-protected stubs after the handoff and are not advertised. GetWakeupTime
depends on a cached platform alarm and is not advertised. Capsule calls are
unsupported.

SetVirtualAddressMap and ConvertPointer are not advertised by this contract.
Linux therefore selects `novamap` and keeps an identity runtime map. The
configuration array, runtime properties, memory attributes, debug image header,
entry array, normal records and their LoadedImage metadata and paths occupy
RuntimeServicesData pages with EFI_MEMORY_RUNTIME. Their physical pointers
remain stable after ExitBootServices. This contract does not promise virtual
conversion of the nested debug image pointers.

The retained service image accepts SetVirtualAddressMap only when the RtCode
and RtData regions keep the same relative virtual offset used by the
PC-relative dispatch literal. An offset mismatch returns EFI_NO_MAPPING without
publishing partial conversion, records `EFI_RETAINED_REASON_RTCODE_RTDATA_OFFSET`
for the attempt, and latches the first failure with the physical and proposed
virtual RtCode/RtData addresses in retained memory. The latch and its attempt
count survive later map attempts and host teardown; an offset mismatch takes
priority over an earlier generic validation diagnostic so its addresses are
still reported after a later successful map. After teardown the retained
image cannot call discarded host logging text; `utils/dump-log --retained
<state-address> --base <dump-base> -m <memory-dump>` reads the latched diagnostic
from a memory dump and emits the RtCode/RtData offset-mismatch warning. In-process
callers also log the mismatch through the host invocation path. Before commit,
the retained code, dispatch data and complete state spans are verified through
active translations for RX/RW, NX and identity mappings on every page. The retained
vector page also mirrors the reset conduit, cold-reset FID and park policy so a
nested fault can reset without dereferencing RtData. A recorded fault sets the
readable `disabled` flag; concurrent Runtime callers return EFI_NOT_READY instead
of spinning on the retained state lock, and a racing fault that loses the atomic
claim parks while the recorder owns reset. A fault from the reset decision block
(for example an HVC/SMC undefined at the active EL) parks in the DAIF-masked loop
without retrying the reset or overwriting the first record. The vector entry
keeps interrupted x17 in SP_EL0 so the record's TPIDRRO_EL0 field is the original
interrupted value.

Runtime handoff cmdline switches:

- `efi_runtime_fault_park=1`: on the first retained Runtime fault, record it
  and park in the retained vector page. The default (unset or not `1`) records
  the fault and then invokes the captured PSCI reset conduit.
- `efi_nt_errata=0`: disable the one-time Windows loader errata patch applied
  when ExitBootServices is called from a recognized Windows loader. The patch
  remains enabled by default.

Memory attributes are refreshed before GetMemoryMap and before the retained
runtime is armed. One domain lock covers the snapshot, generation check,
compaction and publication. The descriptor array includes adopted runtime
regions and describes actual page protections; readers must use entry_count
and descriptor_size. Capacity grows before a final map is returned, with a
bounded allocation retry. An unchanged generation causes no allocation.

DevicePathUtilities, DevicePathToText and DevicePathFromText use their UEFI
signatures: none has a `This` parameter. Pointer methods return NULL on failure,
GetDevicePathSize returns zero, and IsDevicePathMultiInstance returns false.
Returning EFI_STATUS error values in these pointer slots would violate UEFI.
The internal dispatcher separately reports EFI_INVALID_PARAMETER,
EFI_OUT_OF_RESOURCES, EFI_NOT_READY and EFI_UNSUPPORTED for validation and tests.

Text conversion has a deliberately bounded grammar: Pci(device,function),
PciRoot(uid), Acpi(hid,uid), File(path), and the lossless local
Path(type,subtype,hex-payload) form for other binary nodes. Numbers may be
decimal or prefixed with 0x. Slash separates nodes and comma separates complete
instances. File paths use backslashes; parentheses within file names are not
supported. Unknown text node names are rejected. DisplayOnly and AllowShortcuts
currently select the same canonical output. This is not a claim of full UEFI
text grammar coverage; USB, UART, URI, vendor, hard-drive and other standard
spellings remain unsupported. Boot loaders using binary paths retain their
nodes without needing text conversion.

Every whole-path method validates all instances through EndEntire before
producing output. Single-node methods validate that node's bounds, type,
length and known payload invariants; a node does not require a following End
node. CreateDeviceNode validates the requested header and zero-filled node.
Guest reads and output sizes are bounded by EFI_PATH_MAX_BYTES. A rejected
GetNextDevicePathInstance leaves both caller outputs unchanged.
