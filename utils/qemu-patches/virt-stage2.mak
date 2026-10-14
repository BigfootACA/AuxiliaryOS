# QEMU v10.2.0: --without-default-devices --with-devices-aarch64=virt-stage2
CONFIG_ARM_VIRT=y
# ARM_VIRT selects ACPI_CXL; its table builder also needs the CXL host core.
CONFIG_PCIE_PORT=y
CONFIG_PXB=y
CONFIG_CXL=y
CONFIG_CXL_MEM_DEVICE=y
