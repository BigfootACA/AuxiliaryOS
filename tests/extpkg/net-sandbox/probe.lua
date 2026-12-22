-- SPDX-License-Identifier: LGPL-3.0-or-later
--
-- The probe of the package network sandbox.
--
-- The test hands the package the ports of its servers. The package makes
-- every call the sandbox has to answer or to refuse, and saves what came of
-- each: the status of the server, the number of the error, or that the call
-- was not there at all.

-- The address of the servers as the guest sees them.
local HOST = "10.0.2.2"

local function cases(ports)
	local edge = "http://" .. HOST .. ":" .. tostring(ports["edge"])
	local tls = ":" .. tostring(ports["tls"])
	local tlsbad = ":" .. tostring(ports["tlsbad"])
	local list = {}
	local function add(name, url, method, options)
		list[#list + 1] = {
			name = name, url = url, method = method or "GET",
			options = options or {},
		}
	end
	-- The calls that have to work.
	add("good", edge .. "/ok")
	add("allowed", "http://mock.test:" .. tostring(ports["edge"]) .. "/ok")
	add("chunked", edge .. "/chunked")
	add("post", edge .. "/post", "POST", {body = "sandbox body"})
	add("tls", "https://" .. HOST .. tls .. "/ok")
	-- The addresses a package may not reach.
	add("loopback", "http://127.0.0.1:" .. tostring(ports["edge"]) .. "/")
	add("loopback6", "http://[::1]:" .. tostring(ports["edge"]) .. "/")
	add("linklocal", "http://169.254.169.254/")
	add("linkname", "http://metadata.test/")
	add("private", "http://192.168.1.1/")
	add("private10", "http://10.1.2.3/")
	add("privatename", "http://private.test/")
	add("unspecified", "http://0.0.0.0/")
	add("multicast", "http://224.0.0.1/")
	add("mapped", "http://[::ffff:192.168.1.1]/")
	-- The headers the client writes itself.
	add("host", edge .. "/refused", "GET", {headers = {Host = "other.test"}})
	add("length", edge .. "/refused", "GET", {headers = {["Content-Length"] = "0"}})
	add("encoding", edge .. "/refused", "GET", {headers = {["Transfer-Encoding"] = "chunked"}})
	add("connection", edge .. "/refused", "GET", {headers = {Connection = "close"}})
	add("twice", edge .. "/refused", "GET", {headers = {["X-Test"] = "a", ["x-test"] = "b"}})
	add("crlf", edge .. "/refused", "GET", {headers = {["X-Test"] = "one\r\nInjected: yes"}})
	-- The time and the size of an answer, and its framing.
	add("drip", edge .. "/drip", "GET", {timeout_ms = 1000})
	add("toolarge", edge .. "/toolarge")
	add("badchunk", edge .. "/badchunk")
	add("badcrlf", edge .. "/badcrlf")
	add("clte", edge .. "/clte")
	-- The limits of a request, and one that just fits.
	add("toolong", edge .. "/refused", "GET", {timeout_ms = 60000})
	-- No headers is no reason to skip the options after them.
	add("noheaders", edge .. "/refused", "GET", {headers = {}, timeout_ms = 60000})
	add("bigbody", edge .. "/refused", "POST", {body = string.rep("a", 65537)})
	local many = {}
	for index = 1, 9 do many["X-Test-" .. index] = "a" end
	add("manyheaders", edge .. "/refused", "GET", {headers = many})
	add("longname", edge .. "/refused", "GET", {headers = {[string.rep("x", 64)] = "a"}})
	add("longername", edge .. "/refused", "GET", {headers = {[string.rep("x", 65)] = "a"}})
	local few = {[string.rep("y", 63)] = "a"}
	for index = 1, 7 do few["X-Test-" .. index] = "a" end
	add("limitsok", edge .. "/limits", "GET", {headers = few})
	-- The certificate of the server.
	add("tlsname", "https://mock.test" .. tls .. "/")
	add("tlsuntrusted", "https://" .. HOST .. tlsbad .. "/")
	return list
end

local function attempt(case)
	local ok, answer = pcall(sys.call, "net.http", case.method, case.url, case.options)
	if ok then
		local status = "?"
		if type(answer) == "table" and type(answer["status"]) == "number" then
			status = tostring(answer["status"])
		end
		return case.name .. "=status:" .. status
	end
	if type(answer) == "table" and type(answer.errno) == "number" then
		return case.name .. "=errno:" .. tostring(answer.errno)
	end
	return case.name .. "=none"
end

local results = {}
local ok, ports = pcall(sys.call, "conf.get", "ports")
if ok and type(ports) == "table" then
	for _, case in ipairs(cases(ports)) do
		results[#results + 1] = attempt(case)
	end
else
	results[1] = "error=ports"
end
pcall(sys.call, "conf.set", "status", table.concat(results, " "))
