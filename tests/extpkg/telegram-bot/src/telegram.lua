-- The Telegram Bot API client.
--
-- Every call leaves the sandbox through net.http, the one way out of it,
-- and every answer is read by the bounded JSON reader.

telegram = {}
telegram.last_status = 0

local MAX_UPDATES = 64

local function call(name, ...)
	local ok, answer = pcall(sys.call, name, ...)
	if not ok then
		local message = "call failed"
		if type(answer) == "table" and type(answer.message) == "string" then
			message = answer.message
		end
		return nil, message
	end
	return answer
end

-- The token and the server address live in the package namespace, so the
-- user can change them without touching the package.
function telegram.config()
	local token = call("conf.get", "token")
	if not token or type(token) ~= "string" or token == "" then
	return nil, "no token"
	end
	local server = call("conf.get", "server")
	if not server or type(server) ~= "string" or server == "" then
	return nil, "no server"
	end
	return {token = token, server = server}
end

function telegram.request(config, method, path, body)
	local options = {}
	if body then
		options.headers = {["Content-Type"] = "application/json"}
		options.body = body
	end
	local answer, message = call("net.http", method, config.server .. path, options)
	if not answer then return nil, message end
	if type(answer) ~= "table" then return nil, "bad answer" end
	local status = answer["status"]
	if type(status) ~= "number" then return nil, "no status" end
	telegram.last_status = status
	local text = answer["body"]
	if type(text) ~= "string" then text = "" end
	return {status = status, body = text}
end

-- The sandbox must refuse a header that carries an end of line: a request
-- that went through would let whoever answers the server add a header of
-- its own. The package checks that once, before it trusts the network.
function telegram.guard(config)
	local options = {headers = {["X-Guard"] = "one\r\nInjected: yes"}}
	local ok = pcall(sys.call, "net.http", "GET",
		config.server .. "/bot" .. config.token .. "/getUpdates", options)
	return not ok
end

local function chat_name(chat)
	if type(chat) ~= "table" then return nil end
	if type(chat.title) == "string" and chat.title ~= "" then return chat.title end
	if type(chat.first_name) == "string" and chat.first_name ~= "" then
		return chat.first_name
	end
	if type(chat.username) == "string" and chat.username ~= "" then return chat.username end
	return nil
end

-- Reads the updates into contacts and messages. The answer comes from the
-- network, so every field is checked before it is used.
function telegram.collect(answer)
	local contacts = {}
	local messages = {}
	local result = answer["result"]
	if type(result) ~= "table" then return contacts, messages end
	for index = 1, #result do
		local update = result[index]
		if type(update) == "table" then
			local message = update["message"]
			if type(message) == "table" then
				local chat = message["chat"]
				local chat_id = nil
				if type(chat) == "table" then chat_id = chat["id"] end
				if type(chat_id) == "number" then
					local name = chat_name(chat)
					if not name then name = tostring(chat_id) end
					local known = false
					for other = 1, #contacts do
						if contacts[other].id == chat_id then known = true end
					end
					if not known and #contacts < 8 then
						contacts[#contacts + 1] = {id = chat_id, name = name}
					end
					local text = message["text"]
					if type(text) ~= "string" then text = message["caption"] end
					if type(text) ~= "string" then text = "" end
					if #messages < 64 then
						messages[#messages + 1] = {
							chat = chat_id, text = text, mine = false,
						}
					end
				end
			end
		end
		if index >= MAX_UPDATES then break end
	end
	return contacts, messages
end

function telegram.get_updates(config)
	local answer, message = telegram.request(config, "GET",
		"/bot" .. config.token .. "/getUpdates")
	if not answer then return nil, message end
	if answer.status < 200 or answer.status >= 300 then
		return nil, "status " .. answer.status
	end
	local decoded = json.decode(answer.body)
	if not decoded then return nil, json.error end
	if type(decoded) ~= "table" then return nil, "bad answer" end
	if decoded["ok"] == false then return nil, "not ok" end
	return decoded
end

function telegram.send_message(config, chat_id, text)
	local body = json.encode({chat_id = chat_id, text = text})
	local answer, message = telegram.request(config, "POST",
		"/bot" .. config.token .. "/sendMessage", body)
	if not answer then return nil, message end
	if answer.status < 200 or answer.status >= 300 then
		return nil, "status " .. answer.status
	end
	local decoded = json.decode(answer.body)
	if not decoded then return nil, json.error end
	if type(decoded) ~= "table" then return nil, "bad answer" end
	return decoded
end
