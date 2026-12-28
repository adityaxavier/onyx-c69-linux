-- SPDX-License-Identifier: AGPL-3.0-or-later
-- KOReader framebuffer on top of c69-epdd. Protocol: c69_epd.h, version 1.
local ffi = require("ffi")
local bit = require("bit")
local BB = require("ffi/blitbuffer")
local C = ffi.C
require("ffi/posix_h")

ffi.cdef[[
struct c69_msg {
    uint32_t type, mode, flags, marker;
    int32_t x, y, w, h;
    int32_t status;
    char path[92];
};
]]

local MSG_HELLO, MSG_UPDATE, MSG_DONE, MSG_FOCUS = 1, 2, 3, 4
local PROTO_VERSION = 1
local MODE_PARTIAL, MODE_FAST, MODE_FULL = 0, 1, 2
local NO_DITHER = 1
local GREY_SHARE = 0.0005 -- of the screen, about 400 pixels
local MSG_SIZE = ffi.sizeof("struct c69_msg")
local MSG_DONTWAIT, MSG_NOSIGNAL = 0x40, 0x4000
local MAP_FIXED = 0x10
local EAGAIN, EINTR = 11, 4
assert(MSG_SIZE == 128)

local fb = {
    sock = -1,
    data = nil,
    marker = 0,
    done = 0,
    has_focus = true,
    fb_bpp = 8,
}

local function mapFile(path, size, addr)
    local fd = C.open(path, bit.bor(C.O_RDWR, C.O_CLOEXEC))
    assert(fd >= 0, "cannot open framebuffer " .. path)
    local flags = addr and bit.bor(C.MAP_SHARED, MAP_FIXED) or C.MAP_SHARED
    local data = C.mmap(addr, size, bit.bor(C.PROT_READ, C.PROT_WRITE), flags, fd, 0)
    C.close(fd)
    assert(ffi.cast("intptr_t", data) ~= -1, "cannot map framebuffer " .. path)
    return data
end

local function connect()
    local path = os.getenv("C69_EPD_SOCK") or "/run/c69-epd/display.sock"
    local addr = ffi.new("struct sockaddr_un")
    addr.sun_family = C.AF_UNIX
    assert(#path < ffi.sizeof(addr.sun_path), "socket path too long")
    ffi.copy(addr.sun_path, path)
    local sock = C.socket(C.AF_UNIX, bit.bor(C.SOCK_SEQPACKET, C.SOCK_CLOEXEC), 0)
    assert(sock >= 0, "cannot create socket")
    if C.connect(sock, ffi.cast("const struct sockaddr *", addr), ffi.sizeof(addr)) ~= 0 then
        C.close(sock)
        return nil, "c69-epdd is not listening on " .. path
    end
    local msg = ffi.new("struct c69_msg")
    msg.type, msg.mode = MSG_HELLO, PROTO_VERSION
    C.send(sock, msg, MSG_SIZE, MSG_NOSIGNAL)
    local pfd = ffi.new("struct pollfd[1]")
    pfd[0].fd, pfd[0].events = sock, C.POLLIN
    if C.poll(pfd, 1, 5000) ~= 1 or C.recv(sock, msg, MSG_SIZE, 0) ~= MSG_SIZE
            or msg.type ~= MSG_HELLO then
        C.close(sock)
        return nil, "no valid HELLO from c69-epdd"
    end
    return sock, msg
end

function fb:init()
    local sock, hello = connect()
    if not sock then error(hello) end
    self.sock = sock
    self.width, self.height, self.stride = hello.w, hello.h, hello.x
    self.size = self.stride * self.height
    self.data = mapFile(ffi.string(hello.path), self.size)
    self.bb = BB.new(self.width, self.height, BB.TYPE_BB8, self.data, self.stride, self.stride)
    self.bb:fill(BB.COLOR_WHITE)
    fb.parent.init(self)
end

-- c69-epdd was restarted: attach again and map the new buffer over the old
-- address, so that self.bb and everything drawn so far stay valid.
function fb:reconnect()
    C.close(self.sock)
    self.sock = -1
    local sock, hello = connect()
    if not sock then return false end
    if hello.w ~= self.width or hello.h ~= self.height or hello.x ~= self.stride then
        C.close(sock)
        return false
    end
    local saved = ffi.new("uint8_t[?]", self.size)
    ffi.copy(saved, self.data, self.size)
    mapFile(ffi.string(hello.path), self.size, self.data)
    ffi.copy(self.data, saved, self.size)
    self.sock, self.done, self.has_focus = sock, self.marker, true
    return self:send(MODE_FULL, 0, 0, 0, self.width, self.height)
end

-- Handles whatever c69-epdd sent. Returns false once it is gone.
function fb:dispatch()
    local msg = ffi.new("struct c69_msg")
    while self.sock >= 0 do
        local n = tonumber(C.recv(self.sock, msg, MSG_SIZE, MSG_DONTWAIT))
        if n == MSG_SIZE then
            if msg.type == MSG_DONE then
                self.done = msg.marker
            elseif msg.type == MSG_FOCUS then
                local focus = msg.status == 1
                if focus ~= self.has_focus then
                    self.has_focus = focus
                    if self.on_focus then self.on_focus(focus) end
                end
            end
        elseif n < 0 and ffi.errno() == EAGAIN then
            return true
        elseif not (n < 0 and ffi.errno() == EINTR) then
            return false
        end
    end
    return false
end

function fb:send(mode, flags, x, y, w, h)
    self.marker = self.marker + 1
    local msg = ffi.new("struct c69_msg")
    msg.type, msg.mode, msg.flags, msg.marker = MSG_UPDATE, mode, flags, self.marker
    msg.x, msg.y, msg.w, msg.h = x, y, w, h
    return C.send(self.sock, msg, MSG_SIZE, MSG_NOSIGNAL) == MSG_SIZE
end

function fb:update(mode, flags, x, y, w, h)
    x, y, w, h = self.bb:getBoundedRect(x, y, w, h)
    x, y, w, h = self.bb:getPhysicalRect(x, y, w, h)
    if w <= 0 or h <= 0 then return end
    if not self:dispatch() or not self:send(mode, flags, x, y, w, h) then
        self:reconnect()
    end
end

-- Text is sharper with a plain threshold, but that loses pictures, highlights
-- and shaded boxes. KOReader only announces large images in reflowed books, so
-- look for grey areas ourselves. Smoothed letter edges are grey too, but thin:
-- only count pixels whose surroundings are grey as well.
function fb:hasGreyAreas()
    local p, stride = ffi.cast("uint8_t *", self.data), self.stride
    local hits, samples = 0, 0
    local function grey(v) return v > 24 and v < 248 end
    for y = 0, self.height - 5, 4 do
        local row = p + y * stride
        for x = 0, self.width - 5, 4 do
            samples = samples + 1
            if grey(row[x]) and grey(row[x + 2]) and grey(row[x + 4])
                    and grey(row[x + 2 * stride]) and grey(row[x + 4 * stride])
                    and grey(row[x + 4 * stride + 4]) then
                hits = hits + 1
            end
        end
    end
    return hits > samples * GREY_SHARE
end

-- Set by the device: is a book open in front, and is it without any menu or
-- message over it?
function fb.pageState() return false, false end

-- Books get the threshold unless there is something grey in them; d is
-- KOReader's own hint for that. The interface is always dithered: its disabled
-- entries are grey, and a threshold would erase them.
function fb:pageFlags(d)
    return not d and not self:hasGreyAreas() and NO_DITHER or 0
end

-- KOReader uses these two for content, also when a message is over the page.
function fb:refreshFullImp(x, y, w, h, d)
    self:update(MODE_FULL, self.pageState() and self:pageFlags(d) or 0, x, y, w, h)
end
function fb:refreshPartialImp(x, y, w, h, d)
    self:update(MODE_PARTIAL, self.pageState() and self:pageFlags(d) or 0, x, y, w, h)
end

-- And the rest for the interface, which includes uncovering a part of a page.
function fb:uiFlags()
    local _, bare = self.pageState()
    return bare and self:pageFlags() or 0
end

-- FULL flashes the whole panel, so small "flashing" updates (a closing dialog)
-- are sent as PARTIAL.
function fb:flash(x, y, w, h)
    local mode = w * h * 2 >= self.width * self.height and MODE_FULL or MODE_PARTIAL
    self:update(mode, self:uiFlags(), x, y, w, h)
end
function fb:refreshFlashPartialImp(x, y, w, h) self:flash(x, y, w, h) end
function fb:refreshFlashUIImp(x, y, w, h) self:flash(x, y, w, h) end
function fb:refreshUIImp(x, y, w, h) self:update(MODE_PARTIAL, self:uiFlags(), x, y, w, h) end
function fb:refreshFastImp(x, y, w, h) self:update(MODE_PARTIAL, self:uiFlags(), x, y, w, h) end
function fb:refreshA2Imp(x, y, w, h) self:update(MODE_FAST, NO_DITHER, x, y, w, h) end

function fb:refreshWaitForLastImp()
    local pfd = ffi.new("struct pollfd[1]")
    while self:dispatch() and self.done < self.marker do
        pfd[0].fd, pfd[0].events = self.sock, C.POLLIN
        if C.poll(pfd, 1, 3000) <= 0 then return end
    end
end

function fb:close()
    if self.bb then
        self.bb:free()
        self.bb = nil
    end
    if self.data then
        C.munmap(self.data, self.size)
        self.data = nil
    end
    if self.sock >= 0 then
        C.close(self.sock)
        self.sock = -1
    end
end

return require("ffi/framebuffer"):extend(fb)
