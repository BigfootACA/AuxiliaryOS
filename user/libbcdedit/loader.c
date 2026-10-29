/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bcd-internal.h"

static const bcd_element_type_entry loader_elements[]={
	{0x21000001,"OSDevice"},
	{0x22000002,"SystemRoot"},{0x23000003,"AssociatedResumeObject"},
	{0x26000010,"DetectKernelAndHal"},{0x22000011,"KernelPath"},
	{0x22000012,"HalPath"},{0x22000013,"DbgTransportPath"},
	{0x25000020,"NxPolicy"},{0x25000021,"PAEPolicy"},
	{0x26000022,"WinPEMode"},{0x26000024,"DisableCrashAutoReboot"},
	{0x26000025,"UseLastGoodSettings"},{0x26000027,"AllowPrereleaseSignatures"},
	{0x26000030,"NoLowMemory"},{0x25000031,"RemoveMemory"},
	{0x25000032,"IncreaseUserVa"},{0x26000040,"UseVgaDriver"},
	{0x26000041,"DisableBootDisplay"},{0x26000042,"DisableVesaBios"},
	{0x26000043,"DisableVgaMode"},{0x25000050,"ClusterModeAddressing"},
	{0x26000051,"UsePhysicalDestination"},{0x25000052,"RestrictApicCluster"},
	{0x26000054,"UseLegacyApicMode"},{0x26000060,"DisableDmaRemapping"},
	{0x26000061,"ForceDmaRemapping"},{0x26000062,"DisablePciDecode"},
	{0x25000063,"PciExpressPolicy"},{0x26000064,"ForceGroupAwareness"},
	{0x25000065,"GroupSize"},{0x26000070,"UseFirmwarePciSettings"},
	{0x25000071,"MsiPolicy"},{0x25000080,"SafeBoot"},
	{0x26000081,"SafeBootAlternateShell"},{0x26000090,"BootLogInitialization"},
	{0x26000091,"VerboseObjectLoadMode"},{0x260000a0,"KernelDebuggerEnabled"},
	{0x260000a1,"DebuggerHalBreakpoint"},{0x260000a2,"UsePlatformClock"},
	{0x260000a3,"ForceLegacyPlatform"},{0x250000a6,"TscSyncPolicy"},
	{0x260000b0,"EmsEnabled"},{0x250000c1,"DriverLoadFailurePolicy"},
	{0x250000c2,"BootMenuPolicy"},{0x260000c3,"AdvancedOptionsOneTime"},
	{0x260000c4,"OptionsEditOneTime"},{0x250000e0,"BootStatusPolicy"},
	{0x260000e1,"DisableElamDrivers"},{0x250000f0,"HypervisorLaunchType"},
	{0x260000f2,"HypervisorDebuggerEnabled"},{0x250000f3,"HypervisorDebuggerType"},
	{0x250000f4,"HypervisorDebuggerPortNumber"},{0x250000f5,"HypervisorDebuggerBaudrate"},
	{0x250000f6,"HypervisorDebugger1394Channel"},{0x250000f7,"BootUxPolicy"},
	{0x220000f9,"HypervisorDebuggerBusParams"},{0x250000fa,"HypervisorNumProc"},
	{0x250000fb,"HypervisorRootProcPerNode"},{0x260000fc,"HypervisorUseLargeVTlb"},
	{0x250000fd,"HypervisorDebuggerNetHostIp"},{0x250000fe,"HypervisorDebuggerNetHostPort"},
	{0x25000100,"TpmBootEntropyPolicy"},{0x22000110,"HypervisorDebuggerNetKey"},
	{0x26000114,"HypervisorDebuggerNetDhcp"},{0x25000115,"HypervisorIommuPolicy"},
	{0x2500012b,"XSaveDisable"},{0},
};


static const bcd_element_class_desc loader_class={
	.entries=loader_elements,
	.objects={0x10200003,0x20200003},
};

static void __attribute__((constructor)) loader_register(void){
	bcd_element_class_register(&loader_class);
}
