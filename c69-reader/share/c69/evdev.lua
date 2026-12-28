-- SPDX-License-Identifier: AGPL-3.0-or-later
-- evdev input in plain FFI. Desktop builds of KOReader (Alpine's included) only
-- ship the SDL input module, so the C one the e-reader ports use is not there.
local ffi = require("ffi")
local bit = require("bit")
local lfs = require("libs/libkoreader-lfs")
local C = ffi.C
require("ffi/posix_h")
require("ffi/linux_input_h")

ffi.cdef[[
typedef struct { unsigned long bits[16]; } c69_sigset_t;
int sigemptyset(c69_sigset_t *);
int sigaddset(c69_sigset_t *, int);
int sigprocmask(int, const c69_sigset_t *, c69_sigset_t *);
int signalfd(int, const c69_sigset_t *, int);
struct c69_absinfo { int32_t value, minimum, maximum, fuzz, flat, resolution; };
]]

local EVIOCSCLOCKID = 0x400445a0
local EVIOCGABS = 0x80184540
local EAGAIN, EINTR, MAX_EVENTS = 11, 4, 64
local EV_SIZE = ffi.sizeof("struct input_event")
local buf = ffi.new("struct input_event[?]", MAX_EVENTS)

local M = {
    is_ffi = true,
    fds = {},
    screen = nil, -- the framebuffer, polled for focus changes
}

-- /dev/input/eventN and /sys/class/input/eventN, relocatable for tests.
local root = os.getenv("C69_INPUT_ROOT") or ""

--- Calls on_term from the event loop on SIGTERM, instead of dying on the spot
--- and losing the reading position.
function M.catchTerm(on_term)
    local SIGTERM, SIG_BLOCK, SFD_NONBLOCK_CLOEXEC = 15, 0, 0x80800
    local set = ffi.new("c69_sigset_t")
    C.sigemptyset(set)
    C.sigaddset(set, SIGTERM)
    local fd = C.signalfd(-1, set, SFD_NONBLOCK_CLOEXEC)
    if fd < 0 then return end
    C.sigprocmask(SIG_BLOCK, set, nil)
    M.term_fd, M.on_term = fd, on_term
end

local function readLine(path)
    local f = io.open(path)
    if not f then return "" end
    local s = f:read("*line") or ""
    f:close()
    return s
end

-- Capability bitmaps are hex words of 64 bits, most significant word first.
local function parseBits(s)
    local hex = s:gsub("%x+", function(w) return ("0"):rep(16 - #w) .. w end):gsub("%s", "")
    return function(n)
        local i = #hex - math.floor(n / 4)
        local digit = i > 0 and tonumber(hex:sub(i, i), 16) or 0
        return bit.band(digit, bit.lshift(1, n % 4)) ~= 0
    end
end

--- Lists input devices as { path, name, key = has(code), abs = has(code) }.
function M.list()
    local devices, dir = {}, root .. "/sys/class/input"
    if lfs.attributes(dir, "mode") ~= "directory" then return devices end
    for entry in lfs.dir(dir) do
        local n = entry:match("^event(%d+)$")
        if n then
            local caps = dir .. "/" .. entry .. "/device/capabilities/"
            table.insert(devices, {
                num = tonumber(n),
                path = root .. "/dev/input/" .. entry,
                name = readLine(dir .. "/" .. entry .. "/device/name"),
                key = parseBits(readLine(caps .. "key")),
                abs = parseBits(readLine(caps .. "abs")),
            })
        end
    end
    table.sort(devices, function(a, b) return a.num < b.num end)
    return devices
end

function M.open(path)
    local fd = C.open(path, bit.bor(C.O_RDONLY, C.O_NONBLOCK, C.O_CLOEXEC))
    if fd < 0 then return nil end
    -- KOReader schedules gestures on the monotonic clock.
    C.ioctl(fd, EVIOCSCLOCKID, ffi.new("int[1]", C.CLOCK_MONOTONIC))
    table.insert(M.fds, fd)
    return fd
end

--- Range the driver reports for an axis, or nil.
function M.absRange(fd, code)
    local info = ffi.new("struct c69_absinfo")
    if C.ioctl(fd, EVIOCGABS + code, info) < 0 or info.maximum <= info.minimum then return nil end
    return info.minimum, info.maximum
end

function M.close(fd)
    for i, v in ipairs(M.fds) do
        if v == fd then
            table.remove(M.fds, i)
            C.close(fd)
            return true
        end
    end
    return false, C.ENODEV
end

function M.closeAll()
    for _, fd in ipairs(M.fds) do C.close(fd) end
    M.fds = {}
end

-- Reads one batch. Returns nil when the device is gone.
local function readBatch(fd, events)
    local n = tonumber(C.read(fd, buf, EV_SIZE * MAX_EVENTS))
    if n < 0 then
        local err = ffi.errno()
        return (err == EAGAIN or err == EINTR) and 0 or nil
    elseif n == 0 then
        return nil
    end
    n = math.floor(n / EV_SIZE)
    for i = 0, n - 1 do
        local e = buf[i]
        table.insert(events, {
            type = e.type, code = e.code, value = e.value, fd = fd,
            time = { sec = tonumber(e.time.tv_sec), usec = tonumber(e.time.tv_usec) },
        })
    end
    return n
end

--- Throws away queued input, for when another app was on screen.
function M.flush()
    for _, fd in ipairs(M.fds) do
        repeat local n = readBatch(fd, {}) until not n or n == 0
    end
end

function M.waitForEvent(sec, usec)
    local screen = M.screen
    local has_sock = screen and screen.sock >= 0
    local count = #M.fds + (has_sock and 1 or 0)
    local pfds = ffi.new("struct pollfd[?]", count + 1)
    -- Last entry. poll() skips negative descriptors.
    pfds[count].fd, pfds[count].events = M.term_fd or -1, C.POLLIN
    for i, fd in ipairs(M.fds) do
        pfds[i - 1].fd, pfds[i - 1].events = fd, C.POLLIN
    end
    if has_sock then
        pfds[count - 1].fd, pfds[count - 1].events = screen.sock, C.POLLIN
    end
    local timeout = sec and math.ceil(sec * 1000 + (usec or 0) / 1000) or -1
    local r = C.poll(pfds, count + 1, timeout)
    if r < 0 then return false, ffi.errno() end
    if r == 0 then return false, C.ETIME end
    if pfds[count].revents ~= 0 then
        C.close(M.term_fd)
        M.term_fd = nil
        M.on_term()
        return false, C.ETIME -- Back to UIManager, to act on it.
    end

    if has_sock and pfds[count - 1].revents ~= 0 and not screen:dispatch()
            and not screen:reconnect() then
        -- Do not spin on the dead socket. The next refresh tries again.
        C.usleep(200000)
    end
    local events, gone = {}, {}
    for i, fd in ipairs(M.fds) do
        if pfds[i - 1].revents ~= 0 and not readBatch(fd, events) then
            table.insert(gone, fd)
        end
    end
    for _, fd in ipairs(gone) do M.close(fd) end
    if #events == 0 or (screen and not screen.has_focus) then
        return false, EINTR
    end
    return true, events
end

return M
