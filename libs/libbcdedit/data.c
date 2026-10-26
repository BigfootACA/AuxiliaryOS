/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Object and element tables follow the public Boot Configuration Data
 * element format: four class bits, four format bits and a 24-bit subtype.
 */

#include"bcd-internal.h"
#include<string.h>
#include<strings.h>
#include<sys/random.h>

const bcd_guid_entry bcd_guids[]={
	{"bootmgr",{{0x9d,0xea,0x86,0x2c,0x5c,0xdd,0x4e,0x70,0xac,0xc1,0xf3,0x2b,0x34,0x4d,0x47,0x95}}},
	{"fwbootmgr",{{0xa5,0xa3,0x0f,0xa2,0x3d,0x06,0x4e,0x9f,0xb5,0xf4,0xa0,0x1d,0xf9,0xd1,0xfc,0xba}}},
	{"memdiag",{{0xb2,0x72,0x1d,0x73,0x1d,0xb4,0x4c,0x62,0xbf,0x78,0xc5,0x48,0xa8,0x80,0x14,0x2d}}},
	{"resume",{{0x14,0x7a,0xa5,0x09,0x03,0x58,0x44,0x73,0xb8,0x3b,0xd9,0x50,0xdd,0xa0,0x06,0x15}}},
	{"ntldr",{{0x46,0x6f,0x5a,0x88,0x0a,0xf2,0x4f,0x76,0x90,0x38,0x09,0x5b,0x17,0x0d,0xc2,0x1c}}},
	{"current",{{0xfa,0x92,0x64,0x93,0x6f,0x1c,0x41,0x93,0xa4,0x14,0x58,0xf0,0xb2,0x45,0x6d,0x1e}}},
	{"badmemory",{{0x51,0x89,0xb2,0x5c,0x55,0x58,0x4b,0xf2,0xbc,0xa4,0x28,0x9b,0x11,0xbd,0x29,0xe2}}},
	{"bootloadersettings",{{0x6e,0xfb,0x52,0xbf,0x17,0x66,0x41,0xdb,0xa6,0xb3,0x0e,0xe5,0xef,0xf7,0x2b,0xd7}}},
	{"dbgsettings",{{0x46,0x36,0x85,0x6e,0x54,0x0f,0x41,0x70,0xa1,0x30,0xa8,0x47,0x76,0xf4,0xc6,0x54}}},
	{"emssettings",{{0x0c,0xe4,0x99,0x1b,0xe6,0xb3,0x4b,0x16,0xb2,0x3c,0x5e,0x0d,0x92,0x50,0xe5,0xd9}}},
	{"globalsettings",{{0x7e,0xa2,0xe1,0xac,0x2e,0x61,0x47,0x28,0xaa,0xa3,0x89,0x6d,0x9d,0x0a,0x9f,0x0e}}},
	{"resumeloadersettings",{{0x1a,0xfa,0x9c,0x49,0x16,0xab,0x4a,0x5c,0x90,0x1b,0x21,0x28,0x02,0xda,0x94,0x60}}},
	{"hypervisorsettings",{{0x7f,0xf6,0x07,0xe0,0x43,0x95,0x11,0xdb,0xb0,0xde,0x08,0x00,0x20,0x0c,0x9a,0x66}}},
	{0},
};

const bcd_object_type_entry bcd_object_types[]={
	{0x10000000,"Inherit"},{0x10100000,"Firmware"},
	{0x10100001,"Firmware-FWBootMgr"},{0x10100002,"Firmware-BootMgr"},
	{0x101fffff,"Firmware-Firmware"},{0x10200000,"Boot"},
	{0x10200003,"Boot-OSLoader"},{0x10200004,"Boot-Resume"},
	{0x10200005,"Boot-MemDiag"},{0x10300000,"Legacy"},
	{0x10300006,"Legacy-NtLdr"},{0x10300007,"Legacy-SetupLdr"},
	{0x10300008,"Legacy-BootSector"},{0x10400000,"RealMode"},
	{0x10400008,"RealMode-BootSector"},{0x10400009,"RealMode-Startup"},
	{0x1020000a,"RealMode-BootApp"},{0x20000000,"Inherit"},
	{0x20100000,"Inherit-Any"},{0x20200001,"Inherit-FWBootMgr"},
	{0x20200002,"Inherit-BootMgr"},{0x20200003,"Inherit-OSLoader"},
	{0x20200004,"Inherit-Resume"},{0x20200005,"Inherit-MemDiag"},
	{0x20200006,"Inherit-NtLdr"},{0x20200008,"Inherit-BootSector"},
	{0x20300000,"Inherit-Device"},{0x30000000,"Device"},{0},
};

static const bcd_element_type_entry manager_elements[]={
	{0x24000001,"DisplayOrder"},{0x24000002,"BootSequence"},
	{0x23000003,"DefaultObject"},{0x25000004,"Timeout"},
	{0x26000005,"AttemptResume"},{0x23000006,"ResumeObject"},
	{0x24000010,"ToolsDisplayOrder"},{0x26000020,"DisplayBootMenu"},
	{0x26000021,"NoErrorDisplay"},{0x21000022,"BcdDevice"},
	{0x22000023,"BcdFilePath"},{0x26000028,"ProcessCustomActionsFirst"},
	{0x27000030,"CustomActionsList"},{0x26000031,"PersistBootSequence"},
	{0},
};

static const bcd_element_type_entry device_elements[]={
	{0x35000001,"RamdiskImageOffset"},{0x35000002,"TftpClientPort"},
	{0x31000003,"SdiDevice"},{0x32000004,"SdiPath"},
	{0x35000005,"RamdiskImageLength"},{0x36000006,"RamdiskExportAsCd"},
	{0x36000007,"RamdiskTftpBlockSize"},{0x36000008,"RamdiskTftpWindowSize"},
	{0x36000009,"RamdiskMulticastEnabled"},{0x3600000a,"RamdiskMulticastTftpFallback"},
	{0x3600000b,"RamdiskTftpVarWindow"},{0},
};

static const bcd_element_type_entry memdiag_elements[]={
	{0x25000001,"PassCount"},{0x25000003,"FailureCount"},{0},
};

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

static const bcd_element_type_entry resume_elements[]={
	{0x21000001,"Reserved1"},{0x22000002,"Reserved2"},
	{0x26000003,"UseCustomSettings"},{0x21000005,"AssociatedOsDevice"},
	{0x26000006,"DebugOptionEnabled"},{0x25000008,"BootMenuPolicy"},{0},
};

const bcd_element_type_entry bcd_element_types[]={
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

static const struct{
	const bcd_element_type_entry*entries;
	uint32_t objects[4];
}element_tables[]={
	{manager_elements,{0x10100001,0x10100002,0x20200001,0x20200002}},
	{device_elements,{0x30000000,0x10300000}},
	{memdiag_elements,{0x10200005,0x20200005}},
	{loader_elements,{0x10200003,0x20200003}},
	{resume_elements,{0x10200004,0x20200004}},
	{bcd_element_types,{0}},
};

const bcd_guid_entry*bcd_guid_find_name(const char*name){
	size_t length;
	if(!name)return NULL;
	length=strlen(name);
	if(length>2&&name[0]=='{'&&name[length-1]=='}')name++,length-=2;
	for(size_t i=0;bcd_guids[i].name;i++)
		if(strlen(bcd_guids[i].name)==length&&
			!strncasecmp(name,bcd_guids[i].name,length))return &bcd_guids[i];
	return NULL;
}

const bcd_guid_entry*bcd_guid_find_value(const bcd_guid*guid){
	if(!guid)return NULL;
	for(size_t i=0;bcd_guids[i].name;i++)
		if(!memcmp(&bcd_guids[i].guid,guid,sizeof(*guid)))return &bcd_guids[i];
	return NULL;
}

const bcd_object_type_entry*bcd_object_type_find(uint32_t type){
	for(size_t i=0;bcd_object_types[i].name;i++)
		if(bcd_object_types[i].type==type)return &bcd_object_types[i];
	return NULL;
}

const bcd_element_type_entry*bcd_element_type_find(uint32_t type){
	for(size_t table=0;table<sizeof(element_tables)/sizeof(element_tables[0]);table++)
		for(const bcd_element_type_entry*entry=element_tables[table].entries;entry->name;entry++)
			if(entry->type==type)return entry;
	return NULL;
}

const bcd_object_type_entry*bcd_object_type_find_name(const char*name){
	static const struct{const char*name;uint32_t type;}aliases[]={
		{"BOOTSECTOR",0x10300008},{"OSLOADER",0x10200003},
		{"RESUME",0x10200004},{"MEMDIAG",0x10200005},
		{"NTLDR",0x10300006},{"SETUPLDR",0x10300007},
		{"FWBOOTMGR",0x10100001},{"BOOTMGR",0x10100002},
		{"STARTUP",0x10400009},{"BOOTAPP",0x1020000a},
		{"DEVICE",0x30000000},{0,0},
	};
	if(!name)return NULL;
	for(size_t i=0;aliases[i].name;i++)
		if(!strcasecmp(name,aliases[i].name))
			return bcd_object_type_find(aliases[i].type);
	for(size_t i=0;bcd_object_types[i].name;i++)
		if(!strcasecmp(name,bcd_object_types[i].name))
			return &bcd_object_types[i];
	return NULL;
}

const bcd_element_type_entry*bcd_element_type_find_name(const char*name){
	static const struct{const char*name;uint32_t type;}aliases[]={
		{"device",0x11000001},{"path",0x12000002},
		{"description",0x12000004},{"osdevice",0x21000001},
		{"systemroot",0x22000002},{0,0},
	};
	if(!name)return NULL;
	for(size_t i=0;aliases[i].name;i++)
		if(!strcasecmp(name,aliases[i].name))
			return bcd_element_type_find(aliases[i].type);
	for(size_t table=0;table<sizeof(element_tables)/sizeof(element_tables[0]);table++)
		for(const bcd_element_type_entry*entry=element_tables[table].entries;entry->name;entry++)
			if(!strcasecmp(name,entry->name))return entry;
	return NULL;
}

const char*bcd_guid_name(const bcd_guid*guid){
	const bcd_guid_entry*entry=bcd_guid_find_value(guid);
	return entry?entry->name:NULL;
}

const bcd_element_type_entry*bcd_element_type_for_object(uint32_t object,const char*name){
	const bcd_element_type_entry*alias=bcd_element_type_find_name(name);
	if(!alias)return NULL;
	for(size_t table=0;table<sizeof(element_tables)/sizeof(element_tables[0]);table++){
		bool allowed=!element_tables[table].objects[0];
		for(size_t index=0;index<4;index++)
			if(element_tables[table].objects[index]==object)allowed=true;
		if(!allowed)continue;
		for(const bcd_element_type_entry*entry=element_tables[table].entries;entry->name;entry++)
			if(!strcasecmp(alias->name,entry->name))return entry;
	}
	return NULL;
}

const bcd_element_type_entry*bcd_element_type_for_value(uint32_t object,uint32_t type){
	for(size_t table=0;table<sizeof(element_tables)/sizeof(element_tables[0]);table++){
		bool allowed=!element_tables[table].objects[0];
		for(size_t index=0;index<4;index++)
			if(element_tables[table].objects[index]==object)allowed=true;
		if(!allowed)continue;
		for(const bcd_element_type_entry*entry=element_tables[table].entries;entry->name;entry++)
			if(entry->type==type)return entry;
	}
	return NULL;
}

bool bcd_object_type_parse(const char*name,uint32_t*type){
	const bcd_object_type_entry*entry=bcd_object_type_find_name(name);
	if(!entry||!type)return false;
	*type=entry->type;
	return true;
}

bool bcd_element_type_parse(const char*name,uint32_t*type){
	const bcd_element_type_entry*entry=bcd_element_type_find_name(name);
	if(!entry||!type)return false;
	*type=entry->type;
	return true;
}

bool bcd_guid_generate(bcd_guid*guid){
	if(!guid||getrandom(guid->bytes,sizeof(guid->bytes),0)!=sizeof(guid->bytes))
		return false;
	guid->bytes[6]=(guid->bytes[6]&0x0f)|0x40;
	guid->bytes[8]=(guid->bytes[8]&0x3f)|0x80;
	return true;
}
