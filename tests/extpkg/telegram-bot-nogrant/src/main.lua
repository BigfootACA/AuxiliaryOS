-- The package that asks for the network without a grant.
--
-- Its manifest asks for the network permission, but the system never
-- granted it, so the sandbox refuses every call that reaches the network
-- and the probe tells the error of every one of them.

local function save_status(text)
	pcall(sys.call, "conf.set", "status", text)
end

local ok, ports = pcall(sys.call, "conf.get", "ports")
if ok and type(ports) == "table" then
	probe.run(ports, save_status)
	return
end
save_status("error=no ports")
