import gdb
from .list import List


class Device:
	def __init__(self, val):
		self.device = gdb.lookup_type('device')
		self.device_p = self.device.pointer()
		if not val or val == 0:
			self.dev = None
		else:
			self.dev = val.cast(self.device_p)

	def __setitem__(self, instance, value):
		if not self.dev:
			return
		self.dev[instance] = value

	def __getitem__(self, instance):
		if not self.dev:
			return None
		return self.dev[instance]

	def print(self, prefix):
		if not self.dev:
			return
		print("%s%s driver %s type %s status %s" % (
			prefix,
			self.dev["id"].string(),
			self.dev["driver"]["id"].string(),
			self.dev["driver"]["type"],
			self.dev["status"]
		))

	def children(self):
		if not self.dev:
			return None
		if "children" in self.device.keys():
			val = self.dev["children"]
		elif "resv1" in self.device.keys():
			val = self.dev["resv1"]
		else:
			raise Exception("unknown children")
		return List(val).first()
