#include "rgb_recorder.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

namespace dvxrec {
namespace {
std::string utcNow() {
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto seconds = floor<std::chrono::seconds>(now);
    const auto millis = duration_cast<milliseconds>(now - seconds).count();
    const auto epoch = system_clock::to_time_t(now);
    std::tm parts{};
    gmtime_r(&epoch, &parts);
    char buffer[40];
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S", &parts);
    char result[48];
    std::snprintf(result, sizeof(result), "%s.%03dZ", buffer, static_cast<int>(millis));
    return result;
}

int64_t steadyNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void check(GX_STATUS status, const char *operation) {
    if (status != GX_STATUS_SUCCESS) {
        throw std::runtime_error(std::string(operation) + " failed (Galaxy status "
            + std::to_string(status) + ")");
    }
}

std::string cameraString(GX_DEV_HANDLE device, const char *feature) {
    GX_STRING_VALUE value{};
    check(GXGetStringValue(device, feature, &value), feature);
    return value.strCurValue;
}

std::string deviceText(const unsigned char (&text)[GX_INFO_LENGTH_64_BYTE]) {
    size_t length = 0;
    while (length < sizeof(text) && text[length] != 0) ++length;
    return {reinterpret_cast<const char *>(text), length};
}

// Preview correction is never applied to the frame buffer passed to the writer.
RgbRecorder::Preview thumbnailBayerRG8(const char *bayer, uint32_t width, uint32_t height,
    const std::array<uint8_t, 256> &red, const std::array<uint8_t, 256> &green,
    const std::array<uint8_t, 256> &blue) {
    RgbRecorder::Preview preview;
    preview.width = std::min<uint32_t>(640, width / 2);
    preview.height = std::min<uint32_t>(480, height / 2);
    if (!preview.width || !preview.height) return preview;
    preview.rgb.resize(size_t(preview.width) * preview.height * 3);
    const auto *pixels = reinterpret_cast<const uint8_t *>(bayer);
    for (uint32_t y = 0; y < preview.height; ++y) {
        const uint32_t sourceY = (y * (height / 2) / preview.height) * 2;
        for (uint32_t x = 0; x < preview.width; ++x) {
            const uint32_t sourceX = (x * (width / 2) / preview.width) * 2;
            const size_t source = size_t(sourceY) * width + sourceX;
            const size_t dest = (size_t(y) * preview.width + x) * 3;
            preview.rgb[dest] = red[pixels[source]];
            preview.rgb[dest + 1] = green[(unsigned(pixels[source + 1])
                + unsigned(pixels[source + width])) / 2];
            preview.rgb[dest + 2] = blue[pixels[source + width + 1]];
        }
    }
    return preview;
}
} // namespace

RgbRecorder::RgbRecorder(std::filesystem::path sessionDirectory, std::string requestedSerial,
    PreviewCallback previewCallback, bool previewOnly, RgbCaptureOptions options)
    : rawPath_(sessionDirectory / "rgb.raw"),
      indexPath_(sessionDirectory / "rgb.frames.csv"),
      requestedSerial_(std::move(requestedSerial)),
      previewCallback_(std::move(previewCallback)), previewOnly_(previewOnly), options_(options) {}

RgbRecorder::~RgbRecorder() {
    stop();
}

void RgbRecorder::closeDevice() noexcept {
    if (streamOn_) {
        GXStreamOff(device_);
        streamOn_ = false;
    }
    if (device_) {
        GXCloseDevice(device_);
        device_ = nullptr;
    }
    if (libraryOpen_) {
        GXCloseLib();
        libraryOpen_ = false;
    }
}

// Only call from the camera-owning thread, before capture starts or during capture.
void RgbRecorder::sampleImageSettings() {
    GX_FLOAT_VALUE value{};
    std::optional<double> exposure, gain;
    if (GXGetFloatValue(device_, "ExposureTime", &value) == GX_STATUS_SUCCESS)
        exposure = value.dCurValue;
    if (GXGetFloatValue(device_, "Gain", &value) == GX_STATUS_SUCCESS)
        gain = value.dCurValue;
    std::lock_guard lock(mutex_);
    const auto update = [](auto &last, auto &minimum, auto &maximum, auto sample) {
        last = sample;
        if (!sample) return;
        minimum = minimum ? std::min(*minimum, *sample) : *sample;
        maximum = maximum ? std::max(*maximum, *sample) : *sample;
    };
    update(summary_.lastExposureUs, summary_.minExposureUs, summary_.maxExposureUs, exposure);
    update(summary_.lastGainDb, summary_.minGainDb, summary_.maxGainDb, gain);
}

void RgbRecorder::start(std::function<void()> beforeStream) {
    try {
        check(GXInitLib(), "GXInitLib");
        libraryOpen_ = true;
        uint32_t count = 0;
        check(GXUpdateAllDeviceList(&count, 1000), "GXUpdateAllDeviceList");
        std::string detected;
        for (uint32_t i = 1; i <= count; ++i) {
            GX_DEVICE_INFO info{};
            const GX_STATUS infoStatus = GXGetDeviceInfo(i, &info);
            if (infoStatus != GX_STATUS_SUCCESS) {
                detected += " #" + std::to_string(i) + " info status " + std::to_string(infoStatus);
                continue;
            }
            if (info.emDevType != GX_DEVICE_CLASS_U3V) {
                detected += " #" + std::to_string(i) + " non-USB3 device";
                continue;
            }
            const auto model = deviceText(info.DevInfo.stU3VDevInfo.chModelName);
            const auto serial = deviceText(info.DevInfo.stU3VDevInfo.chSerialNumber);
            detected += " #" + std::to_string(i) + " " + model + " [" + serial + "]";
            if (model != "MER2-302-56U3C"
                || (!requestedSerial_.empty() && serial != requestedSerial_)) continue;

            GX_DEV_HANDLE candidate = nullptr;
            const GX_STATUS openStatus = GXOpenDeviceByIndex(i, &candidate);
            if (openStatus != GX_STATUS_SUCCESS) {
                throw std::runtime_error("Daheng " + model + " [" + serial
                    + "] detected but cannot open (Galaxy status " + std::to_string(openStatus)
                    + "); close other Galaxy apps and check USB permissions");
            }
            device_ = candidate;
            summary_.serial = cameraString(device_, "DeviceSerialNumber");
            break;
        }
        if (!device_) {
            if (count == 0) {
                throw std::runtime_error("Galaxy SDK enumerated 0 cameras; check USB connection, "
                    "udev permissions, and replug the camera after installing the SDK");
            }
            throw std::runtime_error("MER2-302-56U3C"
                + (requestedSerial_.empty() ? std::string{} : " serial " + requestedSerial_)
                + " not among Galaxy devices:" + detected);
        }

        check(GXSetEnumValueByString(device_, "PixelFormat", "BayerRG8"), "PixelFormat BayerRG8");
        check(GXSetEnumValueByString(device_, "AcquisitionMode", "Continuous"), "AcquisitionMode");
        check(GXSetEnumValueByString(device_, "TriggerSelector", "FrameStart"), "TriggerSelector FrameStart");
        check(GXSetEnumValueByString(device_, "TriggerMode", "Off"), "TriggerMode Off");
        // Pin 5 is Line2, a configurable GPIO output (pin 2 is its ground).
        // With the external 5 V / 1 kOhm pull-up, Line2 pulls low during exposure.
        check(GXSetEnumValueByString(device_, "LineSelector", "Line2"), "LineSelector Line2");
        check(GXSetEnumValueByString(device_, "LineMode", "Output"), "LineMode Output");
        check(GXSetBoolValue(device_, "LineInverter", false), "LineInverter Off");
        check(GXSetEnumValueByString(device_, "LineSource", "ExposureActive"), "LineSource ExposureActive");
        if (options_.manualExposure) {
            if (options_.exposureUs < (options_.ultraShortExposure ? 1 : 20)
                || options_.exposureUs > (options_.ultraShortExposure ? 100 : 1'000'000)) {
                throw std::runtime_error("RGB exposure time is outside the selected mode's range");
            }
            check(GXSetEnumValueByString(device_, "ExposureAuto", "Off"), "ExposureAuto Off");
            check(GXSetEnumValueByString(device_, "ExposureTimeMode",
                options_.ultraShortExposure ? "UltraShort" : "Standard"), "ExposureTimeMode");
            GX_FLOAT_VALUE range{};
            check(GXGetFloatValue(device_, "ExposureTime", &range), "ExposureTime range");
            if (options_.exposureUs < range.dMin || options_.exposureUs > range.dMax) {
                throw std::runtime_error("RGB exposure time is outside the connected camera's range");
            }
            check(GXSetFloatValue(device_, "ExposureTime", options_.exposureUs), "ExposureTime");
        }
        else if (options_.autoExposure) {
            check(GXSetEnumValueByString(device_, "ExposureAuto", "Off"), "ExposureAuto Off");
            check(GXSetEnumValueByString(device_, "ExposureTimeMode", "Standard"), "ExposureTimeMode Standard");
            GX_FLOAT_VALUE range{};
            check(GXGetFloatValue(device_, "AutoExposureTimeMin", &range), "AutoExposureTimeMin range");
            check(GXSetFloatValue(device_, "AutoExposureTimeMin", range.dMin), "AutoExposureTimeMin");
            check(GXSetFloatValue(device_, "AutoExposureTimeMax", options_.autoExposureMaxUs), "AutoExposureTimeMax");
            check(GXSetEnumValueByString(device_, "ExposureAuto", "Continuous"), "ExposureAuto Continuous");
        }
        if (options_.gainMode != 0) {
            check(GXSetEnumValueByString(device_, "GainAuto", "Off"), "GainAuto Off");
            // Some models expose a gain selector; this camera also has a scalar Gain node.
            (void) GXSetEnumValueByString(device_, "GainSelector", "All");
            if (options_.gainMode == 1) {
                check(GXSetFloatValue(device_, "Gain", options_.gainDb), "Gain");
            }
            else {
                GX_FLOAT_VALUE range{};
                check(GXGetFloatValue(device_, "AutoGainMin", &range), "AutoGainMin range");
                check(GXSetFloatValue(device_, "AutoGainMin", range.dMin), "AutoGainMin");
                check(GXSetFloatValue(device_, "AutoGainMax", options_.autoGainMaxDb), "AutoGainMax");
                check(GXSetEnumValueByString(device_, "GainAuto", "Continuous"), "GainAuto Continuous");
            }
        }
        if (options_.frameRateLimitFps > 0) {
            GX_FLOAT_VALUE range{};
            check(GXSetEnumValueByString(device_, "AcquisitionFrameRateMode", "On"),
                "AcquisitionFrameRateMode On");
            check(GXGetFloatValue(device_, "AcquisitionFrameRate", &range), "AcquisitionFrameRate range");
            if (options_.frameRateLimitFps < range.dMin || options_.frameRateLimitFps > range.dMax) {
                throw std::runtime_error("RGB frame-rate limit is outside the connected camera's range");
            }
            check(GXSetFloatValue(device_, "AcquisitionFrameRate", options_.frameRateLimitFps),
                "AcquisitionFrameRate");
        }
        else {
            check(GXSetEnumValueByString(device_, "AcquisitionFrameRateMode", "Off"),
                "AcquisitionFrameRateMode Off");
        }
        GX_FLOAT_VALUE applied{};
        if (GXGetFloatValue(device_, "CurrentAcquisitionFrameRate", &applied) == GX_STATUS_SUCCESS)
            summary_.appliedFrameRateFps = applied.dCurValue;
        sampleImageSettings();
        summary_.appliedGainDb = summary_.lastGainDb;
        summary_.appliedExposureUs = summary_.lastExposureUs.value_or(0.0);
        GX_INT_VALUE width{}, height{}, payload{};
        check(GXGetIntValue(device_, "Width", &width), "Width");
        check(GXGetIntValue(device_, "Height", &height), "Height");
        check(GXGetIntValue(device_, "PayloadSize", &payload), "PayloadSize");
        if (width.nCurValue <= 0 || height.nCurValue <= 0 || payload.nCurValue <= 0
            || payload.nCurValue > std::numeric_limits<int32_t>::max()) {
            throw std::runtime_error("Invalid RGB dimensions or payload size");
        }
        summary_.width = static_cast<uint32_t>(width.nCurValue);
        summary_.height = static_cast<uint32_t>(height.nCurValue);
        if (!previewOnly_) {
            raw_.open(rawPath_, std::ios::binary | std::ios::trunc);
            index_.open(indexPath_, std::ios::trunc);
            if (!raw_ || !index_) throw std::runtime_error("Cannot create RGB raw/index files");
            index_ << "frame_index,frame_id,camera_timestamp_ticks,host_utc,host_steady_ns,byte_offset,bytes,width,height,pixel_format\n";
            if (!index_) throw std::runtime_error("Cannot write RGB index header");
        }
        check(GXSetAcqusitionBufferNumber(device_, 16), "GXSetAcqusitionBufferNumber");
        if (beforeStream) beforeStream();
        check(GXStreamOn(device_), "GXStreamOn");
        streamOn_ = true;
        summary_.startUtc = utcNow();
        if (!previewOnly_) writer_ = std::thread([this] { writeLoop(); });
        capture_ = std::thread([this] { captureLoop(); });
    }
    catch (...) {
        stop();
        throw;
    }
}

void RgbRecorder::fail(std::string message) {
    {
        std::lock_guard lock(mutex_);
        if (summary_.error.empty()) summary_.error = std::move(message);
    }
    stopping_ = true;
    ready_.notify_all();
}

void RgbRecorder::captureLoop() noexcept {
    try {
        GX_INT_VALUE payload{};
        check(GXGetIntValue(device_, "PayloadSize", &payload), "PayloadSize");
        std::vector<char> buffer(static_cast<size_t>(payload.nCurValue));
        uint64_t previousId = 0;
        bool havePreviousId = false;
        auto lastPreview = std::chrono::steady_clock::now() - std::chrono::milliseconds(100);
        auto lastDiagnostics = lastPreview - std::chrono::seconds(1);
        const auto red = rgbPreviewLut(options_.previewGamma, options_.previewRed);
        const auto green = rgbPreviewLut(options_.previewGamma, 1.0);
        const auto blue = rgbPreviewLut(options_.previewGamma, options_.previewBlue);
        // Stop the sensor on this same SDK-owning thread, but keep the host
        // stream open while completed/in-flight frames are retrieved.
        using namespace std::chrono;
        bool acquisitionStopped = false;
        steady_clock::time_point drainDeadline{}, lastFrameArrival{};
        milliseconds drainQuiet{200};
        for (;;) {
            if (stopping_ && !acquisitionStopped) {
                {
                    std::lock_guard lock(mutex_);
                    if (previewOnly_ || !summary_.error.empty()) break;
                    // In Standard mode an exposure can last up to one second.
                    const auto exposureMs = static_cast<int64_t>(
                        summary_.lastExposureUs.value_or(1'000'000.0) / 1000.0);
                    drainQuiet = std::max(milliseconds{200}, milliseconds{exposureMs + 150});
                    if (options_.autoExposure)
                        drainQuiet = std::max(drainQuiet, milliseconds{options_.autoExposureMaxUs / 1000 + 150});
                }
                check(GXSendCommand(device_, GX_COMMAND_ACQUISITION_STOP), "AcquisitionStop");
                acquisitionStopped = true;
                {
                    std::lock_guard lock(mutex_);
                    summary_.acquisitionStopSucceeded = true;
                }
                lastFrameArrival = steady_clock::now();
                drainDeadline = lastFrameArrival + seconds{4};
            }
            if (acquisitionStopped && steady_clock::now() >= drainDeadline)
                throw std::runtime_error("RGB shutdown frame drain did not become quiet");
            GX_FRAME_DATA frame{};
            frame.pImgBuf = buffer.data();
            const auto status = GXGetImage(device_, &frame, 100);
            if (status == GX_STATUS_TIMEOUT) {
                if (acquisitionStopped && steady_clock::now() - lastFrameArrival >= drainQuiet) {
                    std::lock_guard lock(mutex_);
                    summary_.shutdownDrainCompleted = true;
                    break;
                }
                continue;
            }
            check(status, "GXGetImage");
            if (acquisitionStopped) lastFrameArrival = steady_clock::now();
            if (frame.nStatus != GX_FRAME_STATUS_SUCCESS) {
                std::lock_guard lock(mutex_);
                ++summary_.incompleteFrames;
                continue;
            }
            if (frame.nPixelFormat != GX_PIXEL_FORMAT_BAYER_RG8
                || frame.nWidth != static_cast<int32_t>(summary_.width)
                || frame.nHeight != static_cast<int32_t>(summary_.height)
                || frame.nImgSize <= 0 || static_cast<size_t>(frame.nImgSize) > buffer.size()
                || static_cast<size_t>(frame.nImgSize) != size_t(summary_.width) * summary_.height) {
                throw std::runtime_error("RGB frame format/size changed during capture");
            }
            bool previewAllowed = previewOnly_;
            if (!previewOnly_) {
                Frame item;
                item.id = frame.nFrameID;
                item.cameraTicks = frame.nTimestamp;
                item.hostSteadyNs = steadyNs();
                item.hostUtc = utcNow();
                item.pixels.assign(buffer.begin(), buffer.begin() + frame.nImgSize);
                bool overflow = false;
                {
                    std::lock_guard lock(mutex_);
                    if (havePreviousId && frame.nFrameID > previousId + 1)
                        summary_.missingFrameIds += frame.nFrameID - previousId - 1;
                    previousId = frame.nFrameID;
                    havePreviousId = true;
                    if (queue_.size() == 16) {
                        ++summary_.queueOverflows;
                        overflow = true;
                    }
                    else {
                        queue_.push_back(std::move(item));
                        if (acquisitionStopped) ++summary_.shutdownFramesReceived;
                        summary_.queueDepth = queue_.size();
                        summary_.maxQueueDepth = std::max(summary_.maxQueueDepth, summary_.queueDepth);
                        previewAllowed = queue_.size() <= 4;
                    }
                }
                if (overflow) {
                    fail("RGB writer queue full: RGB writer could not keep up with camera intake");
                    break;
                }
                ready_.notify_one();
            }
            if (acquisitionStopped || stopping_) continue;
            const auto now = std::chrono::steady_clock::now();
            if (now - lastDiagnostics >= std::chrono::seconds(1)) {
                if (options_.brightnessMonitoring) {
                    RgbBrightness measurement;
                    measurement.add(reinterpret_cast<const uint8_t *>(buffer.data()), summary_.width, summary_.height);
                    std::lock_guard lock(mutex_);
                    summary_.brightness.merge(measurement);
                    summary_.latestBrightness = measurement;
                }
                // Camera readbacks are sparse, including when preview is disabled.
                if (previewOnly_ || previewAllowed) sampleImageSettings();
                lastDiagnostics = now;
            }
            if (previewAllowed && previewEnabled_.load(std::memory_order_relaxed) && previewCallback_
                && now - lastPreview >= std::chrono::milliseconds(100)) {
                previewCallback_(thumbnailBayerRG8(buffer.data(), summary_.width, summary_.height, red, green, blue));
                lastPreview = now;
            }
        }
    }
    catch (const std::exception &e) { fail(e.what()); }
    {
        std::lock_guard lock(mutex_);
        captureDone_ = true;
    }
    ready_.notify_all();
}

void RgbRecorder::writeLoop() noexcept {
    try {
        for (;;) {
            Frame item;
            uint64_t index = 0, offset = 0;
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock, [this] { return captureDone_ || !queue_.empty(); });
                if (queue_.empty()) break;
                item = std::move(queue_.front());
                queue_.pop_front();
                summary_.queueDepth = queue_.size();
                index = summary_.frames;
                offset = summary_.bytes;
            }
            raw_.write(item.pixels.data(), static_cast<std::streamsize>(item.pixels.size()));
            index_ << index << ',' << item.id << ',' << item.cameraTicks << ','
                   << item.hostUtc << ',' << item.hostSteadyNs << ',' << offset << ','
                   << item.pixels.size() << ',' << summary_.width << ',' << summary_.height
                   << ",BayerRG8\n";
            if (!raw_ || !index_) throw std::runtime_error("RGB storage write failed");
            {
                std::lock_guard lock(mutex_);
                ++summary_.frames;
                summary_.bytes += item.pixels.size();
            }
        }
        raw_.flush();
        index_.flush();
        if (!raw_ || !index_) throw std::runtime_error("RGB storage flush failed");
    }
    catch (const std::exception &e) { fail(e.what()); }
}

RgbRecorder::Summary RgbRecorder::snapshot() const {
    std::lock_guard lock(mutex_);
    return summary_;
}

RgbRecorder::Summary RgbRecorder::stop() {
    stopping_ = true;
    ready_.notify_all();
    if (capture_.joinable()) capture_.join();
    // Also cover a failed startup where the capture thread was never created.
    {
        std::lock_guard lock(mutex_);
        captureDone_ = true;
    }
    ready_.notify_all();
    if (writer_.joinable()) writer_.join();
    closeDevice();
    if (raw_.is_open()) raw_.close();
    if (index_.is_open()) index_.close();
    std::lock_guard lock(mutex_);
    if (!summary_.startUtc.empty() && summary_.endUtc.empty()) summary_.endUtc = utcNow();
    return summary_;
}

} // namespace dvxrec
