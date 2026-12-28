-- SPDX-License-Identifier: AGPL-3.0-or-later
-- When the dashboard's Shelf opens one file, the Shelf is where the person came
-- from. So leaving the file ends the reader instead of showing KOReader's own
-- list, and the page keys go on to the next picture in the folder. Only
-- wrapped when a file was given: started without one, KOReader is as always.
local M = {}

local function wrap(module, change)
    package.preload[module] = function()
        local path = assert(package.searchpath(module, package.path))
        local class = assert(loadfile(path))(module)
        change(class)
        return class
    end
end

local pictures = {}
for ext in ("png jpg jpeg jfif gif webp tif tiff bmp svg"):gmatch("%S+") do pictures[ext] = true end

function M.isPicture(file)
    return file and pictures[(file:match("%.(%w+)$") or ""):lower()]
end

local isPicture = M.isPicture

-- In the order in which the Shelf shows them.
local function neighbour(file, by)
    local lfs = require("libs/libkoreader-lfs")
    local dir, name = file:match("^(.*)/([^/]+)$")
    local names, at = {}, nil
    for f in lfs.dir(dir) do
        if f:sub(1, 1) ~= "." and isPicture(f)
                and lfs.attributes(dir .. "/" .. f, "mode") == "file" then
            names[#names + 1] = f
        end
    end
    table.sort(names, function(a, b)
        local x, y = a:lower(), b:lower()
        if x ~= y then return x < y end
        return a < b
    end)
    for i, f in ipairs(names) do if f == name then at = i end end
    local other = at and names[at + by]
    return other and dir .. "/" .. other
end

local function openNeighbour(ui, by)
    local UIManager = require("ui/uimanager")
    local file = neighbour(ui.document.file, by)
    if file then
        -- Not from within the document that this closes.
        UIManager:nextTick(function() ui:switchDocument(file, true) end)
    else
        UIManager:show(require("ui/widget/infomessage"):new{
            text = by > 0 and "This is the last picture in the folder." or "This is the first picture in the folder.",
            timeout = 2,
        })
    end
end

function M.setup()
    wrap("apps/reader/readerui", function(ReaderUI)
        local onClose, showFileManager = ReaderUI.onClose, ReaderUI.showFileManager
        local closed
        function ReaderUI:onClose(...)
            closed = self.document and self.document.file or closed
            return onClose(self, ...)
        end
        function ReaderUI:showFileManager(file, ...)
            -- A folder means the person chose one from a menu.
            if file and file == closed then return require("ui/uimanager"):quit(0) end
            return showFileManager(self, file, ...)
        end
    end)
    wrap("apps/reader/modules/readerstatus", function(ReaderStatus)
        local onEndOfBook = ReaderStatus.onEndOfBook
        function ReaderStatus:onEndOfBook()
            if isPicture(self.document.file) then
                openNeighbour(self.ui, 1)
                return true
            end
            return onEndOfBook(self)
        end
    end)
    wrap("apps/reader/modules/readerpaging", function(ReaderPaging)
        local onGotoPageRel = ReaderPaging.onGotoPageRel
        function ReaderPaging:onGotoPageRel(diff, ...)
            local before = self.visible_area and self.visible_area:copy()
            local first = self.current_page == 1
            local ret = onGotoPageRel(self, diff, ...)
            if diff < 0 and first and isPicture(self.ui.document.file)
                    and before and self.visible_area == before then
                openNeighbour(self.ui, -1)
            end
            return ret
        end
    end)
end

return M
