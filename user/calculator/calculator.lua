local display = sys.call('ui.find', 'display')
local history_label = sys.call('ui.find', 'history')
local expression = ''
local history_text = ''
local evaluated = false
local error_text = ''

local function render()
    local text = expression
    if error_text ~= '' then
        text = error_text
        sys.call('ui.class', display, 'result error')
    else
        if text == '' then text = '0' end
        sys.call('ui.class', display, 'result')
    end
    sys.call('ui.text', display, text)
    sys.call('ui.text', history_label, history_text)
end

local function parse_number(text, position)
    local start = position
    while position <= #text and string.sub(text, position, position):match('[0-9]') do
        position = position + 1
    end
    if position <= #text and string.sub(text, position, position) == '.' then
        position = position + 1
        while position <= #text and string.sub(text, position, position):match('[0-9]') do
            position = position + 1
        end
    end
    if start == position then error('number') end
    local number = tonumber(string.sub(text, start, position - 1))
    if not number then error('number') end
    -- An integer would wrap around.
    return number + 0.0, position
end

local function calculate(text)
    local position = 1
    local function spaces()
        while position <= #text and string.sub(text, position, position):match('%s') do
            position = position + 1
        end
    end
    local expression_value
    local function factor()
        spaces()
        local sign = 1
        local value
        if string.sub(text, position, position) == '-' then
            sign = -1
            position = position + 1
        elseif string.sub(text, position, position) == '+' then
            position = position + 1
        end
        spaces()
        if string.sub(text, position, position) == '(' then
            position = position + 1
            value = expression_value()
            spaces()
            if string.sub(text, position, position) ~= ')' then error('parenthesis') end
            position = position + 1
        else
            value, position = parse_number(text, position)
        end
        spaces()
        if string.sub(text, position, position) == '%' then
            value = value / 100
            position = position + 1
        end
        return sign * value
    end
    local function term()
        local value = factor()
        while true do
            spaces()
            local operator = string.sub(text, position, position)
            if operator ~= '*' and operator ~= '/' then return value end
            position = position + 1
            local right = factor()
            if operator == '/' and right == 0 then error('divide') end
            if operator == '*' then value = value * right else value = value / right end
        end
    end
    expression_value = function()
        local value = term()
        while true do
            spaces()
            local operator = string.sub(text, position, position)
            if operator ~= '+' and operator ~= '-' then return value end
            position = position + 1
            local right = term()
            if operator == '+' then value = value + right else value = value - right end
        end
    end
    local value = expression_value()
    spaces()
    if position <= #text then error('syntax') end
    -- Infinity less itself is not zero.
    if value - value ~= 0 then error('range') end
    return value
end

local function format_value(value)
    local text = string.format('%.12g', value)
    if text == '-0' then return '0' end
    return text
end

local function press(event)
    local key = event and event.user_data or ''
    if key == 'clear' then
        expression = ''
        history_text = ''
        evaluated = false
        error_text = ''
    elseif key == 'backspace' then
        expression = string.sub(expression, 1, #expression - 1)
        evaluated = false
        error_text = ''
    elseif key == 'sign' then
        if string.sub(expression, 1, 1) == '-' then
            expression = string.sub(expression, 2)
        else
            expression = '-' .. expression
        end
        evaluated = false
        error_text = ''
    elseif key == '=' then
        local ok, value = pcall(calculate, expression)
        if ok then
            history_text = expression .. ' ='
            expression = format_value(value)
            evaluated = true
            error_text = ''
        elseif tostring(value):match('divide') then
            error_text = 'Cannot divide by zero'
            evaluated = true
        elseif tostring(value):match('range') then
            error_text = 'Result out of range'
            evaluated = true
        else
            error_text = 'Invalid expression'
            evaluated = true
        end
	elseif key == 'percent' then
        expression = expression .. '%'
        evaluated = false
        error_text = ''
    elseif key == '.' then
        if evaluated then expression = '' end
        expression = expression .. '.'
        evaluated = false
        error_text = ''
    elseif key == '(' or key == ')' then
        if evaluated then expression = '' end
        expression = expression .. key
        evaluated = false
        error_text = ''
    elseif key:match('^[0-9]$') then
        if evaluated then expression = '' end
        expression = expression .. key
        evaluated = false
        error_text = ''
    elseif key == '+' or key == '-' or key == '*' or key == '/' then
        if evaluated then evaluated = false end
        expression = expression .. key
        error_text = ''
    end
    render()
end

sys.call('ui.on', 'key', press)
render()
