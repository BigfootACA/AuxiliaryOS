-- SPDX-License-Identifier: LGPL-3.0-or-later
-- The view, style and script of the C calculator, as it ships them.

sys.import('/scripts/calculator.lua')

sys.call('ui.on', 'on_calculator_quit', function() ui.close() end)
for _, value in ipairs(app.args()) do
    if value == '--fullscreen' then sys.call('calc.fullscreen') end
end
