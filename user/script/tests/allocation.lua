local fired = false
local function bad() fired = true end
local function fail(name, ...)
    local args = {...}
    args[#args+1] = bad
    sys.call("test.wrap_fail")
    local ok = pcall(sys.call, name, table.unpack(args))
    assert(not ok)
end
fail("timer", 0)
fail("bus.subscribe", "/script-test", "Changed")
fail("bus.watch", "/script-test", "Value")
fail("bus.call_async", "/script-test", "Echo", 23)
assert(sys.call("test.wrap_count") == 4)
sys.call("bus.call", "/script-test", "Emit", sys.null)
sys.call("timer", 50, function()
    assert(not fired)
    sys.call("print", "script allocation: canceled unpublished operations")
end)
