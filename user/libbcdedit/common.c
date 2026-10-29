/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bcd-internal.h"

static const bcd_element_type_entry common_elements[]={
	{0x11000001,"ApplicationDevice"},
	{0x12000002,"ApplicationPath"},{0x12000004,"Description"},
	{0x12000005,"PreferredLocale"},{0x14000006,"InheritedObjects"},
	{0x15000007,"TruncatePhysicalMemory"},{0x14000008,"RecoverySequence"},
	{0x16000009,"AutoRecoveryEnabled"},{0x1700000a,"BadMemoryList"},
	{0x1600000b,"AllowBadMemoryAccess"},{0x1500000c,"FirstMegabytePolicy"},
	{0x1500000d,"RelocatePhysicalMemory"},{0x1500000e,"AvoidLowPhysicalMemory"},
	{0x16000010,"DebuggerEnabled"},{0x15000011,"DebuggerType"},
	{0x15000012,"SerialDebuggerPortAddress"},{0x15000013,"SerialDebuggerPort"},
	{0x15000014,"SerialDebuggerBaudRate"},{0x15000015,"1394DebuggerChannel"},
	{0x12000016,"UsbDebuggerTargetName"},{0x16000017,"DebuggerIgnoreUsermodeExceptions"},
	{0x15000018,"DebuggerStartPolicy"},{0x12000019,"DebuggerBusParameters"},
	{0x1500001a,"DebuggerNetHostIP"},{0x1500001b,"DebuggerNetPort"},
	{0x1600001c,"DebuggerNetDhcp"},{0x1200001d,"DebuggerNetKey"},
	{0x16000020,"EmsEnabled"},{0x15000022,"EmsPort"},{0x15000023,"EmsBaudRate"},
	{0x12000030,"LoadOptionsString"},{0x16000040,"DisplayAdvancedOptions"},
	{0x16000041,"DisplayOptionsEdit"},{0x11000043,"BsdLogDevice"},
	{0x12000044,"BsdLogPath"},{0x16000045,"PreserveBsdLog"},
	{0x16000046,"GraphicsModeDisabled"},{0x15000047,"ConfigAccessPolicy"},
	{0x16000048,"DisableIntegrityChecks"},{0x16000049,"AllowPrereleaseSignatures"},
	{0x1200004a,"FontPath"},{0x1500004b,"SiPolicy"},{0x1500004c,"FveBandId"},
	{0x16000050,"ConsoleExtendedInput"},{0x15000052,"GraphicsResolution"},
	{0x15000065,"BootUxDisplayMessage"},{0x15000066,"BootUxDisplayMessageOverride"},
	{0x16000053,"RestartOnFailure"},{0x16000054,"GraphicsForceHighestMode"},
	{0x16000060,"IsolatedExecutionContext"},{0x1600006c,"BootUxDisable"},
	{0x16000074,"BootShutdownDisabled"},{0x17000077,"AllowedInMemorySettings"},
	{0x16000079,"ForceFipsCrypto"},{0x1600007a,"MobileGraphics"},{0},
};

static const bcd_element_class_desc common_class={
	.entries=common_elements,
	.objects={0},
};

static void __attribute__((constructor)) common_register(void){
	bcd_element_class_register(&common_class);
}
