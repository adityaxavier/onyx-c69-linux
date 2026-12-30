-- SPDX-License-Identifier: AGPL-3.0-or-later
-- KOReader opens everything with pages in one continuous strip, fitted to the
-- width. For pictures and comics that leaves a piece of the last page on the
-- screen after each turn, so those start with one whole page at a time.
-- Whatever is then chosen for a comic is kept.
local DocSettings = assert(loadfile(assert(package.searchpath("docsettings", package.path))))("docsettings")

local pictures = {}
for ext in ("png jpg jpeg jfif gif webp tif tiff bmp svg jp2 jxr pam pbm pgm pnm ppm cbz cbr cbt cb7"):gmatch("%S+") do
    pictures[ext] = true
end

function DocSettings.isPictures(file)
    local ext = type(file) == "string" and file:match("%.(%w+)$")
    return ext and pictures[ext:lower()]
end

local open = DocSettings.open
function DocSettings:open(file, ...)
    local settings = open(self, file, ...)
    local single = require("c69/fromshelf").isPicture(file)
    if single then settings:delSetting("zoom_mode") end -- Zoomed last time: whole again.
    if DocSettings.isPictures(file) and (single or settings:hasNot("kopt_page_scroll")) then
        settings:saveSetting("kopt_page_scroll", 0)
        settings:saveSetting("kopt_zoom_mode_genus", 4) -- page
        settings:saveSetting("kopt_zoom_mode_type", 2)  -- whole, not just width or height
    end
    return settings
end

return DocSettings
