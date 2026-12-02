-- Compatibility runner for SD-card mini apps that use the legacy
-- screen/touch/input/sound/app globals. The manager passes the target
-- script path through the regular Lua `args` table.

local display = require("display")
local delay = require("delay")

local target = args and args.target
if type(target) ~= "string" or target == "" then
    print("[miniapp] missing args.target")
    return
end

local scr = display.open()
local info = scr:info()
local W, H = info.width, info.height
local running = true
local pressed = false
local input_queue = {}

local function color(c)
    if type(c) == "number" then
        if c >= 0 and c <= 0xFFFFFF then
            return 0xFF000000 + c
        end
        return c
    end
    return 0xFFFFFFFF
end

screen = {
    width = W,
    height = H,
    begin = function(clear)
        scr:begin({ clear = clear and color(clear) or 0xFF000000 })
    end,
    circle = function(x, y, r, c)
        scr:fill_circle(math.floor(x), math.floor(y), math.floor(r), color(c))
    end,
    rect = function(x, y, w, h, c)
        scr:fill_rect(math.floor(x), math.floor(y), math.floor(w), math.floor(h), color(c))
    end,
    text = function(x, y, text, size, c)
        scr:text(math.floor(x), math.floor(y), tostring(text), {
            font_size = math.floor(size or 24),
            color = color(c),
        })
    end,
    present = function()
        scr:present()
    end,
}

touch = {
    pop = function()
        local snapshot = nil
        local ok = pcall(function()
            snapshot = scr:touch()
        end)
        if not ok or not snapshot or not snapshot.points then
            pressed = false
            return nil
        end
        local point = snapshot.points[1]
        if not point then
            pressed = false
            return nil
        end
        local x, y = math.floor(point.x), math.floor(point.y)
        -- Bottom corners are reserved for pause/exit gestures.
        if x < 60 and y > H - 60 then
            running = false
            pressed = false
            return nil
        end
        if x > W - 60 and y > H - 60 then
            input_queue[#input_queue + 1] = 0
            pressed = false
            return nil
        end
        if not pressed then
            pressed = true
            return x, y, 0
        end
        return nil
    end,
}

input = {
    pop = function()
        local value = table.remove(input_queue, 1)
        if value == nil then
            return nil
        end
        return value, 0
    end,
}

sound = {
    beep = function()
        -- The legacy miniapps use short beeps; audio feedback is optional here.
    end,
}

app = {
    exit = function()
        running = false
    end,
}

local ok, err = pcall(dofile, target)
if not ok then
    print("[miniapp] load failed: " .. tostring(err))
    pcall(function() scr:close() end)
    return
end

if type(on_start) == "function" then
    local start_ok, start_err = pcall(on_start)
    if not start_ok then
        print("[miniapp] on_start failed: " .. tostring(start_err))
    end
end

local ticker = delay.periodic(33)
while running do
    if type(on_tick) == "function" then
        local tick_ok, tick_err = pcall(on_tick, 33)
        if not tick_ok then
            print("[miniapp] on_tick failed: " .. tostring(tick_err))
            break
        end
    end
    ticker:wait()
end

pcall(function() scr:close() end)
