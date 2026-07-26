import gdb
from ..lib.list import List


class KernelLoggerCommand(gdb.Command):
	"""Read kernel log buffer"""
	def __init__(self):
		super(KernelLoggerCommand, self).__init__(
			"kernel-log",
			gdb.COMMAND_SUPPORT,
			gdb.COMPLETE_NONE,
			True
		)

	def invoke(self, arg, from_tty):
		v_l = List(gdb.parse_and_eval("log_items")).first()
		item = gdb.lookup_type('log_item')
		item_p = item.pointer()
		item_s = item.sizeof
		inf = gdb.inferiors()[0]
		while v_l and v_l.valid():
			log = v_l.data(item_p)
			str_len = log["length"] - item_s - 1
			val = inf.read_memory(log["string"].address, str_len)
			print("[%5u.%06u] %s" % (
				log["time"]["sec"], log["time"]["usec"],
				val.tobytes().decode("utf-8")
			))
			v_l.add()
