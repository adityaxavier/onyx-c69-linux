-- SPDX-License-Identifier: AGPL-3.0-or-later
-- wrap(module, change): KOReader's own module is loaded as always, then handed
-- to change(class). Several changes to one module run in the order given.
local changes = {}

return function(module, change)
    if changes[module] then return table.insert(changes[module], change) end
    changes[module] = { change }
    package.preload[module] = function()
        local path = assert(package.searchpath(module, package.path))
        local class = assert(loadfile(path))(module)
        for _, f in ipairs(changes[module]) do f(class) end
        return class
    end
end
