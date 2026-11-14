-- The Telegram Bot window: the contacts on the left, the chat on the right.
--
-- The bot fetches the updates when it starts and answers the newest
-- message, so the window shows something before anyone touches it. The
-- buttons do the same work on demand.

local CONTACTS = 4

local contacts = {}
local messages = {}
local selected = 0
local sent = 0

local function call(name, ...)
	local ok, answer = pcall(sys.call, name, ...)
	if not ok then return nil end
	return answer
end

local function set_text(name, text)
	local handle = call("ui.find", name)
	if not handle then return end
	call("ui.text", handle, text)
end

local function get_text(name)
	local handle = call("ui.find", name)
	if not handle then return nil end
	local text = call("ui.text", handle)
	if type(text) ~= "string" then return nil end
	return text
end

local function save_status(text)
	call("conf.set", "status", text)
end

local function selected_contact()
	for index = 1, #contacts do
		if contacts[index].id == selected then return contacts[index] end
	end
	return nil
end

local function chat_lines()
	local lines = {}
	for index = 1, #messages do
		local message = messages[index]
		if message.chat == selected then
			if message.mine then
				lines[#lines + 1] = message.text .. " (sent)"
			else
				lines[#lines + 1] = message.text
			end
		end
	end
	if #lines == 0 then return "no messages" end
	return table.concat(lines, "\n")
end

local function show_chat()
	local contact = selected_contact()
	if contact then
		set_text("chat-title", contact.name)
	else
		set_text("chat-title", "Telegram Bot")
	end
	set_text("chat-body", chat_lines())
end

local function show_contacts()
	for index = 1, CONTACTS do
		local contact = contacts[index]
		if contact then
			set_text("contact-" .. index .. "-text", contact.name)
		else
			set_text("contact-" .. index .. "-text", "-")
		end
	end
end

-- Fetches the updates and shows them. The answer comes from the network,
-- so it is read through the bounded reader and nothing else is taken from
-- it.
local function refresh(answer)
	local config, message = telegram.config()
	if not config then
		set_text("contacts-state", message)
		save_status("error=" .. message)
		return false
	end
	if not telegram.guard(config) then
		set_text("contacts-state", "the sandbox let a malformed header through")
		save_status("error=guard")
		return false
	end
	local updates, failure = telegram.get_updates(config)
	if not updates then
		set_text("contacts-state", failure)
		save_status("error=" .. failure)
		return false
	end
	local found, list = telegram.collect(updates)
	contacts = found
	messages = list
	if #contacts > 0 and selected == 0 then selected = contacts[1].id end
	show_contacts()
	show_chat()
	if answer and #messages > 0 then
		local last = messages[#messages]
		local reply, failure = telegram.send_message(config, last.chat, "ack")
		if reply then
			last.mine = true
			sent = sent + 1
			show_chat()
		else
			set_text("contacts-state", failure)
		end
	end
	set_text("contacts-state", "status " .. tostring(telegram.last_status))
	local status = "updates=" .. tostring(#messages)
	status = status .. " contacts=" .. tostring(#contacts)
	status = status .. " selected=" .. tostring(selected)
	status = status .. " sent=" .. tostring(sent)
	status = status .. " status=" .. tostring(telegram.last_status)
	status = status .. " guard=ok"
	save_status(status)
	return true
end

local function send()
	local config, message = telegram.config()
	if not config then
		set_text("contacts-state", message)
		return
	end
	if selected == 0 then
		set_text("contacts-state", "no contact")
		return
	end
	local text = get_text("chat-input")
	if not text or text == "" then text = "hello bot" end
	local reply, failure = telegram.send_message(config, selected, text)
	if not reply then
		set_text("contacts-state", failure)
		return
	end
	sent = sent + 1
	messages[#messages + 1] = {chat = selected, text = text, mine = true}
	show_chat()
	set_text("contacts-state", "status " .. tostring(telegram.last_status))
end

local function select(payload)
	if type(payload) ~= "table" then return end
	local target = payload["target"]
	if type(target) ~= "string" then return end
	local number = string.match(target, "^contact%-(%d+)$")
	if not number then return end
	local index = tonumber(number)
	local contact = contacts[index]
	if not contact then return end
	selected = contact.id
	show_chat()
end

-- The probe of the tests runs alone: it asks for the calls the sandbox
-- has to refuse and tells what came of every one of them. The test hands
-- it the ports of the mock servers.
local probe_ports = call("conf.get", "ports")
if type(probe_ports) == "table" then
	probe.run(probe_ports, save_status)
	return
end

call("ui.on", "select-contact", select)
call("ui.on", "send-message", send)
call("ui.on", "refresh", function() refresh(false) end)

refresh(true)
