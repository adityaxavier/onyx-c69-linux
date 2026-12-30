-- SPDX-License-Identifier: AGPL-3.0-or-later
-- Starts an unmodified KOReader on the C69. Run with KOReader's directory as
-- the working directory: ./luajit /usr/local/share/c69-reader/launch.lua [book]
local here = arg[0]:match("^(.*)/[^/]*$") or "."
package.path = here .. "/?.lua;" .. package.path

-- KOReader finds its hardware through require("device"). Answering that
-- ourselves means no file of the distribution package has to be patched.
package.preload["device"] = function()
    local dev = require("c69/device")
    dev:init()
    return dev
end
package.preload["docsettings"] = function() return require("c69/docsettings") end

require("c69/zoom").setup()

-- Given a file rather than a folder. (A folder can be opened, but not read.)
local file = arg[1] and io.open(arg[1], "rb")
if file then
    if file:read(1) then require("c69/fromshelf").setup() end
    file:close()
end

return assert(loadfile("reader.lua"))(unpack(arg))
