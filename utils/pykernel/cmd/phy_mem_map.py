import gdb
import tabulate
import humanize
from ..lib.list import List


class PhysicalMemMapCommand(gdb.Command):
	"""Print physical memory list"""
	def __init__(self):
		super(PhysicalMemMapCommand, self).__init__(
			"phy-mem-map",
			gdb.COMMAND_SUPPORT,
			gdb.COMPLETE_NONE,
			True
		)

	@staticmethod
	def flags_to_str(flags):
		s = ""
		s += "R" if flags["readable"] else "-"
		s += "W" if flags["writable"] else "-"
		s += "X" if flags["executable"] else "-"
		s += "C" if not flags["uncached"] else "-"
		s += "E" if flags["exported"] else "-"
		s += "P" if flags["persistable"] else "-"
		s += "M" if flags["combinable"] else "-"
		s += "B" if not flags["unbuffered"] else "-"
		s += "S" if not flags["nonsecure"] else "-"
		s += "H" if not flags["nonshare"] else "-"
		s += "T" if flags["write_through"] else "-"
		return s

	def invoke(self, arg, from_tty):
		output = []
		total = 0
		v_l = List(gdb.parse_and_eval("phy_mem_maps")).first()
		entry_t = gdb.lookup_type('phy_memory_map_entry').pointer()
		type_t = gdb.types.make_enum_dict(gdb.lookup_type('enum mem_type'))
		while v_l and v_l.valid():
			entry = v_l.data(entry_t)
			item = entry["entry"]
			i_name = item["name"].string()
			i_type = str(item["type"])
			i_base = ("0x%x" % (item["base"]))
			i_end = ("0x%x" % (item["base"] + item["size"]))
			i_size_hex = ("0x%x" % (item["size"]))
			i_size_bytes = ("%d" % (item["size"]))
			i_size_readable = humanize.naturalsize(item["size"], binary=True, gnu=True)
			i_pages = ("%d" % (item["size"] / 0x1000))
			i_attrs = self.flags_to_str(item["flags"]["bits"])
			if i_type.startswith("MEM_"):
				i_type = i_type[4:].lower()
			output.append([
				i_name, i_type, i_base, i_end,
				i_size_hex, i_size_bytes, i_size_readable,
				i_pages, i_attrs
			])
			if item["type"] == type_t["MEM_AVAILABLE"] or item["type"] == type_t["MEM_HEAP"]:
				total += item["size"]
			v_l.add()
		t_size_hex = ("0x%x" % total)
		t_size_bytes = ("%d" % total)
		t_size_readable = humanize.naturalsize(total, binary=True, gnu=True)
		t_pages = ("%d" % (total / 0x1000))
		output.append(["Total", "-", "-", "-", t_size_hex, t_size_bytes, t_size_readable, t_pages, "-"])
		print("Physical memory map:")
		print(tabulate.tabulate(
			tabular_data=output,
			tablefmt="simple_outline",
			headers=["Name", "Type", "Base", "End", "Hex Size", "Bytes", "Size", "Pages", "Attribute"],
			colalign=["left", "left", "right", "right", "right", "right", "right", "right", "left"],
		))
		print("R: Readable,   W: Writable, X: Executable")
		print("C: Cached,     E: Exported, P: Persistable")
		print("M: Combinable, B: Buffered, T: Write Through")
		print("S: Secure,     H: Share")
