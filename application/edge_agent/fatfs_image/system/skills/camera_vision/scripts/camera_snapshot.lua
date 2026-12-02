-- Capture one camera frame and save it as JPEG for the vision LLM.
-- The skill runs this through lua_run_script and parses CAMERA_PATH= from stdout.
local camera = require("camera")
local image = require("image")
local storage = require("storage")

local TAG = "[camera_vision]"
local CAPTURE_TIMEOUT_MS = 5000
local TARGET_WIDTH = 640
local TARGET_HEIGHT = 480
local output_path = storage.join_path(storage.get_root_dir(), "camera.jpg")

local function close_camera()
    pcall(camera.close)
end

local devices = camera.list_devices()
if #devices == 0 then
    error(TAG .. " no capture video device")
end

local ok, err = pcall(camera.open, devices[1].path, {
    width = TARGET_WIDTH,
    height = TARGET_HEIGHT,
    format = { "JPEG", "RGBP", "YUYV" },
    nearest = true,
})
if not ok then
    error(TAG .. " camera.open failed: " .. tostring(err))
end

local run_ok, run_err = xpcall(function()
    local frame <close> = camera.get_frame(CAPTURE_TIMEOUT_MS)
    local info = frame:info()
    local jpeg <close> = image.convert(frame, image.JPEG)
    local jpeg_info = jpeg:info()
    image.save_file(output_path, jpeg)
    print(string.format(
        "CAMERA_PATH=%s width=%d height=%d source=%s bytes=%d",
        output_path,
        info.width,
        info.height,
        tostring(info.pixel_format),
        jpeg_info.bytes
    ))
end, debug.traceback)

close_camera()
if not run_ok then
    error(TAG .. " capture failed: " .. tostring(run_err))
end
