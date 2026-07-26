import gdb
from ..lib.list import List
from ..lib.device import Device


class DeviceListCommand(gdb.Command):
	"""Print device List"""
	def __init__(self):
		super(DeviceListCommand, self).__init__(
			"device-list",
			gdb.COMMAND_SUPPORT,
			gdb.COMPLETE_NONE,
			True
		)

	def invoke(self, arg, from_tty):
		v_l = List(gdb.parse_and_eval("drv_devices"))
		while v_l and v_l.valid():
			dev = Device(v_l.data())
			dev.print("")
			v_l.add()
