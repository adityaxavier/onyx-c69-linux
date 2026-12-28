-- SPDX-License-Identifier: AGPL-3.0-or-later
-- KOReader device for the Onyx Boox C69HD on mainline Linux.
local Generic = require("device/generic/device")
local evdev = require("c69/evdev")
local ffi = require("ffi")
local logger = require("logger")
local C = ffi.C
require("ffi/linux_input_h")

local function yes() return true end
local function no() return false end

local KEY_PAGEUP, KEY_PAGEDOWN, KEY_BACK, KEY_POWER = 104, 109, 158, 116
local ABS_MT_POSITION_X, ABS_MT_POSITION_Y = 0x35, 0x36

local C69 = Generic:extend{
    model = "C69HD",
    display_dpi = 212, -- 758x1024 on 6"
    home_dir = os.getenv("C69_BOOKS"),
    hasKeys = yes,
    hasFrontlight = no,
    -- The daemon dithers, so it wants to be told which pages have images.
    canHWDither = yes,
    -- Wi-Fi belongs to the dashboard.
    hasWifiToggle = no,
    canPowerOff = yes,
    canReboot = yes,
    needsScreenRefreshAfterResume = no,
    -- Reader started from the dashboard: it comes back by itself on exit.
    hasExitOptions = yes,
}

function C69:init()
    self.screen = require("c69/framebuffer"):new{ device = self, debug = logger.dbg }
    self.powerd = require("c69/powerd"):new{ device = self }

    local buttons, touch = {}, nil
    for _, d in ipairs(evdev.list()) do
        if not touch and d.abs(ABS_MT_POSITION_X) and d.abs(ABS_MT_POSITION_Y) then
            touch = d
        elseif d.key(KEY_PAGEUP) or d.key(KEY_PAGEDOWN) or d.key(KEY_BACK) or d.key(KEY_POWER) then
            table.insert(buttons, d)
        end
    end

    self.isTouchDevice = touch and yes or no
    -- Without touch, everything has to be reachable by moving a focus around.
    self.hasDPad = touch and no or yes

    evdev.screen = self.screen
    self.input = require("device/input"):new{
        device = self,
        input = evdev,
        event_map = {
            [KEY_PAGEUP] = "RPgBack",
            [KEY_PAGEDOWN] = "RPgFwd",
            [KEY_BACK] = "Back",
            [KEY_POWER] = "Power",
            -- A USB keyboard, for testing.
            [1] = "Back", [28] = "Press", [103] = "Up", [105] = "Left", [106] = "Right",
            [108] = "Down", [139] = "Menu", [102] = "Home",
        },
    }
    for _, d in ipairs(buttons) do
        logger.info("c69: buttons on", d.path, d.name)
        if not evdev.open(d.path) then logger.warn("c69: cannot open", d.path) end
    end
    if touch then
        self:setupTouch(touch)
    else
        logger.info("c69: no touch panel, using the buttons for everything")
    end
    self.button_map = not touch and require("c69/buttons") or nil
    if self.button_map then self.button_map:attach(self.input) end

    self.screen.on_focus = function(focus)
        if focus then evdev.flush() end
        self.input:resetState()
        if self.button_map then self.button_map.reset() end
    end

    if G_reader_settings:hasNot("screensaver_type") then
        G_reader_settings:saveSetting("screensaver_type", "cover")
    end
    -- Start in the book list: the quickstart guide explains touch gestures.
    if G_reader_settings:hasNot("quickstart_shown_version") then
        G_reader_settings:saveSetting("quickstart_shown_version",
            require("version"):getNormalizedCurrentVersion())
    end
    Generic.init(self)
end

-- Axis order and direction depend on how the panel is mounted and on what the
-- device tree says. C69_TOUCH takes any of: swap mirror_x mirror_y
function C69:setupTouch(d)
    logger.info("c69: touch panel on", d.path, d.name)
    local fd = evdev.open(d.path)
    if not fd then return logger.warn("c69: cannot open", d.path) end
    local opts = os.getenv("C69_TOUCH") or ""
    local swap = opts:find("swap") ~= nil
    local w, h = self.screen:getWidth(), self.screen:getHeight()

    local function axis(code, size, mirror)
        local min, max = evdev.absRange(fd, code)
        if not min then min, max = 0, size - 1 end
        local scale = (size - 1) / (max - min)
        return function(v)
            v = math.floor((v - min) * scale + 0.5)
            return mirror and size - 1 - v or v
        end
    end
    local mirror_x, mirror_y = opts:find("mirror_x") ~= nil, opts:find("mirror_y") ~= nil
    local from_x = axis(ABS_MT_POSITION_X, swap and h or w, swap and mirror_y or not swap and mirror_x)
    local from_y = axis(ABS_MT_POSITION_Y, swap and w or h, swap and mirror_x or not swap and mirror_y)

    self.input:registerEventAdjustHook(function(_, ev)
        if ev.fd ~= fd or ev.type ~= C.EV_ABS then return end
        if ev.code == ABS_MT_POSITION_X then
            ev.value = from_x(ev.value)
            if swap then ev.code = ABS_MT_POSITION_Y end
        elseif ev.code == ABS_MT_POSITION_Y then
            ev.value = from_y(ev.value)
            if swap then ev.code = ABS_MT_POSITION_X end
        end
    end)
end

function C69:supportsScreensaver() return true end

function C69:UIManagerReady(UIManager)
    evdev.catchTerm(function()
        logger.info("c69: asked to stop, saving and closing")
        UIManager:broadcastEvent(require("ui/event"):new("Close"))
        UIManager:nextTick(function() UIManager:quit(0) end)
    end)
    self.screen.pageState = function()
        local stack = UIManager._window_stack
        for i = #stack, 1, -1 do
            local widget = stack[i].widget
            if widget.name == "ReaderUI" then
                return true, UIManager:getTopmostVisibleWidget() == widget
            elseif widget.covers_fullscreen then
                break
            end
        end
        return false, false
    end
end

function C69:setEventHandlers(UIManager)
    UIManager.event_handlers.Suspend = function() self:onPowerEvent("Suspend") end
    UIManager.event_handlers.Resume = function() self:onPowerEvent("Resume") end
    -- The PMIC cuts the power after about 8.7 s, so shut down well before.
    UIManager.event_handlers.PowerPress = function()
        UIManager:scheduleIn(3, UIManager.poweroff_action)
    end
    UIManager.event_handlers.PowerRelease = function()
        if UIManager._entered_poweroff_stage then return end
        UIManager:unschedule(UIManager.poweroff_action)
        if self.screen_saver_mode and not self.screen_saver_lock then
            UIManager.event_handlers.Resume()
        else
            UIManager.event_handlers.Suspend()
        end
    end
end

-- "Asleep" means: sleep screen shown, only the power key works, no refreshes.
-- c69-epdd then leaves the panel unpowered and the SoC idles by itself. Set
-- C69_SUSPEND_CMD once suspend to RAM is known to work on the device.
function C69:suspend()
    local cmd = os.getenv("C69_SUSPEND_CMD")
    if cmd and cmd ~= "" then os.execute(cmd) end
end

function C69:powerOff() os.execute("(sleep 1; poweroff) &") end
function C69:reboot() os.execute("(sleep 1; reboot) &") end

return C69
