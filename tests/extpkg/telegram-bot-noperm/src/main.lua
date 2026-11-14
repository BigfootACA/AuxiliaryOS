-- The package without the network.
--
-- Its manifest does not ask for the network, so the sandbox refuses every
-- call that reaches it and the probe tells the error of every one of them.

local function save_status(text)
	pcall(sys.call, "conf.set", "status", text)
end

local ok, ports = pcall(sys.call, "conf.get", "ports")
if ok and type(ports) == "table" then
	probe.run(ports, save_status)
	return
end
save_status("error=no ports")
