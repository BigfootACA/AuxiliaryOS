-- SPDX-License-Identifier: LGPL-3.0-or-later

local function press(...)
    for _, key in ipairs({ ... }) do
        click('key_' .. key)
        turn()
    end
    return sys.call('ui.text', sys.call('ui.find', 'display'))
end

check(press('2', 'add', '3', 'multiply', '4', 'equals') == '14', 'products come before sums')
check(press('clear', '7', 'multiply', '8', 'equals') == '56', 'the keys calculate')
check(press('clear', 'subtract', 'left', '1', 'decimal', '5', 'add', '0', 'decimal', '5', 'right',
    'multiply', '2', 'equals') == '-4', 'a sign takes a parenthesis')
check(press('clear', '1', 'divide', '0', 'equals') == 'Cannot divide by zero', 'a division by zero is an error')
press('clear')
for _ = 1, 20 do press('9') end
check(press('equals') == '1e+20', 'a number longer than an integer is rounded')
press('clear', '4', '2', '9', '4', '9', '6', '7', '2', '9', '6')
check(press('multiply', '4', '2', '9', '4', '9', '6', '7', '2', '9', '6', 'equals') == '1.84467440737e+19',
    'a product longer than an integer does not wrap')
press('clear')
for _ = 1, 310 do press('9') end
check(press('equals') == 'Result out of range', 'infinity is an error')
