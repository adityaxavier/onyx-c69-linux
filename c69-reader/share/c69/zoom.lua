-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Larger and smaller: the text of a book, the page of a PDF, comic or picture.
-- With the buttons through a small panel, with two fingers by pinching.
-- Zoom is counted from "the whole page fits the screen" = 1.
local wrap = require("c69/wrap")

local M = {}

local STEPS = { 1, 1.25, 1.5, 2, 2.5, 3, 4, 5, 6 }
local MAX = STEPS[#STEPS]
local MIN_TEXT, MAX_TEXT = 12, 72
local MIN_REFLOW, MAX_REFLOW = 0.3, 4

local Event, Geom, UIManager

local function clamp(v, min, max) return math.max(min, math.min(v, max)) end

-- "text" for books, "reflow" for a PDF whose text is laid out anew, or "page".
local function kind(ui)
    if ui.rolling then return "text" end
    return ui.document.configurable.text_wrap == 1 and "reflow" or "page"
end

--- Text -------------------------------------------------------------------

local function textSize(ui) return ui.document.configurable.font_size end

local function setTextSize(ui, size)
    if kind(ui) == "text" then
        size = clamp(math.floor(size * 2 + 0.5) / 2, MIN_TEXT, MAX_TEXT)
        if size ~= textSize(ui) then ui:handleEvent(Event:new("SetFontSize", size)) end
    else
        size = clamp(size, MIN_REFLOW, MAX_REFLOW)
        ui.document.configurable.font_size = size
        ui:handleEvent(Event:new("RedrawCurrentPage"))
        UIManager:setDirty(ui.dialog, "partial")
    end
end

local function stepText(ui, dir)
    local size = textSize(ui)
    if kind(ui) == "reflow" then return setTextSize(ui, size * 1.12 ^ dir) end
    setTextSize(ui, size + dir * (size + dir > 30 and 3 or 2))
end

--- Pages ------------------------------------------------------------------

local function wholePage(ui)
    local page = ui.document:getNativePageDimensions(ui.paging.current_page)
    local size = ui.zooming.dimen or ui.dimen
    local w, h = size.w, size.h
    local footer = ui.view.footer
    if ui.view.footer_visible and not footer.settings.reclaim_height then h = h - footer:getHeight() end
    return math.min(w / page.w, h / page.h)
end

local function zoomOf(ui) return ui.zooming.zoom / wholePage(ui) end

-- What was at `from` on the screen ends up at `to`. Without: the page's start.
local function setZoom(ui, zoom, from, to)
    local view, zooming = ui.view, ui.zooming
    local spot = from and view:screenToPageTransform(from)
    if view.page_scroll then
        if spot and spot.page ~= ui.paging.current_page then ui.paging:_gotoPage(spot.page) end
        ui:handleEvent(Event:new("SetScrollMode", false))
    end
    if zoom < 1.04 then return zooming:setZoomMode("page", true) end
    local target = math.min(zoom, MAX) * wholePage(ui)
    ui:handleEvent(Event:new("SetZoomMode", "manual"))
    -- KOReader counts from the width of the page, or of what is printed on it.
    local _, width = zooming:getZoom(ui.paging.current_page)
    ui:handleEvent(Event:new("SetZoomPan", { kopt_zoom_factor = target / width }))
    if spot then
        to = to or from
        view:PanningUpdate(
            math.floor(spot.x * zooming.zoom - (to.x - view.state.offset.x) - view.visible_area.x),
            math.floor(spot.y * zooming.zoom - (to.y - view.state.offset.y) - view.visible_area.y))
    end
end

local function middle(ui)
    local size = ui.zooming.dimen or ui.dimen
    return Geom:new{ x = math.floor(size.w / 2), y = math.floor(size.h / 2), w = 0, h = 0 }
end

local function stepZoom(ui, dir)
    local now, to = zoomOf(ui), nil
    if dir > 0 then
        for _, s in ipairs(STEPS) do
            if s > now * 1.04 then to = s break end
        end
    else
        for i = #STEPS, 1, -1 do
            if STEPS[i] < now * 0.96 then to = STEPS[i] break end
        end
    end
    if not to then return end
    -- A page is read from its start, a picture is looked at in the middle.
    local from_start = now < 1.04 and not require("c69/fromshelf").isPicture(ui.document.file)
    setZoom(ui, to, not from_start and middle(ui) or nil)
end

local function fitWidth(ui)
    -- As documents open: without the margins, one long strip. Pictures and
    -- comics page by page.
    local pictures = require("c69/docsettings").isPictures(ui.document.file)
    ui.zooming:setZoomMode(pictures and "pagewidth" or "contentwidth", true)
    if not pictures then
        ui.document.configurable.page_scroll = 1
        ui:handleEvent(Event:new("SetScrollMode", true))
    end
end

--- Fingers ----------------------------------------------------------------

local function onPinch(ui, ges)
    local ratio = ges.span / ges.start_span
    if kind(ui) == "page" then
        setZoom(ui, zoomOf(ui) * clamp(ratio, 0.2, 5), ges.pos, ges.end_pos)
    else
        setTextSize(ui, textSize(ui) * clamp(ratio, 0.6, 1.6))
    end
    return true
end

local function isZoomed(ui)
    local view = ui.view
    return kind(ui) == "page" and not view.page_scroll and view.page_area
        and (view.page_area.w > view.visible_area.w + 1 or view.page_area.h > view.visible_area.h + 1)
end

-- Drags a zoomed page. False when it is at its edge already.
local function drag(ui, dx, dy)
    local view = ui.view
    local x, y = view.visible_area.x, view.visible_area.y
    view:PanningUpdate(math.floor(-dx), math.floor(-dy))
    return view.visible_area.x ~= x or view.visible_area.y ~= y
end

local function registerTouch(ui)
    local all = { ratio_x = 0, ratio_y = 0, ratio_w = 1, ratio_h = 1 }
    -- From the upper and lower edge, up and down are for KOReader's menus.
    local function forMenus(start, dx, dy)
        local h = ui.dimen.h
        return math.abs(dy) > math.abs(dx) and (start.y < h / 8 or start.y > h * 7 / 8)
    end
    local dragged
    local function release()
        local by = dragged
        dragged = nil
        if not by then return false end
        drag(ui, by.x, by.y)
        return true
    end
    if require("c69/fromshelf").isPicture(ui.document.file) then
        -- Nothing to select here: a finger that starts slowly drags as well.
        ui:registerTouchZones({
            { id = "c69_hold", ges = "hold", screen_zone = all, overrides = { "readerhighlight_hold" },
              handler = function() return true end },
            { id = "c69_hold_pan", ges = "hold_pan", screen_zone = all, overrides = { "readerhighlight_hold_pan" },
              handler = function(ges)
                  dragged = ges.relative
                  return true
              end },
            { id = "c69_hold_release", ges = "hold_release", screen_zone = all, overrides = { "readerhighlight_hold_release" },
              handler = function()
                  release()
                  return true
              end },
        })
    end
    ui:registerTouchZones({
        { id = "c69_spread", ges = "spread", screen_zone = all, overrides = { "spread_gesture" },
          handler = function(ges) return onPinch(ui, ges) end },
        { id = "c69_pinch", ges = "pinch", screen_zone = all, overrides = { "pinch_gesture" },
          handler = function(ges) return onPinch(ui, ges) end },
        -- The page moves when the finger lifts: the screen could not follow it.
        { id = "c69_pan", ges = "pan", screen_zone = all, overrides = { "paging_pan" },
          handler = function(ges)
              dragged = isZoomed(ui) and not forMenus(ges.start_pos, ges.relative.x, ges.relative.y)
                  and ges.relative or nil
              return dragged ~= nil
          end },
        { id = "c69_pan_release", ges = "pan_release", screen_zone = all, overrides = { "paging_pan_release" },
          handler = release },
        { id = "c69_swipe", ges = "swipe", screen_zone = all,
          overrides = { "paging_swipe", "short_diagonal_swipe" },
          handler = function(ges)
              dragged = nil
              local dx, dy = ges.end_pos.x - ges.pos.x, ges.end_pos.y - ges.pos.y
              if not isZoomed(ui) or forMenus(ges.pos, dx, dy) then return false end
              if drag(ui, dx, dy) or math.abs(dy) > math.abs(dx) then return true end
              -- At the edge a swipe turns the page, as without zoom. From the
              -- page's end or start, or KOReader would go to the next strip.
              local far = (dx < 0) ~= (ui.view.inverse_reading_order or false) and 1e6 or -1e6
              ui.view:PanningUpdate(far, far)
              return false
          end },
    })
end

--- Panel for the buttons --------------------------------------------------

function M.showPanel(ui)
    local ButtonDialog = require("ui/widget/buttondialog")
    local BottomContainer = require("ui/widget/container/bottomcontainer")
    local Screen = require("device").screen
    local page = kind(ui) == "page"
    local panel

    local function label()
        if page then return ("%d %%"):format(math.floor(zoomOf(ui) * 100 + 0.5)) end
        if kind(ui) == "reflow" then return ("Size %.1f"):format(textSize(ui)) end
        return ("Size %g"):format(textSize(ui))
    end
    -- Stays open, so that one can press again.
    local function change(f)
        return function()
            f()
            local button = panel:getButtonById("size")
            button:setText(label(), button.width)
            UIManager:setDirty(ui.dialog, "partial")
            UIManager:setDirty(panel, "ui")
        end
    end
    local function leave(f)
        return function()
            UIManager:close(panel)
            f()
        end
    end
    local normal = page and function() setZoom(ui, 1) end
        or function()
            setTextSize(ui, kind(ui) == "text" and G_reader_settings:readSetting("copt_font_size")
                or G_defaults:readSetting(kind(ui) == "text" and "DCREREADER_CONFIG_DEFAULT_FONT_SIZE"
                    or "DKOPTREADER_CONFIG_FONT_SIZE"))
        end
    local step = page and stepZoom or stepText
    local contents = { text = "Contents", callback = leave(function() ui:handleEvent(Event:new("ShowToc")) end) }
    local layout = { text = "Font and layout", callback = leave(function() ui:handleEvent(Event:new("ShowConfigMenu")) end) }
    local more = { text = "Menu", callback = leave(function() ui.menu:onShowMenu() end) }
    local close = { text = "Close", callback = leave(function() UIManager:broadcastEvent(Event:new("Home")) end) }

    local buttons = { {
        { text = page and "Zoom in" or "Larger text", callback = change(function() step(ui, 1) end) },
        { id = "size", text = label(), callback = change(normal) },
        { text = page and "Zoom out" or "Smaller text", callback = change(function() step(ui, -1) end) },
    } }
    if page then
        table.insert(buttons, {
            { text = "Whole page", callback = change(normal) },
            { text = "Fit width", callback = change(function() fitWidth(ui) end) },
        })
    end
    table.insert(buttons, page and require("c69/fromshelf").isPicture(ui.document.file)
        and { more, close } or { contents, layout, more, close })

    panel = ButtonDialog:new{ name = "c69_panel", width = Screen:getWidth(), buttons = buttons }
    panel[1] = BottomContainer:new{ dimen = Screen:getSize(), panel.movable }
    UIManager:show(panel)
end

function M.setup()
    wrap("apps/reader/readerui", function(ReaderUI)
        Event, Geom, UIManager = require("ui/event"), require("ui/geometry"), require("ui/uimanager")
        local init = ReaderUI.init
        function ReaderUI:init(...)
            init(self, ...)
            if self.document and require("device"):isTouchDevice() then registerTouch(self) end
        end
    end)
end

return M
