import gdb


class List:
	list_p = gdb.lookup_type('list').pointer()

	def __init__(self, val):
		if not val or val == 0:
			self.list = None
		else:
			self.list = val.cast(self.list_p)

	def __add__(self, val):
		self.add(val)

	def __sub__(self, val):
		self.sub(val)

	def __setitem__(self, instance, value):
		if not self.list:
			return
		self.list[instance] = value

	def __getitem__(self, instance):
		if not self.list:
			return None
		return self.list[instance]

	def __str__(self):
		return str(self.list)

	def valid(self):
		if not self.list:
			return False
		if self.list == 0:
			return False
		return True

	def add(self, val=1):
		for i in range(val):
			if not self.list:
				return
			self.list = self.list["next"]

	def sub(self, val=1):
		for i in range(val):
			if not self.list:
				return
			self.list = self.list["prev"]

	def prev(self):
		if not self.list:
			return None
		return List(self.list["prev"])

	def next(self):
		if not self.list:
			return None
		return List(self.list["next"])

	def first(self):
		if not self.list:
			return None
		v_n = self
		v_l = v_n
		while v_n and v_n.valid():
			v_l = v_n
			v_n = v_l.prev()
		return v_l

	def last(self):
		if not self.list:
			return None
		v_n = self
		v_l = v_n
		while v_n and v_n.valid():
			v_l = v_n
			v_n = v_l.next()
		return v_l

	def data(self, data_type=None):
		if not self.list:
			return None
		val = self.list["data"]
		if not data_type:
			return val
		elif type(data_type) is gdb.Type:
			val_type = data_type
		elif type(data_type) is str:
			val_type = gdb.lookup_type(str)
		else:
			raise Exception("unknown data type")
		return val.cast(val_type)
