import traceback
import gdb


class ShowBacktraceARM64Command(gdb.Command):
	"""Show stack backtrace base on a frame pointer"""
	def __init__(self):
		self.frame_t = gdb.lookup_type("stack_frame")
		self.frame_p = self.frame_t.pointer()
		super(ShowBacktraceARM64Command, self).__init__(
			"show-backtrace",
			gdb.COMMAND_SUPPORT,
			gdb.COMPLETE_NONE,
			True
		)

	def invoke(self, arg, from_tty):
		argv = gdb.string_to_argv(arg)
		frame = gdb.selected_frame()
		if not from_tty:
			return 1
		if len(argv) > 1:
			print("Usage: show-backtrace [FRAME-POINTER]")
			return 1
		if frame.architecture().name() != "aarch64":
			raise Exception("not arm64")
		try:
			if len(argv) >= 2:
				fp = int(gdb.parse_and_eval(argv[1]))
				pc = 0
				lr = 0
			else:
				fp = frame.read_register("x29")
				pc = frame.read_register("pc")
				lr = frame.read_register("lr")
			i = 0
			if pc:
				print("#%d(PC): %s" % (i, gdb.format_address(pc)))
				i += 1
			if lr:
				print("#%d(LR): %s" % (i, gdb.format_address(lr-4)))
				i += 1
			while fp != 0:
				cur = gdb.Value(fp).cast(self.frame_p)
				print("#%d(FP): %s" % (i, gdb.format_address(cur["addr"]["val"]-4)))
				fp = cur["next"]["val"]
				i += 1
		except Exception as e:
			traceback.print_exception(e)
		return 0
