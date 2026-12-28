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

return assert(loadfile("reader.lua"))(unpack(arg))
