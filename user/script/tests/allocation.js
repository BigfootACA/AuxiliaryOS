let fired = false;
function bad() { fired = true; }
function fail(name, ...args) {
    sys.call("test.wrap_fail");
    let failed = false;
    try { sys.call(name, ...args, bad); } catch(e) { failed = true; }
    if (!failed) throw new Error("wrapper allocation succeeded");
}
fail("timer", 0);
fail("bus.subscribe", "/script-test", "Changed");
fail("bus.watch", "/script-test", "Value");
fail("bus.call_async", "/script-test", "Echo", 23);
if (sys.call("test.wrap_count") !== 4) throw new Error("allocation coverage");
sys.call("bus.call", "/script-test", "Emit", null);
sys.call("timer", 50, () => {
    if (fired) throw new Error("unpublished callback ran");
    sys.call("print", "script allocation: canceled unpublished operations");
});
