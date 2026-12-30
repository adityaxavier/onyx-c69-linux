-- SPDX-License-Identifier: AGPL-3.0-or-later
-- KOReader takes a two finger movement for a pinch only when it is over within
-- 0.9 s and both fingers move. On a slow screen people pinch slowly, often with
-- the thumb resting. So look at the distance between the fingers instead, when
-- the first one is lifted, and report it as KOReader's own "pinch" or "spread".
local Geom = require("ui/geometry")

local MIN_RATIO, MIN_CHANGE = 1.12, 0.05 -- the latter as a part of the screen's width

local M = {}

local function point(ev) return Geom:new{ x = ev.x, y = ev.y, w = 0, h = 0 } end

function M.attach(detector)
    local feedEvent = detector.feedEvent
    function detector:feedEvent(tevs)
        local found
        for _, tev in ipairs(tevs) do
            local contact = tev.id == -1 and self:getContact(tev.slot)
            local buddy = contact and contact.buddy_contact
            if buddy and contact.down and buddy.down and contact.initial_tev and buddy.initial_tev
                    and not contact.c69_done then
                contact.c69_done, buddy.c69_done = true, true
                local a0, b0 = point(contact.initial_tev), point(buddy.initial_tev)
                local a1, b1 = point(contact.current_tev), point(buddy.current_tev)
                local before, after = math.max(a0:distance(b0), 1), math.max(a1:distance(b1), 1)
                if math.max(before / after, after / before) >= MIN_RATIO
                        and math.abs(after - before) >= MIN_CHANGE * self.screen:getWidth() then
                    local dx, dy = math.abs(a1.x - b1.x), math.abs(a1.y - b1.y)
                    found = {
                        ges = after > before and "spread" or "pinch",
                        pos = a0:midpoint(b0), end_pos = a1:midpoint(b1),
                        start_span = before, span = after,
                        distance = math.abs(after - before),
                        direction = dx > 2 * dy and "horizontal" or dy > 2 * dx and "vertical" or "diagonal",
                        time = tev.timev,
                    }
                end
            end
        end
        local gestures = feedEvent(self, tevs)
        -- In place of whatever else this was taken for.
        return found and { found } or gestures
    end
end

return M
