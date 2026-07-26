import gdb
from ..lib.device import Device


class DeviceTreeCommand(gdb.Command):
	"""Print device tree"""
	def __init__(self):
		super(DeviceTreeCommand, self).__init__(
			"device-tree",
			gdb.COMMAND_SUPPORT,
			gdb.COMPLETE_NONE,
			True
		)

	def print_device_rec(self, dev, level):
		if level >= 32:
			raise Exception("too many level")
		dev.print("  " * level)
		v_l = dev.children()
		while v_l and v_l.valid():
			nd = Device(v_l.data())
			self.print_device_rec(nd, level + 1)
			v_l.add()

	def invoke(self, arg, from_tty):
		nd = gdb.parse_and_eval("drv_system")
		self.print_device_rec(Device(nd), 0)
