# SPDX-License-Identifier: LGPL-3.0-or-later
# Build the upstream EDK II application without modifying its sources.

[Defines]
  PLATFORM_NAME = AuxiliaryEfiHelloWorld
  PLATFORM_GUID = B19DCB84-553B-4833-A26C-558995258D18
  PLATFORM_VERSION = 0.1
  DSC_SPECIFICATION = 0x0001001B
  OUTPUT_DIRECTORY = $(EFI_BUILD_DIR)
  SUPPORTED_ARCHITECTURES = AARCH64
  BUILD_TARGETS = RELEASE
  SKUID_IDENTIFIER = DEFAULT

[LibraryClasses]
  BaseLib|MdePkg/Library/BaseLib/BaseLib.inf
  BaseMemoryLib|MdePkg/Library/BaseMemoryLib/BaseMemoryLib.inf
  DebugLib|MdePkg/Library/BaseDebugLibNull/BaseDebugLibNull.inf
  PcdLib|MdePkg/Library/BasePcdLibNull/BasePcdLibNull.inf
  PrintLib|MdePkg/Library/BasePrintLib/BasePrintLib.inf
  MemoryAllocationLib|MdePkg/Library/UefiMemoryAllocationLib/UefiMemoryAllocationLib.inf
  DevicePathLib|MdePkg/Library/UefiDevicePathLib/UefiDevicePathLib.inf
  UefiLib|MdePkg/Library/UefiLib/UefiLib.inf
  UefiBootServicesTableLib|MdePkg/Library/UefiBootServicesTableLib/UefiBootServicesTableLib.inf
  UefiRuntimeServicesTableLib|MdePkg/Library/UefiRuntimeServicesTableLib/UefiRuntimeServicesTableLib.inf
  UefiApplicationEntryPoint|MdePkg/Library/UefiApplicationEntryPoint/UefiApplicationEntryPoint.inf
  StackCheckLib|MdePkg/Library/StackCheckLibNull/StackCheckLibNull.inf
  NULL|MdePkg/Library/CompilerIntrinsicsLib/CompilerIntrinsicsLib.inf

[BuildOptions]
  GCC:*_*_AARCH64_DLINK_FLAGS = -z common-page-size=0x1000 -flto=8 -L$(EDK_TOOLS_PATH)/Bin/GccLto -Wl,-u,__stack_chk_guard,-u,__stack_chk_fail

[Components]
  MdeModulePkg/Application/HelloWorld/HelloWorld.inf
  MdePkg/Library/StackCheckLibNull/StackCheckLibNull.inf {
    <BuildOptions>
      GCC:*_*_AARCH64_CC_FLAGS = -flto
  }
