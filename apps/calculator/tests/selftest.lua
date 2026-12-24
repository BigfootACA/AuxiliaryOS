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
check(press('clear', '1', 'divide', '0', 'equals') == 'Cannot divide by zero', 'a division by zero is an error')
