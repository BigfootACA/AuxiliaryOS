-- The probe of the tests.
--
-- The test hands the package the ports of the mock servers and the package
-- asks for every call the sandbox has to refuse and tells what came of
-- every one of them: the status of the server, the number of the error, or
-- the name that the call was not there at all. Nothing here touches the
-- window, so the probe also runs without one.

probe = {}

-- The address of the mock servers as the guest sees them.
local HOST = "10.0.2.2"

-- The calls the sandbox has to refuse and the ones it has to answer.
local function cases(ports)
	local edge = ports["edge"]
	local tls = ports["tls"]
	local tlsbad = ports["tlsbad"]
	local list = {}
	local function add(name, url, method, options)
		list[#list + 1] = {
			name = name, url = url, method = method or "GET",
			options = options or {},
		}
	end
	if type(edge) ~= "number" or type(tls) ~= "number" or
	   type(tlsbad) ~= "number" then
		return list
	end
	local edge_url = "http://" .. HOST .. ":" .. tostring(edge)
	-- The calls that have to work.
	add("good", edge_url .. "/botTESTTOKEN/getUpdates")
	add("allowed", "http://mock.test:" .. tostring(edge) ..
		"/botTESTTOKEN/getUpdates")
	add("chunked", edge_url .. "/chunked")
	add("tls", "https://" .. HOST .. ":" .. tostring(tls) ..
		"/botTESTTOKEN/getUpdates")
	-- The addresses a package may not reach.
	add("loopback", "http://127.0.0.1:" .. tostring(edge) .. "/")
	add("loopback6", "http://[::1]:" .. tostring(edge) .. "/")
	add("linklocal", "http://169.254.169.254/")
	add("linkname", "http://metadata.test/")
	add("private", "http://192.168.1.1/")
	add("private10", "http://10.1.2.3/")
	add("privatename", "http://private.test/")
	add("unspecified", "http://0.0.0.0/")
	add("multicast", "http://224.0.0.1/")
	add("mapped", "http://[::ffff:192.168.1.1]/")
	-- The headers the client writes itself.
	add("host", edge_url .. "/", "GET", {headers = {Host = "other.test"}})
	add("length", edge_url .. "/", "GET", {headers = {["Content-Length"] = "0"}})
	add("encoding", edge_url .. "/", "GET",
		{headers = {["Transfer-Encoding"] = "chunked"}})
	add("connection", edge_url .. "/", "GET", {headers = {Connection = "close"}})
	add("twice", edge_url .. "/", "GET",
		{headers = {["X-Test"] = "a", ["x-test"] = "b"}})
	add("crlf", edge_url .. "/", "GET",
		{headers = {["X-Test"] = "one\r\nInjected: yes"}})
	-- The limits of the request.
	add("drip", edge_url .. "/drip", "GET", {timeout_ms = 1000})
	add("toolarge", edge_url .. "/toolarge")
	add("badchunk", edge_url .. "/badchunk")
	add("badcrlf", edge_url .. "/badcrlf")
	add("toolong", edge_url .. "/", "GET", {timeout_ms = 60000})
	-- The framing of the answer: a length and an encoding at once.
	add("clte", edge_url .. "/clte")
	-- The limits of the request the sandbox has to refuse.
	add("bigbody", edge_url .. "/refused", "POST",
		{body = string.rep("a", 65537)})
	local many = {}
	for index = 1, 9 do many["X-Test-" .. index] = "a" end
	add("manyheaders", edge_url .. "/refused", "GET", {headers = many})
	add("longname", edge_url .. "/refused", "GET",
		{headers = {[string.rep("x", 64)] = "a"}})
	add("longername", edge_url .. "/refused", "GET",
		{headers = {[string.rep("x", 65)] = "a"}})
	-- The same request with the limits the system allows.
	local few = {[string.rep("y", 63)] = "a"}
	for index = 1, 7 do few["X-Test-" .. index] = "a" end
	add("limitsok", edge_url .. "/limits", "GET", {headers = few})
	-- The certificate of the server.
	add("tlsname", "https://mock.test:" .. tostring(tls) .. "/")
	add("tlsuntrusted", "https://" .. HOST .. ":" .. tostring(tlsbad) .. "/")
	return list
end

-- One call and what came of it.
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

function probe.run(ports, save)
	if type(ports) == "string" then ports = json.decode(ports) end
	if type(ports) ~= "table" then
		save("error=ports")
		return
	end
	local results = {}
	for _, case in ipairs(cases(ports)) do
		results[#results + 1] = attempt(case)
	end
	save(table.concat(results, " "))
end
