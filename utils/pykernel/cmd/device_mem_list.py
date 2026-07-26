import gdb
from ..lib.list import List
from ..lib.device import Device


class DeviceMemListCommand(gdb.Command):
	"""Print device memory list"""
	def __init__(self):
		super(DeviceMemListCommand, self).__init__(
			"device-mem-list",
			gdb.COMMAND_SUPPORT,
			gdb.COMPLETE_NONE,
			True
		)

	def invoke(self, arg, from_tty):
		v_l = List(gdb.parse_and_eval("drv_devices"))
		while v_l and v_l.valid():
			dev = Device(v_l.data())
			dev.print("")
			res = dev["res"]
			while res != 0:
				print("  base 0x%012x real 0x%012x length 0x%012x" % (
					res["base"], res["real"], res["length"]
				))
				res = res["next"]
			v_l.add()
