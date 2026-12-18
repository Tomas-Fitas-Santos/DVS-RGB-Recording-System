#pragma once

#include "rgb_image_controls.hpp"

#include <atomic>
#include <optional>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <GxIAPI.h>

namespace dvxrec {

struct RgbCaptureOptions {
    bool manualExposure = false;
    bool ultraShortExposure = false;
    int exposureUs = 1000;
    int frameRateLimitFps = 0; // 0 disables acquisition frame-rate limiting.
    bool autoExposure = false;
    int autoExposureMaxUs = 2000;
    int gainMode = 0; // 0: camera unchanged, 1: fixed, 2: automatic.
    double gainDb = 6.0;
    double autoGainMaxDb = 12.0;
    double previewGamma = 2.2;
    double previewRed = 1.0;
    double previewBlue = 1.0;
    bool brightnessMonitoring = true;
    bool operator==(const RgbCaptureOptions &) const = default;
};

// Owns the Galaxy device and two bounded RGB threads. The capture thread never
// waits for disk I/O; a full queue interrupts the session instead of hiding loss.
class RgbRecorder final {
public:
    struct Preview {
        uint32_t width = 0;
        uint32_t height = 0;
        std::vector<uint8_t> rgb;
    };
    using PreviewCallback = std::function<void(Preview)>;

    struct Summary {
        std::string serial;
        std::string startUtc;
        std::string endUtc;
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t frames = 0;
        uint64_t shutdownFramesReceived = 0;
        bool acquisitionStopSucceeded = false;
        bool shutdownDrainCompleted = false;
        uint64_t missingFrameIds = 0;
        uint64_t incompleteFrames = 0;
        uint64_t queueOverflows = 0;
        uint64_t queueDepth = 0;
        uint64_t maxQueueDepth = 0;
        uint64_t bytes = 0;
        double appliedExposureUs = 0;
        double appliedFrameRateFps = 0;
        std::optional<double> appliedGainDb, lastGainDb, lastExposureUs;
        std::optional<double> minGainDb, maxGainDb, minExposureUs, maxExposureUs;
        RgbBrightness brightness, latestBrightness;
        std::string error;
    };

    explicit RgbRecorder(std::filesystem::path sessionDirectory, std::string requestedSerial = {},
        PreviewCallback previewCallback = {}, bool previewOnly = false, RgbCaptureOptions options = {});
    ~RgbRecorder();
    RgbRecorder(const RgbRecorder &) = delete;
    RgbRecorder &operator=(const RgbRecorder &) = delete;

    // Called after configuration, immediately before starting the hardware stream.
    void start(std::function<void()> beforeStream = {});
    Summary stop();
    Summary snapshot() const;
    // Keep acquisition running for exposure output while skipping RGB thumbnail work.
    void setPreviewEnabled(bool enabled) { previewEnabled_.store(enabled, std::memory_order_relaxed); }
    const std::filesystem::path &rawPath() const { return rawPath_; }
    const std::filesystem::path &indexPath() const { return indexPath_; }

private:
    struct Frame {
        uint64_t id = 0;
        uint64_t cameraTicks = 0;
        int64_t hostSteadyNs = 0;
        std::string hostUtc;
        std::vector<char> pixels;
    };
    void captureLoop() noexcept;
    void writeLoop() noexcept;
    void fail(std::string message);
    void closeDevice() noexcept;
    void sampleImageSettings();

    std::filesystem::path rawPath_;
    std::filesystem::path indexPath_;
    std::string requestedSerial_;
    PreviewCallback previewCallback_;
    bool previewOnly_ = false;
    RgbCaptureOptions options_;
    GX_DEV_HANDLE device_ = nullptr;
    bool libraryOpen_ = false;
    bool streamOn_ = false;
    std::ofstream raw_;
    std::ofstream index_;
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<Frame> queue_;
    Summary summary_;
    std::atomic<bool> stopping_{false};
    bool captureDone_ = false; // Protected by mutex_; no more frames can be enqueued.
    std::atomic<bool> previewEnabled_{true};
    std::thread capture_;
    std::thread writer_;
};

} // namespace dvxrec
