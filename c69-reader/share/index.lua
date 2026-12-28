-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Finds books, PDFs, comics and pictures for the dashboard's Shelf, and draws
-- their covers and titles with KOReader's own engines and fonts, so that every
-- format and script KOReader can show also works there. Started through
-- "c69-reader --index"; no screen or keys are used.
--
-- Output, in $C69_SHELF (all images are binary PGM, 8 bit):
--   index.tsv     line 1: c69-shelf 1 <busy|done>
--                 then:   kind percent pages id path title
--                 kind is book, pdf, comic or picture; percent is -1 for new;
--                 the last opened comes first, then books by title, then pictures by folder;
--                 pages is 0 if unknown, id is - until the file has been looked at
--   ID.cover.pgm  154x206, black and white only
--   ID.big.pgm    190x270, black and white only
--   ID.title.pgm  430x196, title and author for the big card
--   ID.name.pgm   686x34, title on one line
--   ID.meta       what was found, to skip the file next time
local here = arg[0]:match("^(.*)/[^/]*$") or "."
package.path = here .. "/?.lua;" .. package.path
io.stdout:setvbuf("line")
os.setlocale("C", "numeric")
require("setupkoenv")
G_defaults = require("luadefaults"):open()
local DataStorage = require("datastorage")
-- Read only: this may run while settings are being changed elsewhere.
G_reader_settings = require("luasettings"):open(DataStorage:getDataDir() .. "/settings.reader.lua")

package.preload["device"] = function()
    local Generic = require("device/generic/device")
    local function no() return false end
    local Device = Generic:extend{ model = "shelf", display_dpi = 160, hasKeys = no, hasColorScreen = no,
        isTouchDevice = no, hasEinkScreen = no, hasFrontlight = no, hasWifiToggle = no }
    Device.screen = require("ffi/framebuffer_dummy"):new{ device = Device, debug = function() end }
    -- KOReader wants something to read keys from: here there never are any.
    local none = setmetatable({}, { __index = function() return function() end end })
    Device.input = require("device/input"):new{ device = Device, input = none }
    Generic.init(Device)
    -- One "size" is one pixel.
    Device.screen.scaleBySize = function(_, px) return math.ceil(px) end
    Device.screen.isColorEnabled = function() return false end
    return Device
end

local Blitbuffer = require("ffi/blitbuffer")
local Device = require("device")
require("document/canvascontext"):init(Device)
local DocSettings = require("docsettings")
local DocumentRegistry = require("document/documentregistry")
local Font = require("ui/font")
local BookInfo = require("apps/filemanager/filemanagerbookinfo")
local RenderImage = require("ui/renderimage")
local TextBoxWidget = require("ui/widget/textboxwidget")
local TextWidget = require("ui/widget/textwidget")
local dump = require("dump")
local ffi = require("ffi")
local ffiutil = require("ffi/util")
local lfs = require("libs/libkoreader-lfs")
local md5 = require("ffi/sha2").md5

local out = os.getenv("C69_SHELF") or "/var/cache/c69-shelf"
os.execute("mkdir -p '" .. out:gsub("'", "'\\''") .. "'")
out = out .. "/"
local MAX_FILES, MAX_DEPTH = 3000, 8

local kinds = {}
for kind, exts in pairs{
    book = "epub mobi azw azw3 prc fb2 fbz docx doc rtf txt html htm xhtml chm pdb",
    pdf = "pdf djvu djv xps",
    comic = "cbz cbr cbt cb7",
    picture = "png jpg jpeg jfif gif webp tif tiff bmp svg",
} do
    for ext in exts:gmatch("%S+") do kinds[ext] = kind end
end

-- ---- finding files ----

local items = {}

local function scan(dir, depth)
    local ok, iter, state = pcall(lfs.dir, dir)
    if not ok then return end
    for name in iter, state do
        local path = dir .. "/" .. name
        if name:sub(1, 1) ~= "." and not name:find("[%c]") and #items < MAX_FILES then
            local kind = kinds[(name:match("%.(%w+)$") or ""):lower()]
            -- A link is not followed into a folder: it may lead back up here.
            local attr = lfs.symlinkattributes(path)
            if attr and attr.mode == "link" and lfs.attributes(path, "mode") == "file" then
                attr = lfs.attributes(path)
            end
            if attr and attr.mode == "directory" then
                if not name:match("%.sdr$") and depth < MAX_DEPTH then scan(path, depth + 1) end
            elseif attr and attr.mode == "file" and kind and attr.size > 0 then
                items[#items + 1] = { kind = kind, path = path, pages = 0, percent = -1, opened = 0,
                    title = name:gsub("%.%w+$", ""):gsub("_", " "),
                    key = md5(path .. "\n" .. attr.size .. "\n" .. attr.modification) }
            end
        end
    end
end

local seen = {}
for dir in ((os.getenv("C69_BOOKS") or "/root/Books") .. ":" .. (os.getenv("C69_SHELF_DIRS") or "/mnt/sd")):gmatch("[^:]+") do
    dir = ffiutil.realpath(dir)
    if dir and not seen[dir] then
        seen[dir] = true
        scan(dir, 1)
    end
end

-- ---- what is known already ----

local function load(path)
    local f = loadfile(path, "t", {})
    local ok, t = pcall(f or error)
    return ok and type(t) == "table" and t or nil
end

local opened = {}
for _, h in ipairs(load(DataStorage:getDataDir() .. "/history.lua") or {}) do
    if h.file and h.time then opened[ffiutil.realpath(h.file) or h.file] = h.time end
end
for _, it in ipairs(items) do
    -- Leafing through a folder of pictures must not shuffle it.
    it.opened = it.kind ~= "picture" and opened[ffiutil.realpath(it.path)] or 0
    if it.kind ~= "picture" and DocSettings:hasSidecarFile(it.path) then
        local s = DocSettings:open(it.path)
        local done = (s:readSetting("summary") or {}).status == "complete"
        local p = s:readSetting("percent_finished")
        it.doc_pages = s:readSetting("doc_pages")
        if done or p then it.percent = done and 100 or math.floor(p * 100 + 0.5) end
    end
    local meta = load(out .. it.key .. ".meta")
    if meta then
        it.id, it.pages, it.title = it.key, meta.pages, meta.title
    end
end
table.sort(items, function(a, b)
    if a.opened ~= b.opened then return a.opened > b.opened end
    -- Pictures come last and stay together by folder.
    local p, q = a.kind == "picture", b.kind == "picture"
    if p ~= q then return q end
    local x, y = (p and a.path or a.title):lower(), (q and b.path or b.title):lower()
    if x ~= y then return x < y end
    return a.path < b.path
end)

local function write(name, data)
    local f = assert(io.open(out .. name .. ".new", "wb"))
    assert(f:write(data))
    assert(f:close())
    assert(os.rename(out .. name .. ".new", out .. name))
end

local function writeIndex(state)
    local t = { "c69-shelf\t1\t" .. state }
    for _, it in ipairs(items) do
        t[#t + 1] = table.concat({ it.kind, it.percent, it.doc_pages or it.pages, it.id or "-", it.path,
            (it.title:gsub("%c", " ")) }, "\t")
    end
    write("index.tsv", table.concat(t, "\n") .. "\n")
end

-- ---- drawing ----

local bayer = {}
do
    local m = { { 0 } }
    while #m < 8 do
        local n, b = #m, {}
        for y = 1, 2 * n do
            b[y] = {}
            for x = 1, 2 * n do
                local q = (y > n and 2 or 0) + (x > n and 1 or 0)
                b[y][x] = 4 * m[(y - 1) % n + 1][(x - 1) % n + 1] + ({ [0] = 0, 2, 3, 1 })[q]
            end
        end
        m = b
    end
    for y = 0, 7 do for x = 0, 7 do bayer[y * 8 + x] = 32 + (m[y + 1][x + 1] + 0.5) * 3 end end
end

local function save(name, bb, dither)
    local w, h = bb:getWidth(), bb:getHeight()
    local buf = ffi.new("uint8_t[?]", w * h)
    for y = 0, h - 1 do
        for x = 0, w - 1 do
            local v = bb:getPixel(x, y):getColor8().a
            if dither then v = v >= bayer[y % 8 * 8 + x % 8] and 255 or 0 end
            buf[y * w + x] = v
        end
    end
    write(name, ("P5\n%d %d\n255\n"):format(w, h) .. ffi.string(buf, w * h))
end

local function canvas(w, h, color)
    local bb = Blitbuffer.new(w, h, Blitbuffer.TYPE_BB8)
    bb:fill(color or Blitbuffer.COLOR_WHITE)
    return bb
end

-- Wrapped text. Returns the height it took.
local function text(bb, str, font, size, x, y, w, h, inverse)
    local box = TextBoxWidget:new{ text = str, face = Font:getFace(font, size), width = w, height = h,
        height_adjust = true, height_overflow_show_ellipsis = true, auto_para_direction = true, line_height = 0.12,
        fgcolor = inverse and Blitbuffer.COLOR_WHITE or Blitbuffer.COLOR_BLACK,
        bgcolor = inverse and Blitbuffer.COLOR_BLACK or Blitbuffer.COLOR_WHITE }
    local used = math.min(h, #box.vertical_string_list * box.line_height_px)
    box:paintTo(bb, x, y)
    box:free()
    return used
end

local SERIF, SANS = "NotoSerif-Bold.ttf", "NotoSans-Regular.ttf"

-- For files without a cover: the title, on black or white.
local function plainCover(it, w, h)
    local dark = tonumber(it.key:sub(1, 2), 16) % 2 == 1
    local bb = canvas(w, h, dark and Blitbuffer.COLOR_BLACK)
    local pad, size = math.floor(w * 0.09), math.floor(w * 0.115)
    local used = text(bb, it.title, SERIF, size, pad, pad, w - 2 * pad, math.floor(h * 0.62), dark)
    if it.authors then
        text(bb, it.authors, SANS, math.floor(size * 0.8), pad, pad + used + 8, w - 2 * pad,
            math.floor(h * 0.24), dark)
    end
    return bb
end

local function drawCover(it, cover, name, w, h)
    local bb
    if cover then
        local cw, ch = cover:getWidth(), cover:getHeight()
        local f = math.max(w / cw, h / ch)
        local sw, sh = math.max(w, math.floor(cw * f + 0.5)), math.max(h, math.floor(ch * f + 0.5))
        -- Rather squeeze a book cover a little than cut off its title.
        if it.kind ~= "picture" and sw * sh < 1.2 * w * h then sw, sh = w, h end
        local scaled = RenderImage:scaleBlitBuffer(cover, sw, sh, false)
        bb = canvas(w, h)
        -- Pages keep their top, pictures their middle.
        local top = it.kind == "picture" and math.floor((sh - h) / 2) or 0
        bb:blitFrom(scaled, 0, 0, math.floor((sw - w) / 2), top, w, h)
        if scaled ~= cover then scaled:free() end
    else
        bb = plainCover(it, w, h)
    end
    bb:paintBorder(0, 0, w, h, 2, Blitbuffer.COLOR_BLACK)
    save(it.key .. name, bb, cover ~= nil)
    bb:free()
end

local function drawTexts(it)
    local bb = canvas(430, 196)
    local used = text(bb, it.title, SERIF, 37, 0, 0, 430, it.authors and 148 or 190)
    if it.authors then text(bb, it.authors, SANS, 24, 0, used + 8, 430, 36) end
    save(it.key .. ".title.pgm", bb)
    bb:free()
    bb = canvas(686, 34)
    local line = TextWidget:new{ text = it.authors and it.title .. ", " .. it.authors or it.title,
        face = Font:getFace("NotoSans-Bold.ttf", 23), max_width = 686 }
    line:paintTo(bb, 0, math.floor((34 - line:getSize().h) / 2))
    line:free()
    save(it.key .. ".name.pgm", bb)
    bb:free()
end

-- ---- looking into the files ----

local function look(it)
    local cover
    if DocumentRegistry:hasProvider(it.path) then
        local doc = DocumentRegistry:openDocument(it.path)
        if doc then
            local ok = not doc.loadDocument or doc:loadDocument(false)
            if ok then
                if it.kind ~= "picture" then
                    local props = BookInfo.extendProps(doc:getProps(), it.path)
                    if (props.title or "") ~= "" then it.title = props.title:gsub("%c", " ") end
                    if (props.authors or "") ~= "" then it.authors = props.authors:gsub("\n", ", ") end
                end
                it.pages = not doc.loadDocument and doc:getPageCount() or 0
                cover = BookInfo:getCoverImage(doc)
            end
            doc:close()
        end
    end
    return cover
end

local cre_ready
local function process(it)
    if it.kind == "book" and not cre_ready then
        -- Its own cache, so as not to push the books being read out of theirs.
        local tmp = out .. "cre"
        lfs.mkdir(tmp)
        require("document/credocument"):engineInit().initCache(tmp, 0, true, 20)
        cre_ready = true
    end
    -- A broken file can crash the engine. This note makes the next run, which
    -- the launcher starts at once, pass over it with a plain cover.
    local marker = out .. it.key .. ".trying"
    local cover
    if not lfs.attributes(marker) then
        assert(io.open(marker, "w")):close()
        local ok, res = pcall(look, it)
        if ok then cover = res else print("c69-shelf: " .. it.path .. ": " .. tostring(res)) end
    end
    local ok, err = pcall(drawCover, it, cover, ".cover.pgm", 154, 206)
    if ok then ok, err = pcall(drawCover, it, cover, ".big.pgm", 190, 270) end
    if not ok then
        print("c69-shelf: " .. it.path .. ": " .. tostring(err))
        drawCover(it, nil, ".cover.pgm", 154, 206)
        drawCover(it, nil, ".big.pgm", 190, 270)
    end
    if cover then cover:free() end
    drawTexts(it)
    write(it.key .. ".meta", "return " .. dump{ title = it.title, pages = it.pages })
    os.remove(marker)
    it.id = it.key
end

local todo = {}
for _, it in ipairs(items) do
    if not it.id then todo[#todo + 1] = it end
end
writeIndex(#todo > 0 and "busy" or "done")
local last = os.time()
for i, it in ipairs(todo) do
    process(it)
    if i % 16 == 0 then collectgarbage() end
    -- Often enough to watch it fill, rarely enough for an E-Ink panel.
    if os.time() - last >= 4 then
        writeIndex("busy")
        last = os.time()
    end
end
if #todo > 0 then writeIndex("done") end

-- Forget files that are gone. A card that is out keeps its covers for a while.
local known = {}
for _, it in ipairs(items) do known[it.key] = true end
for name in lfs.dir(out) do
    local key = name:match("^(%x+)%.%a")
    local when = key and not known[key] and lfs.attributes(out .. name, "modification")
    if when and os.time() - when > 60 * 86400 then os.remove(out .. name) end
end
print("c69-shelf: " .. #items .. " files, " .. #todo .. " new")
os.exit(0)
