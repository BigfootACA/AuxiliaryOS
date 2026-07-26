import traceback
import gdb


class VirtAddressLookupARM64Command(gdb.Command):
	"""Lookup Virtual Address on ARM64 Page Table"""
	def __init__(self):
		self.table_t = gdb.lookup_type("mmu_table")
		self.table_p = self.table_t.pointer()
		self.table_type = gdb.types.make_enum_dict(gdb.lookup_type("enum table_desc_type"))
		self.va_t = gdb.lookup_type("virt_addr_desc")
		super(VirtAddressLookupARM64Command, self).__init__(
			"va-lookup",
			gdb.COMMAND_SUPPORT,
			gdb.COMPLETE_NONE,
			True
		)

	def print_children_item(self, val, level, short, key):
		if key.startswith("resv") or key.startswith("RES"):
			return
		if short and val.type.code != gdb.TYPE_CODE_UNION:
			t = val[key].type
			if t.code == gdb.TYPE_CODE_TYPEDEF:
				t = t.strip_typedefs()
			if t.code == gdb.TYPE_CODE_BOOL and not val[key]:
				return
			if t.code == gdb.TYPE_CODE_INT and val[key] == 0:
				return
		if key:
			print(("  " * level) + key, end="")
		self.print_value(val[key], level, short, key)

	def print_children(self, val, level, short, key):
		t = val.type
		if t.code == gdb.TYPE_CODE_TYPEDEF:
			t = t.strip_typedefs()
		ak = (level == 0 or key)
		if ak:
			level += 1
			print(" =", end="")
			match t.code:
				case gdb.TYPE_CODE_STRUCT:
					print(" (struct)", end="")
				case gdb.TYPE_CODE_UNION:
					print(" (union)", end="")
			print(" {")
		for k in t.keys():
			self.print_children_item(val, level, short, k)
		if ak:
			level -= 1
			print(("  " * level) + "},")

	def print_value(self, val, level, short, key=None):
		if type(val) is not gdb.Value:
			val = gdb.Value(val)
		t = val.type
		if t.code == gdb.TYPE_CODE_TYPEDEF:
			t = t.strip_typedefs()
		match t.code:
			case gdb.TYPE_CODE_STRUCT:
				self.print_children(val, level, short, key)
			case gdb.TYPE_CODE_UNION:
				self.print_children(val, level, short, key)
			case gdb.TYPE_CODE_INT:
				print(" = %s / 0x%x," % (str(val), int(val)))
			case _: print(" = %s," % str(val))

	def lookup(self, va, ptr, level):
		if not ptr:
			raise Exception("invalid table ptr")
		index = va["l%d_index" % level]
		print("Level %d: Table 0x%x, Index %d" % (level, ptr, index), end="")
		table = gdb.Value(ptr).cast(self.table_p).dereference()
		item = table["entry"][index]
		print(" entry 0x%016x" % item["value"], end="")
		if not item["valid"]:
			if item["value"] != 0:
				self.print_value(item, 0, False)
			raise Exception("invalid level %d entry" % level)
		next_ptr = item["page"] * 0x1000
		if \
			(item["type"] == self.table_type["TABLE_DESC_BLOCK"] and level != 0) or \
			(item["type"] == self.table_type["TABLE_DESC_BLOCK_L3"] and level == 3):
			self.print_value(item["block"], 0, True)
			print("Found block 0x%x at Level %d" % (next_ptr, level))
			phy_offset = va["blk_off"]
			for i in range(level, 3):
				x = i + 1
				index = va["l%d_index" % x]
				block = 0x1000 << (3 - x) * 9
				phy_offset += index * block
			pa = next_ptr + phy_offset
			return pa
		if item["type"] == self.table_type["TABLE_DESC_TABLE"] and level != 3:
			self.print_value(item["table"], 0, True)
			return self.lookup(va, next_ptr, level + 1)
		self.print_value(item, 0, True)
		raise Exception("unknown level %d type" % level)

	def invoke(self, arg, from_tty):
		argv = gdb.string_to_argv(arg)
		frame = gdb.selected_frame()
		if not from_tty:
			return 1
		if len(argv) < 1 or len(argv) > 2:
			print("Usage: va-lookup <ADDRESS> [ROOT-TABLE]")
			return 1
		if frame.architecture().name() != "aarch64":
			raise Exception("not arm64")
		try:
			gdb.execute("maintenance packet Qqemu.PhyMemMode:1")
			addr = int(gdb.parse_and_eval(argv[0]))
			va = gdb.Value(addr).cast(self.va_t)
			print("Lookup Virtual address 0x%x" % addr, end="")
			self.print_value(va, 0, False)
			if len(argv) >= 2:
				l0n = int(gdb.parse_and_eval(argv[1]))
			else:
				ttbr = "TTBR%d_EL1" % va["ttbr_sel"]
				l0n = frame.read_register(ttbr)
				if not l0n:
					raise Exception(ttbr + " is not set")
			phy_addr = self.lookup(va, l0n, 0)
			print("Virtual 0x%x -> Physical 0x%x" % (va["pointer"], phy_addr))
		except Exception as e:
			print()
			traceback.print_exception(e)
		gdb.execute("maintenance packet Qqemu.PhyMemMode:0")
		return 0
