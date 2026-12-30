-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Drives all of KOReader with the three keys under the screen, with or without
-- a touch panel.
--
--                 in a book            everywhere else
--   page keys     turn the page        move to the previous / next item
--     held        keep turning         previous / next page of the list
--   centre        size panel (zoom.lua) select
--     held        font & layout panel  back    (a picture: close it)
--   both page     close the book       menu
local Event = require("ui/event")
local Key = require("device/key")

local KEY_PAGEUP, KEY_PAGEDOWN, KEY_BACK = 104, 109, 158
local HOLD_S = 0.5

local ACTIONS = {
    [KEY_PAGEUP] = {
        tap = { "Tab", { Shift = true } }, hold = { "RPgBack", {} }, keyboard_hold = { "Up", {} },
        other = KEY_PAGEDOWN,
    },
    [KEY_PAGEDOWN] = {
        tap = { "Tab", {} }, hold = { "RPgFwd", {} }, keyboard_hold = { "Down", {} },
        other = KEY_PAGEUP,
    },
    [KEY_BACK] = {
        tap = { "Press", {} }, hold = { "Back", {} },
        reader_hold = { "AA", {} },
    },
}

local Buttons = {}

local function press(action)
    return Event:new("KeyPress", Key:new(action[1], action[2]))
end

-- The stock Tab handler skips the start of a row when it wraps, which is fine
-- next to arrow keys but leaves items out of reach here. Walk in reading order.
local function patchFocusManager()
    local FocusManager = require("ui/widget/focusmanager")
    local function step(self, dir)
        if not self.layout then return false end
        local x, y = self.selected.x, self.selected.y
        local function widthOf(row)
            local w = 0
            for k in pairs(row) do
                if type(k) == "number" and k > w then w = k end
            end
            return w
        end
        while true do
            x = x + dir
            while x < 1 or x > (self.layout[y] and widthOf(self.layout[y]) or 0) do
                y = y + dir
                local row = self.layout[y]
                if not row then
                    -- Past the end: let the widget wrap, or turn its page.
                    return self:onFocusMove({ 0, dir })
                end
                x = dir > 0 and 1 or widthOf(row)
            end
            local item = self.layout[y][x]
            if item and not item.is_inactive then
                self:moveFocusTo(x, y)
                return true
            end
        end
    end
    function FocusManager:onFocusNext() return step(self, 1) end
    function FocusManager:onFocusPrevious() return step(self, -1) end
end

require("c69/wrap")("ui/widget/focusmanager", function(FocusManager)
    -- Mark the item the keys are on from the start, also when there is touch.
    FocusManager.FOCUS_ONLY_ON_NT = 0
end)

function Buttons:attach(input)
    local down = {}
    local UIManager
    local handler

    local function topWidget()
        return UIManager:getTopmostVisibleWidget() or {}
    end

    local function showPanel()
        local ui = topWidget()
        if ui.name == "ReaderUI" and ui.document then
            UIManager:nextTick(function() require("c69/zoom").showPanel(ui) end)
        end
    end

    local function handle(this, ev)
        local a = ACTIONS[ev.code]
        if not a then return self.original(this, ev) end
        if not UIManager then
            UIManager = require("ui/uimanager")
            patchFocusManager()
        end

        local state = down[ev.code]
        if ev.value == 1 then
            local top = topWidget()
            state = { reader = top.name == "ReaderUI" }
            down[ev.code] = state
            if a.other and state.reader then
                state.direct = true
                -- The first of the two turned a page, this one turns it back.
                if down[a.other] and down[a.other].direct then
                    UIManager:scheduleIn(0.1, function()
                        if topWidget().name == "ReaderUI" then
                            UIManager:broadcastEvent(Event:new("Home"))
                        end
                    end)
                end
                return self.original(this, ev)
            end
            local other = a.other and down[a.other]
            if other and not other.used and not other.direct then
                UIManager:unschedule(other.on_hold)
                other.used, state.used = true, true
                return press({ "Menu", {} })
            end
            state.on_hold = function()
                -- Asleep, or another app came to the front meanwhile.
                if this.handleKeyBoardEv ~= handler or down[ev.code] ~= state then return end
                state.used = true
                local action = a.hold
                if state.reader then
                    local doc = topWidget().document
                    if a.reader_hold and doc and require("c69/fromshelf").isPicture(doc.file) then
                        return UIManager:broadcastEvent(Event:new("Home"))
                    end
                    action = a.reader_hold
                elseif a.keyboard_hold and topWidget().name == "VirtualKeyboard" then
                    action = a.keyboard_hold
                end
                UIManager:handleInputEvent(press(action))
            end
            UIManager:scheduleIn(HOLD_S, state.on_hold)
        elseif not state then
            return -- Went down while we were not looking.
        elseif state.direct then
            if ev.value == 0 then down[ev.code] = nil end
            return self.original(this, ev)
        elseif ev.value == 0 then
            down[ev.code] = nil
            if state.used then return end
            UIManager:unschedule(state.on_hold)
            if state.reader then return showPanel() end
            return press(a.tap)
        end
    end

    handler = handle
    self.original = input.handleKeyBoardEv
    input.handleKeyBoardEv = handle
    self.reset = function() down = {} end
    -- While a file opens no keys get here, releases neither. Forget what was
    -- down, or the next key would count as the second of two.
    local inhibit = input.inhibitInput
    function input.inhibitInput(...)
        down = {}
        return inhibit(...)
    end
end

return Buttons
