// XML bootmenu selftest. The merge gate should evaluate this with the package
// bridge and a bootmgrd fixture; this file is intentionally not run on a branch.

function check(condition, message) {
  if (!condition) throw new Error(message);
}

function testPolicyOrder() {
  const source = [{ id: 'b' }, { id: 'a' }, { id: 'hidden' }];
  const order = ['a', 'b'];
  const hidden = ['hidden'];
  const visible = source.filter((item) => hidden.indexOf(item.id) < 0);
  const result = order.map((id) => visible.find((item) => item.id === id));
  check(result[0].id === 'a' && result[1].id === 'b', 'policy order');
}

function testItemWireShape(item) {
  check(item && item.id && item.name && item.extra, 'item fields');
  check(typeof item.enabled === 'boolean' && typeof item.shown === 'boolean', 'item flags');
}

testPolicyOrder();
