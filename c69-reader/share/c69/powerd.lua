-- SPDX-License-Identifier: AGPL-3.0-or-later
local BasePowerD = require("device/generic/powerd")
local lfs = require("libs/libkoreader-lfs")

local PSY = (os.getenv("C69_INPUT_ROOT") or "") .. "/sys/class/power_supply"

-- { volts, percent }. The same table as the dashboard, so that both agree.
local CURVE = {
    { 3.50, 0 }, { 3.60, 5 }, { 3.68, 10 }, { 3.74, 20 }, { 3.77, 30 }, { 3.79, 40 },
    { 3.82, 50 }, { 3.87, 60 }, { 3.92, 70 }, { 3.98, 80 }, { 4.06, 90 }, { 4.17, 100 },
}

local PowerD = BasePowerD:new{}

function PowerD:init()
    self.supply = PSY .. "/onyx-c69-charger"
    if lfs.attributes(PSY, "mode") == "directory" then
        -- Prefer a real fuel gauge, should the kernel gain one.
        for name in lfs.dir(PSY) do
            if lfs.attributes(PSY .. "/" .. name .. "/capacity", "mode") then
                self.supply = PSY .. "/" .. name
                self.has_gauge = true
            end
        end
    end
end

function PowerD.percentFromVoltage(v)
    if v <= CURVE[1][1] then return 0 end
    for i = 2, #CURVE do
        local lo, hi = CURVE[i - 1], CURVE[i]
        if v < hi[1] then
            return math.floor(lo[2] + (hi[2] - lo[2]) * (v - lo[1]) / (hi[1] - lo[1]) + 1e-6)
        end
    end
    return 100
end

function PowerD:getCapacityHW()
    if self.has_gauge then
        return self:read_int_file(self.supply .. "/capacity")
    end
    local uv = self:read_int_file(self.supply .. "/voltage_now")
    -- No reading at all: do not raise a low battery alarm.
    if uv <= 0 then return 50 end
    return PowerD.percentFromVoltage(uv / 1e6)
end

function PowerD:isChargingHW()
    return self:read_str_file(self.supply .. "/status") == "Charging"
end

function PowerD:beforeSuspend()
    self.device:_beforeSuspend()
end

function PowerD:afterResume()
    self:invalidateCapacityCache()
    self.device:_afterResume()
end

return PowerD
