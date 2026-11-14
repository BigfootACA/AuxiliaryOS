-- A bounded JSON reader and writer for the answers of the Telegram API.
--
-- The reader stops at a fixed input size, a fixed depth and a fixed string
-- size, so a hostile answer cannot take the sandbox down with it. The
-- writer only emits what the bot itself puts in it.

json = {}
json.null = {}
json.error = ""

local MAX_DEPTH = 32
local MAX_INPUT = 262144
local MAX_STRING = 65536

local ESCAPES = {
	['"'] = '\\"', ['\\'] = '\\\\', ['\b'] = '\\b', ['\f'] = '\\f',
	['\n'] = '\\n', ['\r'] = '\\r', ['\t'] = '\\t',
}

local function fail(message)
	json.error = message
	return nil
end

local function skip_space(text, at)
	while at <= #text do
		local code = string.byte(text, at)
		if code == 32 or code == 9 or code == 10 or code == 13 then
			at = at + 1
		else
			break
		end
	end
	return at
end

local function parse_string(text, at)
	local out = {}
	-- The size of the string is the size of what it holds, not the
	-- number of the pieces it was built from.
	local size = 0
	local function add(piece)
		size = size + #piece
		if size > MAX_STRING then return nil end
		out[#out + 1] = piece
		return true
	end
	-- The caller points at the opening quote, so step over it first.
	at = at + 1
	while true do
		local letter = text:sub(at, at)
		if letter == "" then return fail("unterminated string") end
		if letter == '"' then return table.concat(out), at + 1 end
		if letter == "\\" then
			local escape = text:sub(at + 1, at + 1)
			if escape == '"' or escape == "\\" or escape == "/" then
				if not add(escape) then return fail("string too long") end
				at = at + 2
			elseif escape == "b" then
				if not add("\b") then return fail("string too long") end
				at = at + 2
			elseif escape == "f" then
				if not add("\f") then return fail("string too long") end
				at = at + 2
			elseif escape == "n" then
				if not add("\n") then return fail("string too long") end
				at = at + 2
			elseif escape == "r" then
				if not add("\r") then return fail("string too long") end
				at = at + 2
			elseif escape == "t" then
				if not add("\t") then return fail("string too long") end
				at = at + 2
			elseif escape == "u" then
				local hex = text:sub(at + 2, at + 5)
				if not string.match(hex, "^%x%x%x%x$") then
					return fail("bad escape")
				end
				local code = tonumber(hex, 16)
				at = at + 6
				if code >= 0xD800 and code <= 0xDBFF then
					if text:sub(at, at + 1) ~= "\\u" then
						return fail("lone surrogate")
					end
					local low = text:sub(at + 2, at + 5)
					if not string.match(low, "^%x%x%x%x$") then
						return fail("bad escape")
					end
					local low_code = tonumber(low, 16)
					if low_code < 0xDC00 or low_code > 0xDFFF then
						return fail("bad surrogate")
					end
					code = 0x10000 + (code - 0xD800) * 0x400 + (low_code - 0xDC00)
					at = at + 6
				elseif code >= 0xDC00 and code <= 0xDFFF then
					return fail("lone surrogate")
				end
				local ok, letter = pcall(utf8.char, code)
				if not ok then return fail("bad code point") end
				if not add(letter) then return fail("string too long") end
			else
				return fail("bad escape")
			end
		elseif string.byte(letter) < 32 then
			return fail("control character in string")
		else
			if not add(letter) then return fail("string too long") end
			at = at + 1
		end
	end
end

local function parse_number(text, at)
	local stop = at
	while stop <= #text do
		local letter = text:sub(stop, stop)
		if (letter >= "0" and letter <= "9") or letter == "-" or letter == "+" or
		   letter == "." or letter == "e" or letter == "E" then
			stop = stop + 1
		else
			break
		end
	end
	local literal = text:sub(at, stop - 1)
	local value = tonumber(literal)
	if value == nil then return fail("bad number") end
	return value, stop
end

local parse_value

local function parse_array(text, at, depth)
	local out = {}
	at = skip_space(text, at + 1)
	if text:sub(at, at) == "]" then return out, at + 1 end
	while true do
		local item
		item, at = parse_value(text, at, depth + 1)
		if item == nil then return nil end
		out[#out + 1] = item
		at = skip_space(text, at)
		local letter = text:sub(at, at)
		if letter == "," then
			at = skip_space(text, at + 1)
		elseif letter == "]" then
			return out, at + 1
		else
			return fail("bad array")
		end
	end
end

local function parse_object(text, at, depth)
	local out = {}
	at = skip_space(text, at + 1)
	if text:sub(at, at) == "}" then return out, at + 1 end
	while true do
		if text:sub(at, at) ~= '"' then return fail("bad object key") end
		local key
		key, at = parse_string(text, at)
		if key == nil then return nil end
		at = skip_space(text, at)
		if text:sub(at, at) ~= ":" then return fail("missing colon") end
		local value
		value, at = parse_value(text, at + 1, depth + 1)
		if value == nil then return nil end
		out[key] = value
		at = skip_space(text, at)
		local letter = text:sub(at, at)
		if letter == "," then
			at = skip_space(text, at + 1)
		elseif letter == "}" then
			return out, at + 1
		else
			return fail("bad object")
		end
	end
end

parse_value = function(text, at, depth)
	if depth > MAX_DEPTH then return fail("too deep") end
	at = skip_space(text, at)
	local letter = text:sub(at, at)
	if letter == "{" then return parse_object(text, at, depth) end
	if letter == "[" then return parse_array(text, at, depth) end
	if letter == '"' then return parse_string(text, at) end
	if letter == "t" then
		if text:sub(at, at + 3) == "true" then return true, at + 4 end
		return fail("bad literal")
	end
	if letter == "f" then
		if text:sub(at, at + 4) == "false" then return false, at + 5 end
		return fail("bad literal")
	end
	if letter == "n" then
		if text:sub(at, at + 3) == "null" then return json.null, at + 4 end
		return fail("bad literal")
	end
	return parse_number(text, at)
end

function json.decode(text)
	if type(text) ~= "string" then return fail("not a string") end
	if #text > MAX_INPUT then return fail("answer too large") end
	json.error = ""
	local value, at = parse_value(text, 1, 1)
	if value == nil then return nil end
	if skip_space(text, at) <= #text then return fail("trailing data") end
	return value
end

function json.encode(value)
	if value == json.null then return "null" end
	local kind = type(value)
	if kind == "string" then
		local out = {'"'}
		for index = 1, #value do
			local letter = value:sub(index, index)
			local escape = ESCAPES[letter]
			if escape then
				out[#out + 1] = escape
			elseif string.byte(letter) < 32 then
				out[#out + 1] = string.format("\\u%04x", string.byte(letter))
			else
				out[#out + 1] = letter
			end
		end
		out[#out + 1] = '"'
		return table.concat(out)
	end
	if kind == "number" then
		if value % 1 == 0 then return string.format("%d", value) end
		return string.format("%g", value)
	end
	if kind == "boolean" then return tostring(value) end
	if kind ~= "table" then return "null" end
	local count = 0
	local array = true
	for key in pairs(value) do
		count = count + 1
		if type(key) ~= "number" then array = false end
	end
	if count == 0 then return "{}" end
	if array then
		local parts = {}
		for index = 1, count do
			parts[#parts + 1] = json.encode(value[index])
		end
		return "[" .. table.concat(parts, ",") .. "]"
	end
	local keys = {}
	for key in pairs(value) do keys[#keys + 1] = tostring(key) end
	table.sort(keys)
	local parts = {}
	for index = 1, #keys do
		local key = keys[index]
		parts[#parts + 1] = json.encode(key) .. ":" .. json.encode(value[key])
	end
	return "{" .. table.concat(parts, ",") .. "}"
end
