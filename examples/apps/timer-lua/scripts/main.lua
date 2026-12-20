-- AuxiliaryOS third-party Lua 5.4 demo app
local clock_lbl = sys.call('ui.find', 'clock')
local prog_bar = sys.call('ui.find', 'bar_prog')
local meta_lbl = sys.call('ui.find', 'meta')
local auto_sw = sys.call('ui.find', 'auto_repeat')

local info = sys.call('app.info')
local theme = sys.call('ui.theme')
local ticks = 0
local active_timer = nil

local ok, saved = pcall(function() return sys.call('conf.get', 'ticks') end)
if ok and type(saved) == 'number' and saved >= 0 then
  ticks = saved
end

local function refresh()
  local mins = ticks // 60
  local secs = ticks % 60
  sys.call('ui.text', clock_lbl, string.format('%02d:%02d', mins, secs))
  sys.call('ui.value', prog_bar, ticks % 11)
  sys.call('ui.text', meta_lbl,
    info.id .. ' · Lua (' .. theme .. ') · ticks=' .. tostring(ticks))
end

local function schedule_next()
  if active_timer then
    sys.call('timer.cancel', active_timer)
    active_timer = nil
  end
  active_timer = sys.call('timer.after', 1000, function()
    active_timer = nil
    ticks = ticks + 1
    pcall(function() sys.call('conf.set', 'ticks', ticks) end)
    refresh()
    if sys.call('ui.checked', auto_sw) and ticks < 10 then
      schedule_next()
    end
  end)
end

refresh()
schedule_next()

local on_start_sub = sys.call('ui.on', 'on_start', function()
  ticks = ticks + 1
  pcall(function() sys.call('conf.set', 'ticks', ticks) end)
  refresh()
  schedule_next()
  sys.call('ui.snackbar', 'Tick #' .. tostring(ticks), 2000)
end)

local on_reset_sub = sys.call('ui.on', 'on_reset', function()
  if active_timer then
    sys.call('timer.cancel', active_timer)
    active_timer = nil
  end
  ticks = 0
  pcall(function() sys.call('conf.set', 'ticks', ticks) end)
  refresh()
  sys.call('ui.snackbar', 'Timer reset', 2000)
end)

_G._demo_subs = {on_start_sub, on_reset_sub}
