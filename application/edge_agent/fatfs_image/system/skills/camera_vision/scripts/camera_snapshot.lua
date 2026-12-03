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
local preview_path = storage.join_path(storage.get_root_dir(), "camera_preview.raw")
local PREVIEW_WIDTH = 320
local PREVIEW_HEIGHT = 240

local function save_raw_atomic(path, data)
    local temp_path = path .. ".tmp"
    local file, open_err = io.open(temp_path, "wb")
    if not file then
        error("open failed: " .. tostring(open_err))
    end
    local ok, write_err = pcall(function()
        file:write(data)
    end)
    file:close()
    if not ok then
        os.remove(temp_path)
        error("write failed: " .. tostring(write_err))
    end
    os.remove(path)
    local renamed, rename_err = os.rename(temp_path, path)
    if not renamed then
        os.remove(temp_path)
        error("rename failed: " .. tostring(rename_err))
    end
end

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
    local preview_ok, preview_err = pcall(function()
        local preview <close> = image.resize(frame, {
            width = PREVIEW_WIDTH,
            height = PREVIEW_HEIGHT,
            filter = "bilinear",
        })
        save_raw_atomic(preview_path, preview:data())
    end)
    if not preview_ok then
        print("CAMERA_PREVIEW_ERROR=" .. tostring(preview_err))
    end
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
