import os
import sys

sys.path.insert(0, os.path.dirname(__file__))

from pykernel.cmd.kernel_log import KernelLoggerCommand
from pykernel.cmd.device_tree import DeviceTreeCommand
from pykernel.cmd.device_mem_list import DeviceMemListCommand
from pykernel.cmd.device_list import DeviceListCommand
from pykernel.cmd.phy_mem_map import PhysicalMemMapCommand
from pykernel.cmd.va_lookup import VirtAddressLookupARM64Command
from pykernel.cmd.show_backtrace import ShowBacktraceARM64Command


KernelLoggerCommand()
DeviceTreeCommand()
DeviceMemListCommand()
DeviceListCommand()
PhysicalMemMapCommand()
VirtAddressLookupARM64Command()
ShowBacktraceARM64Command()
