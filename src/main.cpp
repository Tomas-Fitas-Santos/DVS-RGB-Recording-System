#include <dv-processing/io/camera/dvxplorer.hpp>
#include <dv-processing/io/mono_camera_writer.hpp>
#include "rgb_recorder.hpp"
#include "exposure_sync.hpp"
#include "power_monitor.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QJsonArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMutex>
#include <QMutexLocker>
#include <QPixmap>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QSettings>
#include <QStringList>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTextStream>
#include <QTimer>
#include <QVBoxLayout>
#include <QVector>
#include <QWidget>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cmath>
#include <ctime>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <time.h>
#include <utility>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

namespace dvxrec {
namespace fs = std::filesystem;
using namespace std::chrono_literals;

struct Settings {
    QString outputDirectory = QDir::homePath() + "/DVXplorerRecordings";
    int contrastOn = 9;
    int contrastOff = 9;
    int previewIntervalMs = 50;
    bool performanceMonitoring = false;
    bool temperatureMonitoring = false;
    bool storageMonitoring = false;
    QString rgbSerial;
    bool recordEvents = true;
    bool recordRgb = true;
    bool rgbManualExposure = false;
    bool rgbUltraShortExposure = false;
    int rgbExposureUs = 1000;
    int rgbFrameRateLimitFps = 0;
    bool powerMonitoring = true;
    bool upsHatBMonitoring = false;
    bool rgbAutoExposure = false;
    int rgbAutoExposureMaxUs = 2000;
    int rgbGainMode = 0;
    double rgbGainDb = 6.0;
    double rgbAutoGainMaxDb = 12.0;
    double rgbPreviewGamma = 2.2;
    double rgbPreviewRed = 1.0;
    double rgbPreviewBlue = 1.0;
    bool rgbBrightnessMonitoring = true;
};

RgbCaptureOptions rgbOptions(const Settings &settings) {
    return {settings.rgbManualExposure, settings.rgbUltraShortExposure,
        settings.rgbExposureUs, settings.rgbFrameRateLimitFps, settings.rgbAutoExposure,
        settings.rgbAutoExposureMaxUs, settings.rgbGainMode, settings.rgbGainDb,
        settings.rgbAutoGainMaxDb, settings.rgbPreviewGamma, settings.rgbPreviewRed,
        settings.rgbPreviewBlue, settings.rgbBrightnessMonitoring};
}

Settings loadSavedSettings() {
    QSettings saved("BirdHKE", "DVXplorerRecorder");
    Settings settings;
    settings.outputDirectory = saved.value("outputDirectory", settings.outputDirectory).toString();
    if (settings.outputDirectory.trimmed().isEmpty()) {
        settings.outputDirectory = QDir::homePath() + "/DVXplorerRecordings";
    }
    settings.contrastOn = std::clamp(saved.value("contrastOn", 9).toInt(), 0, 17);
    settings.contrastOff = std::clamp(saved.value("contrastOff", 9).toInt(), 0, 17);
    settings.previewIntervalMs = std::clamp(saved.value("previewIntervalMs", 50).toInt(), 33, 250);
    settings.performanceMonitoring = saved.value("performanceMonitoring", false).toBool();
    settings.temperatureMonitoring = saved.value("temperatureMonitoring", false).toBool();
    settings.storageMonitoring = saved.value("storageMonitoring", false).toBool();
    settings.rgbSerial = saved.value("rgbSerial", "").toString().trimmed();
    settings.recordEvents = saved.value("recordEvents", true).toBool();
    settings.recordRgb = saved.value("recordRgb", true).toBool();
    settings.rgbManualExposure = saved.value("rgbManualExposure", false).toBool();
    settings.rgbUltraShortExposure = saved.value("rgbUltraShortExposure", false).toBool();
    settings.rgbExposureUs = std::clamp(saved.value("rgbExposureUs", 1000).toInt(), 1, 1'000'000);
    settings.rgbFrameRateLimitFps = std::clamp(saved.value("rgbFrameRateLimitFps", 0).toInt(), 0, 56);
    settings.powerMonitoring = saved.value("powerMonitoring", true).toBool();
    settings.upsHatBMonitoring = saved.value("upsHatBMonitoring", false).toBool();
    settings.rgbAutoExposure = !settings.rgbManualExposure && saved.value("rgbAutoExposure", false).toBool();
    settings.rgbAutoExposureMaxUs = std::clamp(saved.value("rgbAutoExposureMaxUs", 2000).toInt(), 20, 1'000'000);
    settings.rgbGainMode = std::clamp(saved.value("rgbGainMode", 0).toInt(), 0, 2);
    settings.rgbGainDb = std::clamp(saved.value("rgbGainDb", 6.0).toDouble(), 0.0, 24.0);
    settings.rgbAutoGainMaxDb = std::clamp(saved.value("rgbAutoGainMaxDb", 12.0).toDouble(), 0.0, 24.0);
    settings.rgbPreviewGamma = std::clamp(saved.value("rgbPreviewGamma", 2.2).toDouble(), 1.0, 3.0);
    settings.rgbPreviewRed = std::clamp(saved.value("rgbPreviewRed", 1.0).toDouble(), 0.25, 4.0);
    settings.rgbPreviewBlue = std::clamp(saved.value("rgbPreviewBlue", 1.0).toDouble(), 0.25, 4.0);
    settings.rgbBrightnessMonitoring = saved.value("rgbBrightnessMonitoring", true).toBool();
    if (!settings.recordEvents && !settings.recordRgb) settings.recordEvents = true;
    return settings;
}

void saveSettings(const Settings &settings) {
    QSettings saved("BirdHKE", "DVXplorerRecorder");
    saved.setValue("outputDirectory", settings.outputDirectory);
    saved.setValue("contrastOn", settings.contrastOn);
    saved.setValue("contrastOff", settings.contrastOff);
    saved.setValue("previewIntervalMs", settings.previewIntervalMs);
    saved.setValue("performanceMonitoring", settings.performanceMonitoring);
    saved.setValue("temperatureMonitoring", settings.temperatureMonitoring);
    saved.setValue("storageMonitoring", settings.storageMonitoring);
    saved.setValue("rgbSerial", settings.rgbSerial);
    saved.setValue("recordEvents", settings.recordEvents);
    saved.setValue("recordRgb", settings.recordRgb);
    saved.setValue("rgbManualExposure", settings.rgbManualExposure);
    saved.setValue("rgbUltraShortExposure", settings.rgbUltraShortExposure);
    saved.setValue("rgbExposureUs", settings.rgbExposureUs);
    saved.setValue("rgbFrameRateLimitFps", settings.rgbFrameRateLimitFps);
    saved.setValue("powerMonitoring", settings.powerMonitoring);
    saved.setValue("upsHatBMonitoring", settings.upsHatBMonitoring);
    saved.setValue("rgbAutoExposure", settings.rgbAutoExposure);
    saved.setValue("rgbAutoExposureMaxUs", settings.rgbAutoExposureMaxUs);
    saved.setValue("rgbGainMode", settings.rgbGainMode);
    saved.setValue("rgbGainDb", settings.rgbGainDb);
    saved.setValue("rgbAutoGainMaxDb", settings.rgbAutoGainMaxDb);
    saved.setValue("rgbPreviewGamma", settings.rgbPreviewGamma);
    saved.setValue("rgbPreviewRed", settings.rgbPreviewRed);
    saved.setValue("rgbPreviewBlue", settings.rgbPreviewBlue);
    saved.setValue("rgbBrightnessMonitoring", settings.rgbBrightnessMonitoring);
}

fs::path nativePath(const QString &path) {
    return fs::path(path.toUtf8().constData());
}

QString utcNow() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

QString groupedCount(quint64 value) {
    QString digits = QString::number(value);
    for (int index = digits.size() - 3; index > 0; index -= 3) {
        digits.insert(index, ',');
    }
    return digits;
}

std::optional<double> readNumber(const char *path, double divisor = 1.0) {
    std::ifstream file(path);
    double value = 0;
    if (file >> value) {
        return value / divisor;
    }
    return std::nullopt;
}

std::optional<double> recorderThreadCpuSeconds() {
    timespec cpu{};
    if (::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu) != 0) return std::nullopt;
    return cpu.tv_sec + cpu.tv_nsec / 1'000'000'000.0;
}

struct UsbLink {
    std::string port;
    double speedMbps = 0;
};

std::optional<UsbLink> dvxplorerUsbLink(const std::string &cameraName) {
    constexpr std::string_view prefix = "DVXplorer_";
    if (!cameraName.starts_with(prefix)) return std::nullopt;
    const std::string serial(cameraName.substr(prefix.size()));
    std::error_code error;
    fs::directory_iterator devices("/sys/bus/usb/devices", error);
    if (error) return std::nullopt;
    for (; devices != fs::directory_iterator{}; devices.increment(error)) {
        if (error) break;
        const auto &device = *devices;
        const auto readToken = [&](const char *name) {
            std::ifstream file(device.path() / name);
            std::string value;
            file >> value;
            return value;
        };
        if (readToken("idVendor") != "152a" || readToken("idProduct") != "8419"
            || readToken("serial") != serial) continue;
        const auto path = (device.path() / "speed").string();
        const auto speed = readNumber(path.c_str());
        if (speed) return UsbLink{device.path().filename().string(), *speed};
    }
    return std::nullopt;
}

std::optional<double> residentMemoryMiB() {
    std::ifstream file("/proc/self/statm");
    unsigned long long pages = 0, resident = 0;
    const long pageSize = sysconf(_SC_PAGESIZE);
    if (pageSize > 0 && (file >> pages >> resident)) {
        return static_cast<double>(resident) * pageSize / (1024.0 * 1024.0);
    }
    return std::nullopt;
}

std::optional<unsigned long long> writtenBytes() {
    std::ifstream file("/proc/self/io");
    std::string key;
    unsigned long long value = 0;
    while (file >> key >> value) {
        if (key == "write_bytes:") {
            return value;
        }
    }
    return std::nullopt;
}

struct CpuTicks {
    unsigned long long busy = 0;
    unsigned long long total = 0;
};

std::optional<CpuTicks> systemCpuTicks() {
    std::ifstream file("/proc/stat");
    std::string label;
    unsigned long long user = 0, nice = 0, system = 0, idle = 0, iowait = 0;
    unsigned long long irq = 0, softirq = 0, steal = 0;
    if (file >> label >> user >> nice >> system >> idle >> iowait >> irq >> softirq >> steal
        && label == "cpu") {
        const auto busy = user + nice + system + irq + softirq + steal;
        return CpuTicks{busy, busy + idle + iowait};
    }
    return std::nullopt;
}

std::string csvNumber(const std::optional<double> value, int precision = 2) {
    if (!value || !std::isfinite(*value)) {
        return {};
    }
    std::ostringstream text;
    text << std::fixed << std::setprecision(precision) << *value;
    return text.str();
}

std::optional<std::pair<double, double>> dirtyAndWritebackMiB() {
    std::ifstream file("/proc/meminfo");
    std::string name, units;
    unsigned long long amount = 0;
    std::optional<double> dirty, writeback;
    while (file >> name >> amount >> units) {
        if (name == "Dirty:") dirty = amount / 1024.0;
        if (name == "Writeback:") writeback = amount / 1024.0;
        if (dirty && writeback) return std::pair{*dirty, *writeback};
    }
    return std::nullopt;
}

std::optional<double> ioPressureSomeAvg10() {
    std::ifstream file("/proc/pressure/io");
    std::string line;
    if (!std::getline(file, line) || !line.starts_with("some ")) return std::nullopt;
    const auto pos = line.find("avg10=");
    if (pos == std::string::npos) return std::nullopt;
    try {
        return std::stod(line.substr(pos + 6));
    }
    catch (...) {
        return std::nullopt;
    }
}

fs::path blockDeviceSysfsPath(const fs::path &directory) {
    struct stat details{};
    if (::stat(directory.c_str(), &details) != 0) return {};
    return fs::path("/sys/dev/block") /
        (std::to_string(major(details.st_dev)) + ":" + std::to_string(minor(details.st_dev)));
}

std::string storageDevice(const fs::path &directory) {
    const auto sysDevice = blockDeviceSysfsPath(directory);
    if (sysDevice.empty()) return "unknown";
    std::error_code error;
    const auto resolved = fs::canonical(sysDevice, error);
    return error ? "unknown" : resolved.filename().string();
}

struct BlockStats {
    unsigned long long writesCompleted = 0;
    unsigned long long sectorsWritten = 0;
    unsigned long long writeMillis = 0;
    unsigned long long inFlight = 0;
    unsigned long long ioMillis = 0;
};

std::optional<BlockStats> readBlockStats(const fs::path &path) {
    if (path.empty()) return std::nullopt;
    std::ifstream file(path);
    unsigned long long fields[11]{};
    for (auto &field : fields) {
        if (!(file >> field)) return std::nullopt;
    }
    return BlockStats{fields[4], fields[6], fields[7], fields[8], fields[9]};
}

qint64 completedFileSize(const fs::path &file) {
    std::error_code error;
    const auto bytes = fs::file_size(file, error);
    return error ? -1 : static_cast<qint64>(bytes);
}

// The worker owns USB capture and the optional AEDAT4 writer. No camera/writer method runs
// on the GUI thread. A single latest-frame slot prevents preview backpressure.
class Recorder final : public QObject {
    Q_OBJECT

public:
    explicit Recorder(Settings initial, bool previewEnabled = true)
        : initial_(std::move(initial)), previewEnabled_(previewEnabled) {}

    void launch() {
        thread_ = std::thread([this] { run(); });
    }

    ~Recorder() override {
        {
            std::lock_guard lock(commandsMutex_);
            quit_ = true;
        }
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    void apply(Settings settings) {
        std::lock_guard lock(commandsMutex_);
        apply_ = std::move(settings);
    }

    void start(Settings settings) {
        std::lock_guard lock(commandsMutex_);
        start_ = std::move(settings);
    }

    void stop() {
        std::lock_guard lock(commandsMutex_);
        stop_ = true;
    }

    void selectPreview(bool rgb) {
        std::lock_guard lock(commandsMutex_);
        previewSelection_ = rgb;
    }

    void setEventPreviewWindowMs(int millis) {
        eventPreviewWindowUs_.store(millis * 1000, std::memory_order_relaxed);
    }

    bool takePreview(QImage &image) {
        QMutexLocker lock(&previewMutex_);
        if (latestPreview_.isNull()) {
            return false;
        }
        image = std::move(latestPreview_);
        latestPreview_ = {};
        return true;
    }

    bool takeRgbPreview(QImage &image) {
        QMutexLocker lock(&rgbPreviewMutex_);
        if (latestRgbPreview_.isNull()) return false;
        image = std::move(latestRgbPreview_);
        latestRgbPreview_ = {};
        return true;
    }

signals:
    void cameraStatus(const QString &message, bool ready);
    void recordingState(bool recording, const QString &message);
    void settingsApplied(bool success, const QString &message);
    void statistics(quint64 events, quint64 triggers);
    void monitoring(const QString &message);
    void rgbStatistics(quint64 frames, quint64 missing, quint64 incomplete);
    void rgbCameraStatus(const QString &message);
    void idleTriggerEdges(quint64 falling, quint64 rising);
    void rgbImageStatus(const QString &message);

private:
    void publishRgbPreview(RgbRecorder::Preview frame) {
        if (!previewEnabled_) return;
        if (!frame.width || !frame.height || frame.rgb.empty()) return;
        QImage borrowed(frame.rgb.data(), static_cast<int>(frame.width),
            static_cast<int>(frame.height), static_cast<int>(frame.width * 3), QImage::Format_RGB888);
        QImage owned = borrowed.copy();
        QMutexLocker lock(&rgbPreviewMutex_);
        latestRgbPreview_ = std::move(owned);
    }

    struct Commands {
        std::optional<Settings> apply;
        std::optional<Settings> start;
        std::optional<bool> previewRgb;
        bool stop = false;
        bool quit = false;
    };

    Commands popCommands() {
        std::lock_guard lock(commandsMutex_);
        Commands commands{std::move(apply_), std::move(start_), std::move(previewSelection_), stop_, quit_};
        apply_.reset();
        start_.reset();
        previewSelection_.reset();
        stop_ = false;
        return commands;
    }

    static void configure(dv::io::camera::DVXplorer &camera, const Settings &settings) {
        camera.setContrastThresholdOn(settings.contrastOn);
        camera.setContrastThresholdOff(settings.contrastOff);
        // Both edges are retained for later alignment with the RGB shutter/trigger.
        camera.setDetectorRisingEdges(true);
        camera.setDetectorFallingEdges(true);
        camera.setDetectorRunning(true);
    }

    struct Session {
        fs::path directory;
        fs::path file;
        Settings settings;
        QString cameraName;
        QString startUtc;
        QString endUtc;
        quint64 events = 0;
        quint64 triggers = 0;
        quint64 discardedPreviewTriggers = 0;
        fs::path monitorFile;
        QString monitorError;
        fs::path reportFile;
        QString reportError;
        std::string storageDeviceName;
        std::optional<double> finalizeMs;
        quint64 peakEventsPerSecond = 0;
        quint64 peakEventsPer10Ms = 0;
        std::optional<double> maxCaptureLagMs;
        quint64 captureLagEpisodes50Ms = 0;
        std::optional<UsbLink> dvUsbLink;
        RgbRecorder::Summary rgb;
        fs::path rgbRawFile;
        fs::path rgbIndexFile;
        fs::path rgbExposureFile;
        ExposureSync exposureSync;
    };

    static QString rgbImageText(const RgbRecorder::Summary &rgb) {
        const auto text = [](const std::optional<double> &value) {
            return value ? QString::number(*value, 'f', 1) : QString("unavailable");
        };
        QString result = QString("RGB exposure: %1 us | Gain: %2 dB")
            .arg(text(rgb.lastExposureUs), text(rgb.lastGainDb));
        const auto &b = rgb.latestBrightness;
        if (b.samples) result += QString(" | Raw mean: %1/255 | Dark: %2% | Bright: %3%")
            .arg(double(b.sum) / b.samples, 0, 'f', 1)
            .arg(100.0 * b.dark / b.samples, 0, 'f', 1)
            .arg(100.0 * b.bright / b.samples, 0, 'f', 1);
        return result;
    }

    static void saveMetadata(const Session &session, const QString &state, const QString &error = {}) {
        const auto optionalRgb = [&](const std::optional<double> &v) {
            return session.settings.recordRgb && v ? QJsonValue(*v) : QJsonValue();
        };
        QJsonArray histogram;
        const auto &brightness = session.rgb.brightness;
        if (brightness.samples) for (auto count : brightness.histogram)
            histogram.append(QJsonValue(static_cast<qint64>(count)));
        QJsonObject json{
            {"format", session.settings.recordEvents
                ? (session.settings.recordRgb ? "AEDAT4+RGB_RAW" : "AEDAT4") : "RGB_RAW"},
            {"camera", session.cameraName},
            {"record_events", session.settings.recordEvents},
            {"record_rgb", session.settings.recordRgb},
            {"recording_state", state},
            {"start_utc", session.startUtc},
            {"end_utc", state == "recording" ? QString{} : session.endUtc},
            {"event_count", static_cast<qint64>(session.events)},
            {"trigger_count", static_cast<qint64>(session.triggers)},
            {"contrast_on", session.settings.contrastOn},
            {"contrast_off", session.settings.contrastOff},
            {"rgb_manual_exposure", session.settings.rgbManualExposure},
            {"rgb_ultra_short_exposure", session.settings.rgbUltraShortExposure},
            {"rgb_exposure_us_requested", session.settings.rgbManualExposure
                ? QJsonValue(session.settings.rgbExposureUs) : QJsonValue()},
            {"rgb_exposure_us_camera_reported", session.settings.recordRgb && session.rgb.appliedExposureUs > 0
                ? QJsonValue(session.rgb.appliedExposureUs) : QJsonValue()},
            {"rgb_frame_rate_fps_camera_reported", session.settings.recordRgb
                ? QJsonValue(session.rgb.appliedFrameRateFps) : QJsonValue()},
            {"rgb_frame_rate_limit_fps", session.settings.rgbFrameRateLimitFps},
            {"rgb_auto_exposure", session.settings.rgbAutoExposure},
            {"rgb_auto_exposure_max_us", session.settings.rgbAutoExposureMaxUs},
            {"rgb_gain_mode", session.settings.rgbGainMode == 1 ? "fixed" : session.settings.rgbGainMode == 2 ? "auto" : "camera unchanged"},
            {"rgb_gain_db_requested", session.settings.rgbGainMode == 1 ? QJsonValue(session.settings.rgbGainDb) : QJsonValue()},
            {"rgb_auto_gain_max_db", session.settings.rgbAutoGainMaxDb},
            {"rgb_gain_db_at_start", optionalRgb(session.rgb.appliedGainDb)},
            {"rgb_gain_db_sampled_min", optionalRgb(session.rgb.minGainDb)},
            {"rgb_gain_db_sampled_max", optionalRgb(session.rgb.maxGainDb)},
            {"rgb_gain_db_last", optionalRgb(session.rgb.lastGainDb)},
            {"rgb_exposure_us_sampled_min", optionalRgb(session.rgb.minExposureUs)},
            {"rgb_exposure_us_sampled_max", optionalRgb(session.rgb.maxExposureUs)},
            {"rgb_exposure_us_last", optionalRgb(session.rgb.lastExposureUs)},
            {"rgb_preview_gamma", session.settings.rgbPreviewGamma},
            {"rgb_preview_red_multiplier", session.settings.rgbPreviewRed},
            {"rgb_preview_blue_multiplier", session.settings.rgbPreviewBlue},
            {"rgb_brightness_monitoring", session.settings.rgbBrightnessMonitoring},
            {"rgb_brightness_sampled_frames", static_cast<qint64>(brightness.frames)},
            {"rgb_brightness_samples", static_cast<qint64>(brightness.samples)},
            {"rgb_raw_mean", brightness.samples ? QJsonValue(double(brightness.sum) / brightness.samples) : QJsonValue()},
            {"rgb_raw_dark_percent_le_5", brightness.samples ? QJsonValue(100.0 * brightness.dark / brightness.samples) : QJsonValue()},
            {"rgb_raw_bright_percent_ge_250", brightness.samples ? QJsonValue(100.0 * brightness.bright / brightness.samples) : QJsonValue()},
            {"rgb_raw_histogram_16_bins", histogram},
            {"preview_interval_ms", session.settings.previewIntervalMs},
            {"performance_monitoring", session.settings.performanceMonitoring},
            {"temperature_monitoring", session.settings.temperatureMonitoring},
            {"storage_monitoring", session.settings.storageMonitoring},
            {"power_monitoring", session.settings.powerMonitoring},
            {"ups_hat_b_monitoring", session.settings.powerMonitoring && session.settings.upsHatBMonitoring},
            {"storage_device", QString::fromStdString(session.storageDeviceName)},
            {"session_folder", QString::fromStdString(session.directory.filename().string())},
            {"aedat_file", session.settings.recordEvents
                ? QString::fromStdString(session.file.filename().string()) : QString{}},
            {"aedat_bytes", session.settings.recordEvents
                ? QJsonValue(completedFileSize(session.file)) : QJsonValue()},
            {"writer_finalize_ms", session.finalizeMs
                ? QJsonValue(*session.finalizeMs) : QJsonValue()},
            {"peak_events_per_second", static_cast<qint64>(session.peakEventsPerSecond)},
            {"peak_events_per_10ms", static_cast<qint64>(session.peakEventsPer10Ms)},
            {"capture_lag_episodes_over_50ms", session.settings.recordEvents
                && (session.settings.performanceMonitoring || session.settings.storageMonitoring)
                    ? QJsonValue(static_cast<qint64>(session.captureLagEpisodes50Ms)) : QJsonValue()},
            {"dv_usb_port", session.dvUsbLink
                ? QString::fromStdString(session.dvUsbLink->port) : QString{}},
            {"dv_usb_speed_mbps", session.dvUsbLink
                ? QJsonValue(session.dvUsbLink->speedMbps) : QJsonValue()},
            {"event_loss_count_available", false},
            {"rgb_camera", session.settings.recordRgb ? "MER2-302-56U3C" : ""},
            {"rgb_pixel_format", session.settings.recordRgb ? "BayerRG8" : ""},
            {"rgb_camera_timestamp_units", session.settings.recordRgb ? "native_ticks_unscaled" : ""},
            {"rgb_serial", QString::fromStdString(session.rgb.serial)},
            {"rgb_start_utc", QString::fromStdString(session.rgb.startUtc)},
            {"rgb_end_utc", QString::fromStdString(session.rgb.endUtc)},
            {"rgb_width", static_cast<int>(session.rgb.width)},
            {"rgb_height", static_cast<int>(session.rgb.height)},
            {"rgb_frames", static_cast<qint64>(session.rgb.frames)},
            {"rgb_shutdown_frames_received", static_cast<qint64>(session.rgb.shutdownFramesReceived)},
            {"rgb_acquisition_stop_succeeded", session.rgb.acquisitionStopSucceeded},
            {"rgb_shutdown_drain_completed", session.rgb.shutdownDrainCompleted},
            {"discarded_preview_triggers", static_cast<qint64>(session.discardedPreviewTriggers)},
            {"rgb_missing_frame_ids", static_cast<qint64>(session.rgb.missingFrameIds)},
            {"rgb_incomplete_frames", static_cast<qint64>(session.rgb.incompleteFrames)},
            {"rgb_queue_overflows", static_cast<qint64>(session.rgb.queueOverflows)},
            {"rgb_max_queue_depth", static_cast<qint64>(session.rgb.maxQueueDepth)},
            {"rgb_bytes", static_cast<qint64>(session.rgb.bytes)},
            {"rgb_error", QString::fromStdString(session.rgb.error)},
            {"rgb_raw_file", QString::fromStdString(session.rgbRawFile.filename().string())},
            {"rgb_frame_index", QString::fromStdString(session.rgbIndexFile.filename().string())},
            {"rgb_exposure_windows_file", QString::fromStdString(session.rgbExposureFile.filename().string())},
            {"exposure_start_edges", static_cast<qint64>(session.exposureSync.starts)},
            {"exposure_end_edges", static_cast<qint64>(session.exposureSync.ends)},
            {"complete_exposure_windows", static_cast<qint64>(session.exposureSync.completeWindows)},
            {"unmatched_exposure_end_edges", static_cast<qint64>(session.exposureSync.unmatchedEnds)},
            {"repeated_exposure_start_edges", static_cast<qint64>(session.exposureSync.repeatedStarts)},
            {"invalid_exposure_durations", static_cast<qint64>(session.exposureSync.invalidDurations)},
            {"zero_duration_exposure_windows", static_cast<qint64>(session.exposureSync.zeroDurationWindows)},
            {"open_exposure_window_at_stop", session.exposureSync.pendingStartUs.has_value()},
            {"max_relative_capture_lag_ms", session.maxCaptureLagMs
                ? QJsonValue(*session.maxCaptureLagMs) : QJsonValue()},
            {"monitor_csv", session.monitorFile.empty()
                ? QString{} : QString::fromStdString(session.monitorFile.filename().string())},
            {"monitor_error", session.monitorError},
            {"report_md", session.reportFile.empty()
                ? QString{} : QString::fromStdString(session.reportFile.filename().string())},
            {"report_error", session.reportError},
            {"error", error}
        };
        const QString sidecar = QString::fromStdString((session.directory / "session.json").string());
        QSaveFile file(sidecar);
        if (!file.open(QIODevice::WriteOnly)) {
            throw std::runtime_error("Cannot open recording metadata file");
        }
        const QByteArray bytes = QJsonDocument(json).toJson(QJsonDocument::Indented);
        if (file.write(bytes) != bytes.size() || !file.commit()) {
            throw std::runtime_error("Cannot save recording metadata file");
        }
    }

    static void saveReport(const Session &session, const QString &state, const QString &reason = {}) {
        struct MetricAggregate {
            quint64 samples = 0;
            double minimum = 0, maximum = 0, sum = 0;

            void add(double value) {
                if (samples == 0) minimum = maximum = value;
                else {
                    minimum = std::min(minimum, value);
                    maximum = std::max(maximum, value);
                }
                ++samples;
                sum += value;
            }
        };
        static const QMap<QString, QString> labels{
            {"elapsed_s", "Elapsed time (s)"},
            {"events_total", "Recorded events, cumulative"},
            {"triggers_total", "Recorded triggers, cumulative"},
            {"event_rate_eps", "Recorded events per host second"},
            {"peak_10ms_event_rate_eps", "Highest 10 ms camera-time event rate in interval (events/s)"},
            {"trigger_rate_hz", "Recorded triggers per host second"},
            {"app_cpu_pct_total_capacity", "App CPU (% of all online cores)"},
            {"recorder_thread_cpu_pct_one_core", "Recorder worker CPU (% of one core)"},
            {"system_cpu_pct", "Whole Pi CPU (%)"},
            {"dv_usb_speed_mbps", "DVXplorer negotiated USB link (Mb/s)"},
            {"app_resident_ram_mib", "App RAM resident (MiB)"},
            {"cpu_freq_mhz", "CPU 0 frequency (MHz)"},
            {"max_capture_loop_gap_ms", "Longest capture-loop gap (ms)"},
            {"temperature_c", "Pi SoC temperature (C)"},
            {"free_disk_mib", "Free space on output filesystem (MiB)"},
            {"aedat_file_growth_mib_s", "AEDAT4 file growth (MiB/s)"},
            {"process_write_mib_s", "App write bytes charged by Linux (MiB/s)"},
            {"slowest_aedat_write_ms", "Slowest AEDAT4 writer call (ms)"},
            {"writer_time_ms", "Time in AEDAT4 writer calls per sample (ms)"},
            {"dirty_mib", "System dirty memory (MiB)"},
            {"writeback_mib", "System writeback memory (MiB)"},
            {"io_psi_some_avg10", "System I/O pressure, some avg10 (%)"},
            {"storage_device_write_mib_s", "Storage-device completed writes (MiB/s)"},
            {"device_io_busy_pct", "Storage-device busy time (%)"},
            {"device_avg_write_latency_ms", "Device mean completed-write latency (ms)"},
            {"device_inflight_ios", "Device I/O requests in flight at sample"},
            {"writer_finalize_ms", "AEDAT4 writer finalization (ms)"},
            {"peak_events_per_second", "Peak recorded events in a camera-timestamp second"},
            {"relative_capture_lag_ms", "Relative capture lag (ms)"},
            {"max_relative_capture_lag_interval_ms", "Worst relative capture lag in interval (ms)"},
            {"capture_lag_episodes_50ms_total", "Relative lag episodes >=50 ms, cumulative"},
            {"lost_events_total", "Lost events, cumulative"},
            {"lost_events_per_s", "Lost events per second"},
            {"rgb_frames_total", "RGB frames written, cumulative"},
            {"rgb_frame_rate_hz", "RGB frames written per host second"},
            {"rgb_raw_mib_s", "RGB raw bytes written (MiB/s)"},
            {"rgb_missing_frame_ids", "RGB missing frame IDs, cumulative"},
            {"rgb_incomplete_frames", "RGB incomplete frames, cumulative"},
            {"rgb_queue_overflows", "RGB writer queue overflows, cumulative"},
            {"rgb_queue_depth", "RGB writer queue occupancy (frames)"},
            {"rgb_max_queue_depth", "RGB writer queue high-water mark (frames)"},
            {"pi_supply_voltage_v", "Pi 5 V supply (V)"},
            {"usb_fan_limit_ma", "Configured USB/fan current limit (mA)"},
            {"pi_supply_below_4_8v", "Pi supply below 4.8 V (0/1)"},
            {"pi_undervoltage_active", "Pi undervoltage active (0/1)"},
            {"pi_undervoltage_since_boot", "Pi undervoltage seen since boot (0/1)"},
            {"pi_throttling_active", "Pi throttling active (0/1)"},
            {"pi_throttling_since_boot", "Pi throttling seen since boot (0/1)"},
            {"usb_device_removals_total", "USB device removals since monitor start"},
            {"pi_throttle_flags", "Pi firmware status bitmask (decimal)"},
            {"ups_battery_voltage_v", "UPS battery bus voltage (V)"},
            {"ups_battery_current_a", "UPS battery current (A, negative = discharge)"},
            {"ups_battery_power_w", "UPS battery power (W, negative = discharge)"},
            {"ups_battery_level_est_pct", "UPS battery level, voltage estimate (%)"},
            {"power_sample_age_ms", "Age of latest power sample (ms)"},
            {"rgb_exposure_us_latest", "Latest camera-reported RGB exposure (us)"},
            {"rgb_gain_db_latest", "Latest camera-reported RGB gain (dB)"},
            {"rgb_raw_mean_latest", "Latest sampled raw Bayer mean (0–255)"},
            {"rgb_raw_dark_pct_latest", "Latest sampled near-black Bayer pixels (%)"},
            {"rgb_raw_bright_pct_latest", "Latest sampled near-white Bayer pixels (%)"}
        };

        QStringList columns;
        QVector<MetricAggregate> aggregates;
        quint64 sampleRows = 0;
        QString firstSampleUtc, lastSampleUtc, csvReadError;
        QStringList peakSampleValues;
        double peakSampleRate = -1;
        if (!session.monitorFile.empty()) {
            QFile csv(QString::fromStdString(session.monitorFile.string()));
            if (!csv.open(QIODevice::ReadOnly | QIODevice::Text)) {
                csvReadError = "Could not read monitoring CSV: " + csv.errorString();
            }
            else {
                QTextStream input(&csv);
                columns = input.readLine().split(',', Qt::KeepEmptyParts);
                if (columns.size() < 2 || columns.front() != "utc") {
                    csvReadError = "Monitoring CSV header is missing or invalid";
                    columns.clear();
                }
                else {
                    aggregates.resize(columns.size());
                    const qsizetype rateColumn = columns.indexOf("event_rate_eps");
                    while (!input.atEnd()) {
                        const QStringList values = input.readLine().split(',', Qt::KeepEmptyParts);
                        if (values.size() != columns.size()) continue;
                        if (firstSampleUtc.isEmpty()) firstSampleUtc = values.front();
                        lastSampleUtc = values.front();
                        ++sampleRows;
                        for (qsizetype index = 1; index < columns.size(); ++index) {
                            bool valid = false;
                            const double value = values.at(index).toDouble(&valid);
                            if (valid && std::isfinite(value)) aggregates[index].add(value);
                        }
                        if (rateColumn >= 0) {
                            bool valid = false;
                            const double rate = values.at(rateColumn).toDouble(&valid);
                            if (valid && std::isfinite(rate) && rate > peakSampleRate) {
                                peakSampleRate = rate;
                                peakSampleValues = values;
                            }
                        }
                    }
                    if (input.status() != QTextStream::Ok) {
                        csvReadError = "Monitoring CSV read failed";
                    }
                }
            }
        }

        QStringList report{
            "# Camera recording report", "",
            QString("- Recording folder: `%1`").arg(QString::fromStdString(session.directory.filename().string())),
            QString("- Event file: %1").arg(session.settings.recordEvents ? "`events.aedat4`" : "not recorded"),
            QString("- Sources: %1").arg(session.settings.recordEvents && session.settings.recordRgb
                ? "DVXplorer events + Daheng RGB" : session.settings.recordEvents
                    ? "DVXplorer events" : "Daheng RGB"),
            QString("- DVXplorer camera: %1").arg(session.settings.recordEvents
                ? session.cameraName : "not recorded"),
            QString("- Outcome: %1").arg(state),
            QString("- Start (UTC): %1").arg(session.startUtc),
            QString("- End (UTC): %1").arg(session.endUtc),
            QString("- Report generated (UTC): %1").arg(utcNow()),
            QString("- Recorded events: %1").arg(session.settings.recordEvents
                ? groupedCount(session.events) : "not recorded"),
            QString("- Recorded triggers: %1").arg(session.settings.recordEvents
                ? groupedCount(session.triggers) : "not recorded"),
            QString("- RGB camera: %1").arg(session.settings.recordRgb
                ? "MER2-302-56U3C (" + QString::fromStdString(session.rgb.serial) + ")"
                : "not recorded"),
            QString("- RGB frames: %1").arg(session.settings.recordRgb
                ? groupedCount(session.rgb.frames) : "not recorded"),
            QString("- RGB exposure mode / requested time: %1 / %2").arg(
                !session.settings.recordRgb ? "not recorded" : !session.settings.rgbManualExposure
                    ? (session.settings.rgbAutoExposure ? "automatic (Standard)" : "camera unchanged") : session.settings.rgbUltraShortExposure ? "UltraShort" : "Standard",
                !session.settings.recordRgb ? "not recorded" : session.settings.rgbAutoExposure
                    ? QString("max %1 us").arg(session.settings.rgbAutoExposureMaxUs)
                    : !session.settings.rgbManualExposure ? "camera unchanged" : QString::number(session.settings.rgbExposureUs) + " us"),
            QString("- RGB exposure time reported by camera: %1 us (at start)")
                .arg(session.settings.recordRgb && session.rgb.appliedExposureUs > 0
                    ? QString::number(session.rgb.appliedExposureUs, 'f', 2) : "unavailable"),
            QString("- RGB frame-rate limit: %1").arg(session.settings.recordRgb
                ? (session.settings.rgbFrameRateLimitFps
                    ? QString::number(session.settings.rgbFrameRateLimitFps) + " fps" : "off")
                : "not recorded"),
            QString("- RGB missing frame IDs / incomplete frames / queue overflows: %1")
                .arg(session.settings.recordRgb
                    ? QString("%1 / %2 / %3").arg(groupedCount(session.rgb.missingFrameIds),
                        groupedCount(session.rgb.incompleteFrames), groupedCount(session.rgb.queueOverflows))
                    : "not recorded"),
            QString("- RGB writer queue high-water mark: %1 / 16 frames")
                .arg(session.settings.recordRgb ? groupedCount(session.rgb.maxQueueDepth) : "not recorded"),
            session.settings.recordRgb
                ? QString("- RGB raw / frame index: `%1` / `%2`")
                    .arg(QString::fromStdString(session.rgbRawFile.filename().string()),
                         QString::fromStdString(session.rgbIndexFile.filename().string()))
                : QString("- RGB raw / frame index: not recorded"),
            session.settings.recordRgb
                ? QString("- RGB capture start/end (UTC): %1 / %2")
                    .arg(QString::fromStdString(session.rgb.startUtc), QString::fromStdString(session.rgb.endUtc))
                : QString("- RGB capture: not recorded"),
            QString("- RGB graceful stop / drain complete / tail frames received: %1 / %2 / %3")
                .arg(session.settings.recordRgb ? (session.rgb.acquisitionStopSucceeded ? "yes" : "no") : "not recorded",
                    session.settings.recordRgb ? (session.rgb.shutdownDrainCompleted ? "yes" : "no") : "not recorded",
                    session.settings.recordRgb ? groupedCount(session.rgb.shutdownFramesReceived) : "not recorded"),
            QString("- Discarded pre-acquisition DV trigger records: %1")
                .arg(session.settings.recordRgb && session.settings.recordEvents
                    ? groupedCount(session.discardedPreviewTriggers) : "not recorded"),
            QString("- RGB exposure start/end edges in DVXplorer stream: %1 / %2")
                .arg(session.settings.recordEvents && session.settings.recordRgb
                        ? groupedCount(session.exposureSync.starts) : "not recorded",
                    session.settings.recordEvents && session.settings.recordRgb
                        ? groupedCount(session.exposureSync.ends) : "not recorded"),
            QString("- Complete exposure windows / repeated starts / unmatched ends: %1 / %2 / %3")
                .arg(session.settings.recordEvents && session.settings.recordRgb
                        ? groupedCount(session.exposureSync.completeWindows) : "not recorded",
                    session.settings.recordEvents && session.settings.recordRgb
                        ? groupedCount(session.exposureSync.repeatedStarts) : "not recorded",
                    session.settings.recordEvents && session.settings.recordRgb
                        ? groupedCount(session.exposureSync.unmatchedEnds) : "not recorded"),
            QString("- Exposure windows in DVXplorer time: %1").arg(session.rgbExposureFile.empty()
                ? "not recorded" : "`" + QString::fromStdString(session.rgbExposureFile.filename().string()) + "`"),
            QString("- Peak recorded events in a one-second camera-timestamp bin: %1")
                .arg(session.settings.recordEvents
                    ? groupedCount(session.peakEventsPerSecond) : "not recorded"),
            QString("- Peak recorded events in a 10 ms camera-timestamp bin: %1 (%2 events/s equivalent)")
                .arg(session.settings.recordEvents ? groupedCount(session.peakEventsPer10Ms) : "not recorded")
                .arg(session.settings.recordEvents ? groupedCount(session.peakEventsPer10Ms * 100) : "not recorded"),
            session.settings.recordEvents
                ? QString("- AEDAT4 size: %1 bytes").arg(completedFileSize(session.file))
                : QString("- AEDAT4: not recorded"),
            QString("- AEDAT4 writer finalization: %1 ms").arg(session.finalizeMs
                ? QString::number(*session.finalizeMs, 'f', 2) : "unavailable"),
            QString("- Max relative capture lag: %1 ms").arg(session.maxCaptureLagMs
                ? QString::number(*session.maxCaptureLagMs, 'f', 2) : "unavailable"),
            QString("- Relative lag episodes >=50 ms: %1").arg(!session.settings.recordEvents
                ? "not recorded" : (session.settings.performanceMonitoring || session.settings.storageMonitoring)
                    ? groupedCount(session.captureLagEpisodes50Ms) : "unavailable (monitoring off)"),
            QString("- DVXplorer USB link: %1").arg(session.dvUsbLink
                ? QString("%1 Mb/s (%2)").arg(session.dvUsbLink->speedMbps, 0, 'f', 0)
                    .arg(QString::fromStdString(session.dvUsbLink->port)) : "unavailable"),
            QString("- Output device: %1").arg(session.storageDeviceName.empty()
                ? "unavailable" : QString::fromStdString(session.storageDeviceName)),
            QString("- ON/OFF contrast: %1 / %2").arg(session.settings.contrastOn)
                .arg(session.settings.contrastOff),
            QString("- Preview interval: %1 ms").arg(session.settings.previewIntervalMs),
            QString("- Performance / temperature / storage monitoring: %1 / %2 / %3")
                .arg(session.settings.performanceMonitoring ? "on" : "off")
                .arg(session.settings.temperatureMonitoring ? "on" : "off")
                .arg(session.settings.storageMonitoring ? "on" : "off"),
            QString("- Power monitoring / Waveshare UPS HAT (B) telemetry: %1 / %2")
                .arg(session.settings.powerMonitoring ? "on" : "off",
                    session.settings.powerMonitoring && session.settings.upsHatBMonitoring ? "on" : "off")
        };
        if (!reason.isEmpty()) report << QString("- Interruption reason: %1").arg(reason);
        if (!session.rgb.error.empty()) report << "- RGB error: " + QString::fromStdString(session.rgb.error);
        if (!session.monitorError.isEmpty()) report << "- Monitoring error: " + session.monitorError;
        if (session.settings.recordRgb) {
            const auto num = [](const std::optional<double> &v) {
                return v ? QString::number(*v, 'f', 2) : QString("unavailable");
            };
            const auto &b = session.rgb.brightness;
            report << "" << "## RGB imaging conditions" << ""
                << QString("- Gain mode: %1").arg(session.settings.rgbGainMode == 1
                    ? QString("fixed %1 dB").arg(session.settings.rgbGainDb)
                    : session.settings.rgbGainMode == 2 ? QString("automatic, maximum %1 dB").arg(session.settings.rgbAutoGainMaxDb)
                    : QString("camera unchanged"))
                << QString("- Camera gain at start / sampled minimum / maximum / last (dB): %1 / %2 / %3 / %4")
                    .arg(num(session.rgb.appliedGainDb), num(session.rgb.minGainDb), num(session.rgb.maxGainDb), num(session.rgb.lastGainDb))
                << QString("- Camera exposure sampled minimum / maximum / last (us): %1 / %2 / %3")
                    .arg(num(session.rgb.minExposureUs), num(session.rgb.maxExposureUs), num(session.rgb.lastExposureUs))
                << QString("- Preview gamma / red multiplier / blue multiplier: %1 / %2 / %3 (display only)")
                    .arg(session.settings.rgbPreviewGamma).arg(session.settings.rgbPreviewRed).arg(session.settings.rgbPreviewBlue)
                << QString("- Raw brightness diagnostic frames: %1").arg(groupedCount(b.frames));
            if (b.samples) {
                report << QString("- Raw Bayer mean: %1 / 255").arg(double(b.sum) / b.samples, 0, 'f', 2)
                    << QString("- Near-black samples (0–5): %1%").arg(100.0 * b.dark / b.samples, 0, 'f', 2)
                    << QString("- Near-white samples (250–255): %1%").arg(100.0 * b.bright / b.samples, 0, 'f', 2)
                    << "" << "| Raw value range | Sampled pixels |" << "| --- | ---: |";
                for (std::size_t i = 0; i < b.histogram.size(); ++i)
                    report << QString("| %1–%2 | %3 |").arg(static_cast<int>(i * 16)).arg(static_cast<int>(i * 16 + 15)).arg(groupedCount(b.histogram[i]));
            }
            else report << "- Raw brightness: unavailable (disabled or no valid frames).";
            report << "" << "Brightness is sampled from uncorrected Bayer pixels approximately once per second; near-black and near-white fractions are indicators, not absolute exposure quality. Camera readbacks are sampled, not per-frame metadata. Gamma and white balance multipliers affect the preview only.";
        }
        if (session.settings.recordEvents && session.settings.recordRgb) {
            const auto &sync = session.exposureSync;
            const bool invalidSequence = sync.repeatedStarts || sync.unmatchedEnds || sync.invalidDurations;
            const bool countMismatch = sync.completeWindows + 2 < session.rgb.frames
                || session.rgb.frames + 2 < sync.completeWindows;
            const QString syncStatus = !sync.completeWindows ? "no complete exposure markers detected"
                : invalidSequence ? "edge sequence contains anomalies"
                : countMismatch ? "exposure-window count differs from saved RGB frame count"
                : "edge sequence plausible; frame-to-window matching still requires validation";
            report << "" << "## RGB–event exposure synchronization" << ""
                << QString("- Status: %1").arg(syncStatus)
                << QString("- Complete windows: %1; RGB frames saved: %2")
                    .arg(groupedCount(sync.completeWindows), groupedCount(session.rgb.frames))
                << QString("- Invalid durations: %1; open start at stop: %2")
                    .arg(groupedCount(sync.invalidDurations), sync.pendingStartUs ? "yes" : "no")
                << QString("- Windows with both edges on one DVX timestamp: %1")
                    .arg(groupedCount(sync.zeroDurationWindows))
                << QString("- Observed window duration minimum / maximum: %1 / %2 us")
                    .arg(sync.shortestWindowUs ? QString::number(*sync.shortestWindowUs) : "unavailable",
                        sync.longestWindowUs ? QString::number(*sync.longestWindowUs) : "unavailable")
                << "A recording can contain an incomplete exposure at either boundary. Zero-width timestamp windows can result from coarse timestamp resolution, especially with UltraShort exposure; they do not measure a zero physical exposure. Check the frame index and exposure-window CSV before pairing frames with events.";
        }
        report << "" << "## Monitoring samples" << "";
        if (session.monitorFile.empty()) {
            report << "No monitoring CSV was created (monitoring was disabled or CSV creation failed).";
        }
        else {
            report << QString("- Full time series: `%1`")
                .arg(QString::fromStdString(session.monitorFile.filename().string()))
                << QString("- Valid sample rows: %1").arg(sampleRows);
            if (!firstSampleUtc.isEmpty()) {
                report << QString("- First/last sample (UTC): %1 / %2")
                    .arg(firstSampleUtc, lastSampleUtc);
            }
            if (!csvReadError.isEmpty()) report << "- CSV read error: " + csvReadError;
        }
        if (!columns.isEmpty()) {
            report << "" << "| Metric | Samples | Minimum | Mean | Maximum |"
                << "| --- | ---: | ---: | ---: | ---: |";
            for (qsizetype index = 1; index < columns.size(); ++index) {
                if (columns.at(index) == "loss_count_status" || columns.at(index) == "pi_throttle_flags") continue;
                const auto &value = aggregates.at(index);
                const QString name = labels.value(columns.at(index), columns.at(index));
                if (value.samples == 0) {
                    report << QString("| %1 | 0 | unavailable | unavailable | unavailable |").arg(name);
                }
                else {
                    report << QString("| %1 | %2 | %3 | %4 | %5 |")
                        .arg(name).arg(value.samples)
                        .arg(value.minimum, 0, 'f', columns.at(index) == "pi_supply_voltage_v" ? 3 : 2)
                        .arg(value.sum / value.samples, 0, 'f', columns.at(index) == "pi_supply_voltage_v" ? 3 : 2)
                        .arg(value.maximum, 0, 'f', columns.at(index) == "pi_supply_voltage_v" ? 3 : 2);
                }
            }
        }
        report << "" << "## Peak event-intake interval" << "";
        if (!session.settings.recordEvents) {
            report << "Event recording was disabled for this session.";
        }
        else if (peakSampleValues.isEmpty()) {
            report << "No monitoring interval with a measured event rate is available."
                << "Enable at least one monitoring option to capture a same-interval metric snapshot.";
        }
        else {
            report << QString("- Highest monitored intake: %1 recorded events/s")
                    .arg(groupedCount(static_cast<quint64>(std::llround(peakSampleRate))))
                << QString("- Sample time (UTC): %1").arg(peakSampleValues.front())
                << "- This row contains metrics from the same approximately one-second host sampling interval."
                << "- The camera-timestamp peak listed above uses a separate one-second bin and may differ."
                << "" << "| Metric | Value during peak-intake interval |"
                << "| --- | ---: |";
            for (qsizetype index = 1; index < columns.size(); ++index) {
                const QString name = labels.value(columns.at(index), columns.at(index));
                QString value = peakSampleValues.at(index);
                if (value.isEmpty()) {
                    if (columns.at(index).startsWith("lost_events_"))
                        value = "unavailable through camera interface";
                    else if (columns.at(index) == "writer_finalize_ms")
                        value = "only measured after recording stops";
                    else
                        value = "not recorded in this interval";
                }
                report << QString("| %1 | %2 |").arg(name, value);
            }
        }
        report << "" << "## Interpretation" << ""
            << "Lost-event totals and rates are unavailable through this recorder's camera interface; blank values do not mean zero loss."
            << "File growth and Linux write counts can reflect buffering; device writes include other processes."
            << "Relative capture lag is a change from the first event batch, not absolute sensor latency."
            << "The 10 ms rate is computed from received events in fixed camera-timestamp bins, not from USB byte counts. The negotiated USB speed is a link rating, not measured traffic or proof of zero loss."
            << "Lag episodes count crossings above 50 ms; one-second latest-lag samples may miss a short spike, so compare them with the interval maximum. Device write latency and in-flight I/O include other processes."
            << "When RGB is recorded, frame IDs expose detected gaps; a zero count does not prove no sensor or transport loss."
            << "For paired recording, exposure edges are in the DVXplorer clock. Falling marks start and rising marks end if Daheng Line2 is wired active-low. The separate RGB camera ticks are not clock-synchronized; compare complete exposure windows with RGB frames and allow for partial windows at recording boundaries. An edge count alone does not prove each frame is matched. UltraShort pulses can be distorted or missed by the Daheng GPIO output and DVXplorer input."
            << "The USB/fan current limit is the boot firmware setting, not measured current. Power readings are sampled by a background worker; the age column identifies the age of a cached reading. The lowest sampled voltage is not a transient minimum. Since-boot flags can predate the recording. USB device removals include all USB devices (not interfaces) while the monitor runs; a blank means the event feed was unavailable or incomplete. A removal alone does not establish a power fault."
            << "UPS telemetry is specific to Waveshare UPS HAT (B). Battery current and power are measured on the battery side, not at the Pi 5 V input or individual USB ports. Voltage-based battery percentage is a rough estimate under load. Missing/saturated measurements remain blank."
            << "Read the monitoring CSV for individual samples and the adjacent JSON for machine-readable session metadata."
            << "";

        QSaveFile output(QString::fromStdString(session.reportFile.string()));
        if (!output.open(QIODevice::WriteOnly)) {
            throw std::runtime_error("Cannot create recording report");
        }
        const QByteArray bytes = report.join('\n').toUtf8();
        if (output.write(bytes) != bytes.size() || !output.commit()) {
            throw std::runtime_error("Cannot save recording report");
        }
    }

    void run() {
        Settings current = initial_;
        while (true) {
            { std::lock_guard lock(commandsMutex_); if (quit_) return; }

            std::optional<dv::io::MonoCameraWriter> writer;
            std::unique_ptr<RgbRecorder> rgb;
            std::unique_ptr<RgbRecorder> rgbPreview;
            struct RgbPreviewAttempt {
                std::unique_ptr<RgbRecorder> camera;
                std::string error;
            };
            std::future<RgbPreviewAttempt> rgbPreviewAttempt;
            QString rgbPreviewAttemptSerial;
            RgbCaptureOptions rgbPreviewAttemptOptions;
            std::optional<Session> session;
            std::optional<std::ofstream> monitorLog;
            std::optional<std::ofstream> exposureLog;
            std::unique_ptr<PowerMonitor> powerMonitor;
            try {
                std::unique_ptr<dv::io::camera::DVXplorer> camera;
                int eventWidth = 0, eventHeight = 0;
                std::vector<std::int64_t> eventPreviewTimes;
                std::vector<std::uint8_t> eventPreviewPolarities;
                std::optional<std::int64_t> newestPreviewTimestampUs;
                std::chrono::steady_clock::time_point lastPreviewEventArrival;
                quint64 idleFallingEdges = 0, idleRisingEdges = 0;
                auto connectCamera = [&](const Settings &settings) {
                    auto candidate = std::make_unique<dv::io::camera::DVXplorer>();
                    configure(*candidate, settings);
                    const auto resolution = candidate->getEventResolution();
                    if (!resolution || resolution->width <= 0 || resolution->height <= 0)
                        throw std::runtime_error("DVXplorer did not report an event resolution");
                    eventWidth = resolution->width;
                    eventHeight = resolution->height;
                    if (previewEnabled_) {
                        const auto pixels = size_t(eventWidth) * eventHeight;
                        eventPreviewTimes.assign(pixels, std::numeric_limits<std::int64_t>::min());
                        eventPreviewPolarities.assign(pixels, 0);
                        newestPreviewTimestampUs.reset();
                    }
                    camera = std::move(candidate);
                    idleFallingEdges = idleRisingEdges = 0;
                    emit idleTriggerEdges(0, 0);
                    emit cameraStatus(QString("Ready: %1 (%2 x %3)")
                        .arg(QString::fromStdString(camera->getCameraName()))
                        .arg(eventWidth).arg(eventHeight), true);
                };
                if (current.recordEvents) {
                    try { connectCamera(current); }
                    catch (const std::exception &e) {
                        emit cameraStatus(QString("DVXplorer unavailable: %1; retrying").arg(e.what()), false);
                    }
                }
                else emit cameraStatus("Ready: RGB recording (DVXplorer not required)", true);
                auto lastPreview = std::chrono::steady_clock::now();
                auto lastStatistics = lastPreview;
                auto lastIdleEdgeStatus = lastPreview;
                auto lastImageStatus = lastPreview - 1s;
                auto lastDiskCheck = lastPreview;
                auto lastMonitoring = lastPreview;
                auto sessionStart = lastPreview;
                auto lastLoopStart = lastPreview;
                auto nextRgbPreviewAttempt = lastPreview;
                auto nextDvAttempt = lastPreview + 2s;
                bool previewRgb = current.recordRgb && !current.recordEvents;
                const auto rgbPreviewCallback = [this](RgbRecorder::Preview frame) {
                    publishRgbPreview(std::move(frame));
                };
                auto previousCpuClock = std::clock();
                auto previousRecorderThreadCpu = recorderThreadCpuSeconds();
                const long onlineCores = std::max(1L, ::sysconf(_SC_NPROCESSORS_ONLN));
                auto previousSystemTicks = current.performanceMonitoring
                    ? systemCpuTicks() : std::optional<CpuTicks>{};
                auto previousWrittenBytes = current.storageMonitoring
                    ? writtenBytes() : std::optional<unsigned long long>{};
                quint64 previousEvents = 0, previousTriggers = 0;
                quint64 previousRgbFrames = 0, previousRgbBytes = 0;
                double maxPollGapMs = 0;
                double maxWriterCallMs = 0;
                double writerTimeMs = 0;
                std::optional<std::int64_t> firstEventTimestampUs;
                quint64 eventSecondBin = 0, eventSecondCount = 0;
                std::int64_t event10MsEndUs = 0;
                quint64 event10MsCount = 0, max10MsCountInterval = 0;
                std::optional<std::int64_t> lagBaselineTimestampUs;
                std::optional<std::int64_t> lagLastTimestampUs;
                std::chrono::steady_clock::time_point lagBaselineHost;
                std::optional<double> latestCaptureLagMs;
                std::optional<double> maxCaptureLagIntervalMs;
                bool captureLagAbove50Ms = false;
                std::optional<double> lastDiskFreeMiB;
                std::optional<std::uintmax_t> previousFileSize;
                fs::path blockStatsFile;
                std::optional<BlockStats> previousBlockStats;

                auto sampleMonitor = [&](const std::chrono::steady_clock::time_point now,
                                         const bool finalSample = false) {
                    if (!current.performanceMonitoring && !current.temperatureMonitoring
                        && !current.storageMonitoring && !current.powerMonitoring
                        && !(current.recordRgb && current.rgbBrightnessMonitoring)) {
                        return;
                    }
                    const double elapsed = std::chrono::duration<double>(now - lastMonitoring).count();
                    if (elapsed <= 0 || (!finalSample && elapsed < 1.0)) {
                        return;
                    }
                    const bool shortFinalSample = finalSample && elapsed < 0.5;
                    const auto power = powerMonitor ? powerMonitor->snapshot() : PowerSample{};
                    const auto flag = [&](unsigned bit) -> std::optional<double> {
                        if (!power.flags) return std::nullopt;
                        return (*power.flags & (1u << bit)) ? 1.0 : 0.0;
                    };
                    const auto powerAge = power.sampledAt == std::chrono::steady_clock::time_point{}
                        ? std::optional<double>{} : std::optional<double>(std::max(0.0,
                            std::chrono::duration<double, std::milli>(now - power.sampledAt).count()));
                    std::optional<double> processCpu, recorderThreadCpu, systemCpu, rssMiB, writeMiBs, frequencyMHz;
                    std::optional<double> fileMiBs, dirtyMiB, writebackMiB, ioPressure;
                    std::optional<double> deviceWriteMiBs, deviceBusyPercent, deviceWriteLatencyMs, deviceInFlight;
                    std::optional<double> temperatureC;
                    if (current.performanceMonitoring) {
                        const auto cpuNow = std::clock();
                        if (cpuNow != static_cast<std::clock_t>(-1)
                            && previousCpuClock != static_cast<std::clock_t>(-1)) {
                            processCpu = std::clamp(100.0 * (cpuNow - previousCpuClock)
                                / CLOCKS_PER_SEC / elapsed / onlineCores, 0.0, 100.0);
                        }
                        previousCpuClock = cpuNow;
                        const auto recorderCpuNow = recorderThreadCpuSeconds();
                        if (recorderCpuNow && previousRecorderThreadCpu
                            && *recorderCpuNow >= *previousRecorderThreadCpu) {
                            recorderThreadCpu = std::clamp(100.0 * (*recorderCpuNow - *previousRecorderThreadCpu)
                                / elapsed, 0.0, 100.0);
                        }
                        previousRecorderThreadCpu = recorderCpuNow;
                        const auto systemNow = systemCpuTicks();
                        if (systemNow && previousSystemTicks && systemNow->total > previousSystemTicks->total
                            && systemNow->busy >= previousSystemTicks->busy) {
                            systemCpu = 100.0 * (systemNow->busy - previousSystemTicks->busy)
                                / (systemNow->total - previousSystemTicks->total);
                        }
                        previousSystemTicks = systemNow;
                        rssMiB = residentMemoryMiB();
                        frequencyMHz = readNumber(
                            "/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", 1000.0);
                    }
                    if (current.storageMonitoring) {
                        const auto writtenNow = writtenBytes();
                        if (writtenNow && previousWrittenBytes && *writtenNow >= *previousWrittenBytes) {
                            writeMiBs = static_cast<double>(*writtenNow - *previousWrittenBytes)
                                / (1024.0 * 1024.0) / elapsed;
                        }
                        previousWrittenBytes = writtenNow;
                        if (session && session->settings.recordEvents) {
                            std::error_code error;
                            const auto bytes = fs::file_size(session->file, error);
                            if (!error) {
                                if (previousFileSize && bytes >= *previousFileSize) {
                                    fileMiBs = static_cast<double>(bytes - *previousFileSize)
                                        / (1024.0 * 1024.0) / elapsed;
                                }
                                previousFileSize = bytes;
                            }
                        }
                        if (const auto backlog = dirtyAndWritebackMiB()) {
                            dirtyMiB = backlog->first;
                            writebackMiB = backlog->second;
                        }
                        ioPressure = ioPressureSomeAvg10();
                        const auto blockNow = readBlockStats(blockStatsFile);
                        if (blockNow && previousBlockStats
                            && blockNow->sectorsWritten >= previousBlockStats->sectorsWritten
                            && blockNow->ioMillis >= previousBlockStats->ioMillis) {
                            deviceWriteMiBs = static_cast<double>(
                                blockNow->sectorsWritten - previousBlockStats->sectorsWritten)
                                * 512.0 / (1024.0 * 1024.0) / elapsed;
                            deviceBusyPercent = (blockNow->ioMillis - previousBlockStats->ioMillis)
                                / (elapsed * 10.0);
                            if (blockNow->writesCompleted > previousBlockStats->writesCompleted
                                && blockNow->writeMillis >= previousBlockStats->writeMillis) {
                                deviceWriteLatencyMs = static_cast<double>(
                                    blockNow->writeMillis - previousBlockStats->writeMillis)
                                    / (blockNow->writesCompleted - previousBlockStats->writesCompleted);
                            }
                            deviceInFlight = static_cast<double>(blockNow->inFlight);
                        }
                        previousBlockStats = blockNow;
                    }
                    if (current.temperatureMonitoring) {
                        temperatureC = readNumber("/sys/class/thermal/thermal_zone0/temp", 1000.0);
                    }
                    if (shortFinalSample) {
                        processCpu.reset();
                        recorderThreadCpu.reset();
                        systemCpu.reset();
                        fileMiBs.reset();
                        writeMiBs.reset();
                        deviceWriteMiBs.reset();
                        deviceBusyPercent.reset();
                        deviceWriteLatencyMs.reset();
                        deviceInFlight.reset();
                    }
                    const std::optional<double> eventRate = shortFinalSample || (session && !session->settings.recordEvents)
                        ? std::nullopt : std::optional<double>(session ? (session->events - previousEvents) / elapsed : 0);
                    const std::optional<double> peak10MsRate = session && session->settings.recordEvents
                        ? std::optional<double>(max10MsCountInterval * 100.0) : std::nullopt;
                    const std::optional<double> triggerRate = shortFinalSample || (session && !session->settings.recordEvents)
                        ? std::nullopt : std::optional<double>(session ? (session->triggers - previousTriggers) / elapsed : 0);
                    const auto rgbNow = rgb ? rgb->snapshot() : (session ? session->rgb : RgbRecorder::Summary{});
                    const std::optional<double> rgbRate = shortFinalSample || !session || !session->settings.recordRgb
                        || rgbNow.frames < previousRgbFrames ? std::nullopt
                        : std::optional<double>((rgbNow.frames - previousRgbFrames) / elapsed);
                    const std::optional<double> rgbMiBs = shortFinalSample || !session || !session->settings.recordRgb
                        || rgbNow.bytes < previousRgbBytes ? std::nullopt
                        : std::optional<double>((rgbNow.bytes - previousRgbBytes)
                            / (1024.0 * 1024.0) / elapsed);
                    QStringList summary;
                    if (current.performanceMonitoring) {
                        summary << QString("%1 | Pi CPU used by app: %2%")
                            .arg(session && !session->settings.recordEvents ? "Events not recorded"
                                : "Recorded events: " + (eventRate
                                    ? groupedCount(static_cast<quint64>(std::llround(*eventRate))) : "n/a") + "/s")
                            .arg(processCpu ? QString::number(*processCpu, 'f', 0) : "n/a");
                        summary << QString("Longest gap between capture checks: %1 ms | App RAM: %2 MiB")
                            .arg(QString::number(maxPollGapMs, 'f', 1))
                            .arg(rssMiB ? QString::number(*rssMiB, 'f', 0) : "n/a");
                        summary << QString("Worker CPU: %1% of one core | 10 ms peak: %2 events/s | DV USB: %3 Mb/s")
                            .arg(recorderThreadCpu ? QString::number(*recorderThreadCpu, 'f', 0) : "n/a")
                            .arg(peak10MsRate ? groupedCount(static_cast<quint64>(std::llround(*peak10MsRate))) : "n/a")
                            .arg(session && session->dvUsbLink
                                ? QString::number(session->dvUsbLink->speedMbps, 'f', 0) : "n/a");
                    }
                    if (current.temperatureMonitoring) {
                        summary << (temperatureC
                            ? QString("Temperature %1 C").arg(QString::number(*temperatureC, 'f', 1))
                            : "Temperature unavailable");
                    }
                    if (session && current.powerMonitoring) {
                        summary << QString("Supply: %1 V | Undervoltage: %2 | Throttled: %3 | USB removals: %4")
                            .arg(power.voltage ? QString::number(*power.voltage, 'f', 3) : "n/a",
                                power.flags ? ((*power.flags & 1u) ? "YES" : "no") : "n/a",
                                power.flags ? ((*power.flags & 4u) ? "YES" : "no") : "n/a",
                                power.usbRemovals ? groupedCount(*power.usbRemovals) : "n/a");
                        if (current.upsHatBMonitoring)
                            summary << QString("UPS: %1 V | %2 A | %3% (estimate)")
                                .arg(power.batteryVoltage ? QString::number(*power.batteryVoltage, 'f', 2) : "n/a",
                                    power.batteryCurrent ? QString::number(*power.batteryCurrent, 'f', 2) : "n/a",
                                    power.batteryLevel ? QString::number(*power.batteryLevel, 'f', 0) : "n/a");
                    }
                    if (current.storageMonitoring) {
                        summary << QString("AEDAT file growth: %1 MiB/s | SD/SSD writes: %2 MiB/s | device busy: %3%")
                            .arg(fileMiBs ? QString::number(*fileMiBs, 'f', 1) : "n/a")
                            .arg(deviceWriteMiBs ? QString::number(*deviceWriteMiBs, 'f', 1) : "n/a")
                            .arg(deviceBusyPercent ? QString::number(*deviceBusyPercent, 'f', 0) : "n/a");
                        summary << QString("AEDAT write max: %1 ms | Lag latest/max: %2/%3 ms | >=50 ms episodes: %4")
                            .arg(QString::number(maxWriterCallMs, 'f', 1))
                            .arg(latestCaptureLagMs ? QString::number(*latestCaptureLagMs, 'f', 1) : "n/a")
                            .arg(maxCaptureLagIntervalMs ? QString::number(*maxCaptureLagIntervalMs, 'f', 1) : "n/a")
                            .arg(session ? groupedCount(session->captureLagEpisodes50Ms) : "n/a");
                        summary << "Lost events: unavailable (total and per second)";
                    }
                    if (current.performanceMonitoring && !current.storageMonitoring
                        && session && session->settings.recordEvents) {
                        summary << QString("Relative lag latest/worst interval: %1/%2 ms | >=50 ms episodes: %3")
                            .arg(latestCaptureLagMs ? QString::number(*latestCaptureLagMs, 'f', 1) : "n/a")
                            .arg(maxCaptureLagIntervalMs ? QString::number(*maxCaptureLagIntervalMs, 'f', 1) : "n/a")
                            .arg(groupedCount(session->captureLagEpisodes50Ms));
                    }
                    if (session && session->settings.recordRgb) {
                        summary << QString("RGB: %1 frames/s | raw written: %2 MiB/s | missing IDs: %3")
                            .arg(rgbRate ? QString::number(*rgbRate, 'f', 1) : "n/a")
                            .arg(rgbMiBs ? QString::number(*rgbMiBs, 'f', 1) : "n/a")
                            .arg(groupedCount(rgbNow.missingFrameIds));
                        summary << QString("RGB writer queue: %1/16 frames | highest: %2/16")
                            .arg(groupedCount(rgbNow.queueDepth))
                            .arg(groupedCount(rgbNow.maxQueueDepth));
                    }
                    if (session && !session->monitorError.isEmpty()) {
                        summary << session->monitorError;
                    }
                    emit monitoring(summary.join('\n'));
                    if (session && monitorLog) {
                        const auto &b = rgbNow.latestBrightness;
                        *monitorLog << utcNow().toStdString() << ','
                            << std::chrono::duration<double>(now - sessionStart).count() << ','
                            << (session->settings.recordEvents ? std::to_string(session->events) : "") << ','
                            << (session->settings.recordEvents ? std::to_string(session->triggers) : "") << ','
                            << csvNumber(eventRate) << ',' << csvNumber(peak10MsRate) << ','
                            << csvNumber(triggerRate) << ','
                            << csvNumber(processCpu) << ',' << csvNumber(recorderThreadCpu) << ','
                            << csvNumber(systemCpu) << ','
                            << (session->dvUsbLink ? csvNumber(session->dvUsbLink->speedMbps) : "") << ','
                            << csvNumber(rssMiB) << ',' << csvNumber(frequencyMHz) << ','
                            << (current.performanceMonitoring ? csvNumber(maxPollGapMs) : "") << ','
                            << csvNumber(temperatureC) << ','
                            << (current.storageMonitoring ? csvNumber(lastDiskFreeMiB) : "") << ','
                            << csvNumber(fileMiBs) << ',' << csvNumber(writeMiBs) << ','
                            << (current.storageMonitoring && session->settings.recordEvents ? csvNumber(maxWriterCallMs) : "") << ','
                            << (current.storageMonitoring && session->settings.recordEvents ? csvNumber(writerTimeMs) : "") << ','
                            << csvNumber(dirtyMiB) << ',' << csvNumber(writebackMiB) << ','
                            << csvNumber(ioPressure) << ',' << csvNumber(deviceWriteMiBs) << ','
                            << csvNumber(deviceBusyPercent) << ','
                            << csvNumber(deviceWriteLatencyMs) << ',' << csvNumber(deviceInFlight) << ','
                            << (session->finalizeMs ? csvNumber(*session->finalizeMs) : "") << ','
                            << (session->settings.recordEvents ? std::to_string(session->peakEventsPerSecond) : "") << ','
                            << ((current.performanceMonitoring || current.storageMonitoring) && session->settings.recordEvents
                                ? csvNumber(latestCaptureLagMs) : "") << ','
                            << ((current.performanceMonitoring || current.storageMonitoring) && session->settings.recordEvents
                                ? csvNumber(maxCaptureLagIntervalMs) : "") << ','
                            << ((current.performanceMonitoring || current.storageMonitoring)
                                && session->settings.recordEvents
                                ? std::to_string(session->captureLagEpisodes50Ms) : "")
                            << ",,," << (session->settings.recordEvents ? "unavailable" : "not_recorded") << ','
                            << (session->settings.recordRgb ? std::to_string(rgbNow.frames) : "") << ','
                            << csvNumber(rgbRate) << ',' << csvNumber(rgbMiBs) << ','
                            << (session->settings.recordRgb ? std::to_string(rgbNow.missingFrameIds) : "") << ','
                            << (session->settings.recordRgb ? std::to_string(rgbNow.incompleteFrames) : "") << ','
                            << (session->settings.recordRgb ? std::to_string(rgbNow.queueOverflows) : "") << ','
                            << (session->settings.recordRgb ? std::to_string(rgbNow.queueDepth) : "") << ','
                            << (session->settings.recordRgb ? std::to_string(rgbNow.maxQueueDepth) : "") << ','
                            << csvNumber(power.voltage, 3) << ','
                            << csvNumber(power.usbFanLimitMa) << ','
                            << (power.voltage ? (*power.voltage < 4.8 ? "1" : "0") : "") << ','
                            << csvNumber(flag(0)) << ','
                            << csvNumber(flag(16)) << ','
                            << csvNumber(flag(2)) << ','
                            << csvNumber(flag(18)) << ','
                            << (power.usbRemovals ? std::to_string(*power.usbRemovals) : "") << ','
                            << (power.flags ? std::to_string(*power.flags) : "") << ','
                            << csvNumber(power.batteryVoltage) << ','
                            << csvNumber(power.batteryCurrent) << ','
                            << csvNumber(power.batteryPower) << ','
                            << csvNumber(power.batteryLevel) << ','
                            << csvNumber(powerAge) << ','
                            << csvNumber(rgbNow.lastExposureUs) << ','
                            << csvNumber(rgbNow.lastGainDb) << ','
                            << (b.samples ? csvNumber(double(b.sum) / b.samples) : "") << ','
                            << (b.samples ? csvNumber(100.0 * b.dark / b.samples) : "") << ','
                            << (b.samples ? csvNumber(100.0 * b.bright / b.samples) : "") << '\n'
                            << std::flush;
                        if (!monitorLog->good()) {
                            session->monitorError = "Monitoring CSV write failed";
                            monitorLog.reset();
                            emit monitoring("Monitoring log failed; event recording continues");
                        }
                    }
                    previousEvents = session ? session->events : 0;
                    previousTriggers = session ? session->triggers : 0;
                    previousRgbFrames = session ? rgbNow.frames : 0;
                    previousRgbBytes = session ? rgbNow.bytes : 0;
                    maxPollGapMs = 0;
                    max10MsCountInterval = 0;
                    maxCaptureLagIntervalMs.reset();
                    maxWriterCallMs = 0;
                    writerTimeMs = 0;
                    lastMonitoring = now;
                };

                auto pollCamera = [&](bool updatePreview) {
                    if (!camera) return false;
                    bool receivedTriggers = false;
                    if (auto events = camera->getNextEventBatch(); events && !events->isEmpty()) {
                        if (writer) {
                            const auto beforeWrite = current.storageMonitoring
                                ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                            writer->writeEvents(*events); // Native timestamps and all received events.
                            session->events += events->size();
                            if (current.storageMonitoring) {
                                const double millis = std::chrono::duration<double, std::milli>(
                                    std::chrono::steady_clock::now() - beforeWrite).count();
                                maxWriterCallMs = std::max(maxWriterCallMs, millis);
                                writerTimeMs += millis;
                            }
                            if (current.performanceMonitoring || current.storageMonitoring) {
                                const auto latestTimestampUs = events->getHighestTime();
                                const auto arrival = std::chrono::steady_clock::now();
                                if (!lagBaselineTimestampUs || (lagLastTimestampUs
                                    && latestTimestampUs < *lagLastTimestampUs)) {
                                    lagBaselineTimestampUs = latestTimestampUs;
                                    lagBaselineHost = arrival;
                                    latestCaptureLagMs = 0;
                                    captureLagAbove50Ms = false;
                                }
                                else {
                                    latestCaptureLagMs = std::max(0.0,
                                        std::chrono::duration<double, std::milli>(arrival - lagBaselineHost).count()
                                        - (latestTimestampUs - *lagBaselineTimestampUs) / 1000.0);
                                }
                                lagLastTimestampUs = latestTimestampUs;
                                session->maxCaptureLagMs = std::max(
                                    session->maxCaptureLagMs.value_or(0.0), *latestCaptureLagMs);
                                maxCaptureLagIntervalMs = std::max(
                                    maxCaptureLagIntervalMs.value_or(0.0), *latestCaptureLagMs);
                                if (*latestCaptureLagMs >= 50.0 && !captureLagAbove50Ms) {
                                    ++session->captureLagEpisodes50Ms;
                                    captureLagAbove50Ms = true;
                                }
                                else if (*latestCaptureLagMs < 50.0) captureLagAbove50Ms = false;
                            }
                        }
                        // Camera-timestamp peak counting remains active without a display.
                        const size_t stride = updatePreview && previewEnabled_ && !previewRgb
                            ? std::max<size_t>(1, events->size() / 12000) : 0;
                        if (stride) {
                            const auto highest = events->getHighestTime();
                            if (newestPreviewTimestampUs && highest < *newestPreviewTimestampUs) {
                                std::fill(eventPreviewTimes.begin(), eventPreviewTimes.end(),
                                    std::numeric_limits<std::int64_t>::min());
                            }
                            newestPreviewTimestampUs = highest;
                            lastPreviewEventArrival = std::chrono::steady_clock::now();
                        }
                        size_t position = 0;
                        for (const auto &event : *events) {
                            if (writer) {
                                const auto timestampUs = event.timestamp();
                                if (!firstEventTimestampUs || timestampUs < *firstEventTimestampUs) {
                                    firstEventTimestampUs = timestampUs;
                                    eventSecondBin = 0;
                                    eventSecondCount = 0;
                                    event10MsEndUs = timestampUs + 10'000;
                                    event10MsCount = 0;
                                }
                                const auto bin = static_cast<quint64>(
                                    (timestampUs - *firstEventTimestampUs) / 1'000'000);
                                if (bin != eventSecondBin) {
                                    eventSecondBin = bin;
                                    eventSecondCount = 0;
                                }
                                session->peakEventsPerSecond = std::max(
                                    session->peakEventsPerSecond, ++eventSecondCount);
                                if (timestampUs >= event10MsEndUs || timestampUs < event10MsEndUs - 10'000) {
                                    session->peakEventsPer10Ms = std::max(session->peakEventsPer10Ms, event10MsCount);
                                    max10MsCountInterval = std::max(max10MsCountInterval, event10MsCount);
                                    const auto tenMsBin = (timestampUs - *firstEventTimestampUs) / 10'000;
                                    event10MsEndUs = *firstEventTimestampUs + (tenMsBin + 1) * 10'000;
                                    event10MsCount = 0;
                                }
                                ++event10MsCount;
                            }
                            if (!stride) continue;
                            if (position++ % stride != 0) {
                                continue;
                            }
                            if (event.x() >= 0 && event.y() >= 0 && event.x() < eventWidth
                                && event.y() < eventHeight) {
                                const size_t pixel = size_t(event.y()) * eventWidth + event.x();
                                if (event.timestamp() >= eventPreviewTimes[pixel]) {
                                    eventPreviewTimes[pixel] = event.timestamp();
                                    eventPreviewPolarities[pixel] = event.polarity();
                                }
                            }
                        }
                        if (writer) {
                            session->peakEventsPer10Ms = std::max(session->peakEventsPer10Ms, event10MsCount);
                            max10MsCountInterval = std::max(max10MsCountInterval, event10MsCount);
                        }
                    }
                    if (auto triggers = camera->getNextTriggerBatch(); triggers && !triggers->empty()) {
                        receivedTriggers = true;
                        if (writer) {
                            const auto beforeWrite = current.storageMonitoring
                                ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
                            for (const auto &trigger : *triggers) {
                                writer->writeTrigger(trigger);
                                if (exposureLog) {
                                    const auto type = trigger.type;
                                    if (type == dv::TriggerType::EXTERNAL_SIGNAL_FALLING_EDGE
                                        || type == dv::TriggerType::EXTERNAL_SIGNAL_RISING_EDGE) {
                                        auto window = session->exposureSync.observe(
                                            type == dv::TriggerType::EXTERNAL_SIGNAL_FALLING_EDGE,
                                            trigger.timestamp);
                                        if (window) {
                                            *exposureLog << session->exposureSync.completeWindows << ',' << window->first
                                                << ',' << window->second << ',' << window->second - window->first << '\n';
                                            if (!exposureLog->good())
                                                throw std::runtime_error("RGB exposure index write failed");
                                        }
                                    }
                                }
                            }
                            session->triggers += triggers->size();
                            if (current.storageMonitoring) {
                                const double millis = std::chrono::duration<double, std::milli>(
                                    std::chrono::steady_clock::now() - beforeWrite).count();
                                maxWriterCallMs = std::max(maxWriterCallMs, millis);
                                writerTimeMs += millis;
                            }
                        }
                        else {
                            // Only external edges are useful for the idle wiring check.
                            // The counts are deliberately separate from recorded triggers.
                            for (const auto &trigger : *triggers) {
                                if (trigger.type == dv::TriggerType::EXTERNAL_SIGNAL_FALLING_EDGE)
                                    ++idleFallingEdges;
                                else if (trigger.type == dv::TriggerType::EXTERNAL_SIGNAL_RISING_EDGE)
                                    ++idleRisingEdges;
                            }
                        }
                    }
                    return receivedTriggers;
                };

                auto finish = [&](const QString &state, const QString &reason = QString{}) {
                    if (!session) {
                        return;
                    }
                    QString outcome = state;
                    QString detail = reason;
                    if (rgb) {
                        if (state == "complete" && writer && camera && camera->isRunning()) {
                            // Keep saving DV packets while the RGB producer drains its
                            // final images and the writer flushes the queue.
                            auto stopped = std::async(std::launch::async, [&] { return rgb->stop(); });
                            while (stopped.wait_for(0ms) != std::future_status::ready) {
                                if (camera->isRunning()) pollCamera(false);
                                std::this_thread::sleep_for(1ms);
                            }
                            session->rgb = stopped.get();
                        }
                        else session->rgb = rgb->stop();
                        if (!session->rgb.error.empty()) {
                            outcome = "interrupted";
                            detail = QString::fromStdString(session->rgb.error);
                        }
                        else if (session->rgb.frames == 0 || session->rgb.missingFrameIds > 0
                            || session->rgb.incompleteFrames > 0) {
                            outcome = "interrupted";
                            detail = QString("RGB frames: %1; missing IDs: %2; incomplete: %3")
                                .arg(groupedCount(session->rgb.frames),
                                     groupedCount(session->rgb.missingFrameIds),
                                     groupedCount(session->rgb.incompleteFrames));
                        }
                        rgb.reset();
                    }
                    // Allow separately queued DV event and trigger packets to arrive
                    // after the RGB hardware has stopped. Retain the events as well.
                    if (state == "complete" && session->settings.recordRgb && writer && camera
                        && camera->isRunning()) {
                        const auto deadline = std::chrono::steady_clock::now() + 500ms;
                        auto quietSince = std::chrono::steady_clock::now();
                        while (camera->isRunning() && std::chrono::steady_clock::now() < deadline
                            && std::chrono::steady_clock::now() - quietSince < 100ms) {
                            if (pollCamera(false)) quietSince = std::chrono::steady_clock::now();
                            std::this_thread::sleep_for(1ms);
                        }
                    }
                    if (outcome == "complete" && session->settings.recordEvents
                        && (!camera || !camera->isRunning())) {
                        outcome = "interrupted";
                        detail = "DVXplorer disconnected during recording finalization";
                    }
                    // The Daheng stream is stopped first, so no new exposure edges can
                    // arrive. Drain the DVXplorer's pending trigger packets before
                    // finalizing its AEDAT4 writer and the exposure index.
                    if (writer && camera) {
                        while (true) {
                            auto pending = camera->getNextTriggerBatch();
                            if (!pending || pending->empty()) break;
                            for (const auto &trigger : *pending) {
                                writer->writeTrigger(trigger);
                                ++session->triggers;
                                if (!exposureLog) continue;
                                const auto type = trigger.type;
                                if (type != dv::TriggerType::EXTERNAL_SIGNAL_FALLING_EDGE
                                    && type != dv::TriggerType::EXTERNAL_SIGNAL_RISING_EDGE) continue;
                                auto window = session->exposureSync.observe(
                                    type == dv::TriggerType::EXTERNAL_SIGNAL_FALLING_EDGE, trigger.timestamp);
                                if (window) {
                                    *exposureLog << session->exposureSync.completeWindows << ',' << window->first
                                        << ',' << window->second << ',' << window->second - window->first << '\n';
                                }
                            }
                        }
                    }
                    if (exposureLog) {
                        exposureLog->flush();
                        if (!exposureLog->good()) {
                            outcome = "interrupted";
                            detail = "RGB exposure index write failed";
                        }
                        exposureLog.reset();
                    }
                    const auto beforeFinalize = std::chrono::steady_clock::now();
                    if (writer) {
                        writer.reset(); // AEDAT4 index and buffered packets are finalized here.
                        session->finalizeMs = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - beforeFinalize).count();
                    }
                    session->endUtc = utcNow();
                    if (powerMonitor) powerMonitor->stop();
                    sampleMonitor(std::chrono::steady_clock::now(), true);
                    powerMonitor.reset();
                    monitorLog.reset();
                    try {
                        saveReport(*session, outcome, detail);
                    }
                    catch (const std::exception &e) {
                        session->reportError = QString::fromUtf8(e.what());
                        session->reportFile.clear();
                    }
                    try {
                        saveMetadata(*session, outcome, detail);
                    }
                    catch (const std::exception &e) {
                        emit cameraStatus(QString("Metadata error: %1").arg(e.what()), true);
                    }
                    const QString path = QString::fromStdString(session->directory.string());
                    emit recordingState(false, outcome == "complete"
                        ? QString("Saved %1%2%3 | Report: %4")
                            .arg(path,
                                session->settings.recordRgb
                                    ? " | RGB: " + groupedCount(session->rgb.frames) + " frames" : QString{},
                                session->settings.recordEvents
                                    ? " | Peak: " + groupedCount(session->peakEventsPerSecond) + " recorded events/s" : QString{},
                                session->reportError.isEmpty() ? "saved" : session->reportError)
                        : QString("Recording interrupted: %1 (%2)").arg(detail, path));
                    session.reset();
                    idleFallingEdges = idleRisingEdges = 0;
                    emit idleTriggerEdges(0, 0);
                };

                try {
                while (true) {
                    const auto loopStart = std::chrono::steady_clock::now();
                    if (camera && !camera->isRunning()) {
                        if (session && current.recordEvents)
                            finish("interrupted", "DVXplorer disconnected");
                        camera.reset();
                        nextDvAttempt = loopStart + 2s;
                        emit cameraStatus(current.recordEvents
                            ? "DVXplorer disconnected; retrying" : "Ready: RGB recording", !current.recordEvents);
                    }
                    if (!camera && current.recordEvents && !session && loopStart >= nextDvAttempt) {
                        try { connectCamera(current); }
                        catch (const std::exception &e) {
                            emit cameraStatus(QString("DVXplorer unavailable: %1; retrying").arg(e.what()), false);
                        }
                        nextDvAttempt = loopStart + 2s;
                    }
                    if (session && current.performanceMonitoring) {
                        maxPollGapMs = std::max(maxPollGapMs,
                            std::chrono::duration<double, std::milli>(loopStart - lastLoopStart).count());
                    }
                    lastLoopStart = loopStart;
                    if (!session && rgbPreview && !rgbPreview->snapshot().error.empty()) {
                        emit rgbCameraStatus("RGB preview stopped: "
                            + QString::fromStdString(rgbPreview->snapshot().error));
                        rgbPreview.reset();
                        nextRgbPreviewAttempt = loopStart + 10s;
                    }
                    if (rgbPreviewAttempt.valid()
                        && rgbPreviewAttempt.wait_for(0ms) == std::future_status::ready) {
                        auto result = rgbPreviewAttempt.get();
                        if (rgbPreviewAttemptSerial != current.rgbSerial
                            || rgbPreviewAttemptOptions != rgbOptions(current)) {
                            nextRgbPreviewAttempt = loopStart;
                        }
                        else if (result.camera) {
                            rgbPreview = std::move(result.camera);
                            rgbPreview->setPreviewEnabled(previewRgb);
                            emit rgbCameraStatus("RGB live: MER2-302-56U3C ("
                                + QString::fromStdString(rgbPreview->snapshot().serial) + ")");
                        }
                        else {
                            emit rgbCameraStatus("RGB unavailable: "
                                + QString::fromStdString(result.error) + "; retrying in 10 s");
                            nextRgbPreviewAttempt = loopStart + 10s;
                        }
                    }
                    // Keep Daheng acquiring while idle so Line2 emits exposure pulses even
                    // when only the DVXplorer event image is shown. No RGB files are opened.
                    if (previewEnabled_ && current.recordRgb && !session && !rgbPreview
                        && !rgbPreviewAttempt.valid() && loopStart >= nextRgbPreviewAttempt) {
                        try {
                            rgbPreviewAttemptSerial = current.rgbSerial;
                            rgbPreviewAttemptOptions = rgbOptions(current);
                            rgbPreviewAttempt = std::async(std::launch::async,
                                [serial = current.rgbSerial.toStdString(), options = rgbOptions(current),
                                    showRgbPreview = previewRgb, rgbPreviewCallback]() {
                                    RgbPreviewAttempt result;
                                    try {
                                        result.camera = std::make_unique<RgbRecorder>(fs::path{},
                                            serial, rgbPreviewCallback, true, options);
                                        result.camera->setPreviewEnabled(showRgbPreview);
                                        result.camera->start();
                                    }
                                    catch (const std::exception &e) {
                                        result.camera.reset();
                                        result.error = e.what();
                                    }
                                    return result;
                                });
                        }
                        catch (const std::exception &e) {
                            emit rgbCameraStatus(QString("RGB unavailable: %1; retrying").arg(e.what()));
                            nextRgbPreviewAttempt = loopStart + 10s;
                        }
                    }
                    const Commands commands = popCommands();
                    if (commands.quit) {
                        finish("complete");
                        return;
                    }
                    if (commands.stop) {
                        finish("complete");
                    }
                    if (commands.previewRgb && !session) {
                        const bool selected = *commands.previewRgb;
                        if ((selected && current.recordRgb) || (!selected && current.recordEvents)) {
                            previewRgb = selected;
                            if (!previewRgb && previewEnabled_) {
                                std::fill(eventPreviewTimes.begin(), eventPreviewTimes.end(),
                                    std::numeric_limits<std::int64_t>::min());
                                newestPreviewTimestampUs.reset();
                            }
                            if (rgbPreview) rgbPreview->setPreviewEnabled(previewRgb);
                            QMutexLocker eventsLock(&previewMutex_);
                            latestPreview_ = {};
                            QMutexLocker rgbLock(&rgbPreviewMutex_);
                            latestRgbPreview_ = {};
                            emit rgbCameraStatus(!current.recordRgb ? "RGB recording disabled"
                                : rgbPreview ? "RGB live: MER2-302-56U3C ("
                                    + QString::fromStdString(rgbPreview->snapshot().serial) + ")"
                                : "Connecting to Daheng...");
                        }
                    }
                    if (commands.apply && !session) {
                        try {
                            if (!commands.apply->recordEvents && !commands.apply->recordRgb)
                                throw std::runtime_error("Enable RGB, events, or both");
                            if (current.rgbSerial != commands.apply->rgbSerial
                                || rgbOptions(current) != rgbOptions(*commands.apply)
                                || !commands.apply->recordRgb) {
                                if (rgbPreviewAttempt.valid()) rgbPreviewAttempt.get();
                                rgbPreview.reset();
                                nextRgbPreviewAttempt = loopStart;
                            }
                            if (commands.apply->recordEvents) {
                                if (!camera) connectCamera(*commands.apply);
                                else configure(*camera, *commands.apply);
                            }
                            else camera.reset();
                            current = *commands.apply;
                            if (!current.recordEvents) previewRgb = true;
                            if (!current.recordRgb) previewRgb = false;
                            if (rgbPreview) rgbPreview->setPreviewEnabled(previewRgb);
                            lastMonitoring = std::chrono::steady_clock::now();
                            previousCpuClock = std::clock();
                            previousRecorderThreadCpu = recorderThreadCpuSeconds();
                            previousSystemTicks = current.performanceMonitoring
                                ? systemCpuTicks() : std::optional<CpuTicks>{};
                            previousWrittenBytes = current.storageMonitoring
                                ? writtenBytes() : std::optional<unsigned long long>{};
                            blockStatsFile.clear();
                            previousBlockStats.reset();
                            emit monitoring(current.performanceMonitoring || current.temperatureMonitoring
                                || current.storageMonitoring || current.powerMonitoring
                                || (current.recordRgb && current.rgbBrightnessMonitoring)
                                ? "Monitoring enabled" : "Monitoring off");
                            if (!current.recordEvents)
                                emit cameraStatus("Ready: RGB recording (DVXplorer not required)", true);
                            if (!current.recordRgb) emit rgbCameraStatus("RGB recording disabled");
                            emit settingsApplied(true, "Camera settings applied");
                        }
                        catch (const std::exception &e) {
                            emit settingsApplied(false, QString("Settings failed: %1").arg(e.what()));
                        }
                    }
                    if (commands.start && !session) {
                        fs::path sessionDirectory;
                        try {
                            if (!commands.start->recordEvents && !commands.start->recordRgb)
                                throw std::runtime_error("Enable RGB, events, or both");
                            if (commands.start->recordEvents && !camera)
                                throw std::runtime_error("DVXplorer is not connected");
                            if (camera && commands.start->recordEvents) configure(*camera, *commands.start);
                            current = *commands.start;
                            const fs::path directory = nativePath(current.outputDirectory);
                            fs::create_directories(directory);
                            const auto availableBytes = fs::space(directory).available;
                            if (availableBytes < 2ULL * 1024 * 1024 * 1024) {
                                throw std::runtime_error("Less than 2 GiB free in output directory");
                            }
                            lastDiskFreeMiB = availableBytes / (1024.0 * 1024.0);
                            const QString stamp = QDateTime::currentDateTimeUtc().toString("yyyy-MM-dd_HH-mm-ss-zzz") + "Z";
                            const QString sources = current.recordEvents
                                ? (current.recordRgb ? "Events-RGB" : "Events") : "RGB";
                            for (unsigned index = 0;; ++index) {
                                const QString name = stamp + "_" + sources
                                    + (index ? "_" + QString::number(index) : QString{});
                                sessionDirectory = directory / nativePath(name);
                                if (fs::create_directory(sessionDirectory)) break;
                            }
                            const fs::path output = sessionDirectory / "events.aedat4";
                            if (rgbPreviewAttempt.valid()) rgbPreviewAttempt.get();
                            rgbPreview.reset(); // Release the camera before opening the recording stream.
                            if (current.recordEvents && !current.recordRgb) (void)camera->getNextTriggerBatch();
                            idleFallingEdges = idleRisingEdges = 0;
                            if (current.recordEvents) writer.emplace(output.string(), *camera);
                            session.emplace();
                            session->directory = sessionDirectory;
                            session->file = output;
                            session->settings = current;
                            session->cameraName = current.recordEvents
                                ? QString::fromStdString(camera->getCameraName()) : QString{};
                            session->startUtc = utcNow();
                            if (current.powerMonitoring) {
                                try {
                                    powerMonitor = std::make_unique<PowerMonitor>(current.upsHatBMonitoring,
                                        sessionDirectory.filename().string());
                                }
                                catch (const std::exception &e) {
                                    std::clog << "Cannot start power monitor: " << e.what() << std::endl;
                                }
                            }
                            if (current.recordEvents) session->dvUsbLink = dvxplorerUsbLink(camera->getCameraName());
                            if (current.recordEvents && current.recordRgb) {
                                session->rgbExposureFile = sessionDirectory / "rgb.exposures.csv";
                                exposureLog.emplace(session->rgbExposureFile, std::ios::out | std::ios::trunc);
                                if (!exposureLog->is_open()) throw std::runtime_error("Cannot create RGB exposure index");
                                *exposureLog << "window_index,start_dvx_us,end_dvx_us,duration_us\n";
                                if (!exposureLog->good()) throw std::runtime_error("Cannot write RGB exposure index");
                            }
                            if (current.recordRgb) {
                                rgb = std::make_unique<RgbRecorder>(sessionDirectory, current.rgbSerial.toStdString(),
                                    previewEnabled_ && previewRgb ? rgbPreviewCallback : RgbRecorder::PreviewCallback{},
                                    false, rgbOptions(current));
                                rgb->start([&] {
                                    if (!current.recordEvents) return;
                                    // A single getNextTriggerBatch() only discards one
                                    // packet; delayed preview edges can still remain.
                                    // At this point the old preview is closed and the
                                    // new RGB stream has not yet started.
                                    const auto deadline = std::chrono::steady_clock::now() + 1s;
                                    auto quietSince = std::chrono::steady_clock::now();
                                    while (std::chrono::steady_clock::now() - quietSince < 100ms) {
                                        if (!camera->isRunning())
                                            throw std::runtime_error("DVXplorer disconnected before RGB acquisition");
                                        if (std::chrono::steady_clock::now() >= deadline)
                                            throw std::runtime_error("Preview trigger queue did not become quiet before RGB acquisition");
                                        if (auto pending = camera->getNextTriggerBatch(); pending && !pending->empty()) {
                                            session->discardedPreviewTriggers += pending->size();
                                            quietSince = std::chrono::steady_clock::now();
                                        }
                                        // Discard pre-acquisition event packets too.
                                        (void)camera->getNextEventBatch();
                                        std::this_thread::sleep_for(1ms);
                                    }
                                });
                                emit rgbCameraStatus("RGB recording: " + QString::fromStdString(rgb->snapshot().serial));
                                session->rgbRawFile = rgb->rawPath();
                                session->rgbIndexFile = rgb->indexPath();
                                session->rgb = rgb->snapshot();
                            }
                            else emit rgbCameraStatus("RGB recording disabled");
                            session->startUtc = utcNow();
                            session->reportFile = sessionDirectory / "report.md";
                            session->storageDeviceName = storageDevice(directory);
                            if (current.performanceMonitoring || current.temperatureMonitoring
                                || current.storageMonitoring || current.powerMonitoring
                                || (current.recordRgb && current.rgbBrightnessMonitoring)) {
                                session->monitorFile = sessionDirectory / "monitor.csv";
                                if (current.storageMonitoring) {
                                    const auto device = blockDeviceSysfsPath(directory);
                                    blockStatsFile = device.empty() ? fs::path{} : device / "stat";
                                }
                                monitorLog.emplace(session->monitorFile, std::ios::out | std::ios::trunc);
                                if (!monitorLog->is_open()) {
                                    session->monitorError = "Cannot create monitoring CSV";
                                    session->monitorFile.clear();
                                    monitorLog.reset();
                                    emit monitoring("Monitoring log unavailable; event recording continues");
                                }
                                else {
                                    *monitorLog << "utc,elapsed_s,events_total,triggers_total,event_rate_eps,"
                                        "peak_10ms_event_rate_eps,trigger_rate_hz,app_cpu_pct_total_capacity,"
                                        "recorder_thread_cpu_pct_one_core,system_cpu_pct,dv_usb_speed_mbps,"
                                        "app_resident_ram_mib,cpu_freq_mhz,max_capture_loop_gap_ms,"
                                        "temperature_c,free_disk_mib,aedat_file_growth_mib_s,"
                                        "process_write_mib_s,slowest_aedat_write_ms,writer_time_ms,dirty_mib,"
                                        "writeback_mib,io_psi_some_avg10,storage_device_write_mib_s,"
                                        "device_io_busy_pct,device_avg_write_latency_ms,device_inflight_ios,"
                                        "writer_finalize_ms,peak_events_per_second,relative_capture_lag_ms,"
                                        "max_relative_capture_lag_interval_ms,capture_lag_episodes_50ms_total,"
                                        "lost_events_total,lost_events_per_s,"
                                        "loss_count_status,rgb_frames_total,rgb_frame_rate_hz,rgb_raw_mib_s,"
                                        "rgb_missing_frame_ids,rgb_incomplete_frames,rgb_queue_overflows,"
                                        "rgb_queue_depth,rgb_max_queue_depth,"
                                         "pi_supply_voltage_v,"
                                         "usb_fan_limit_ma,"
                                         "pi_supply_below_4_8v,"
                                         "pi_undervoltage_active,"
                                         "pi_undervoltage_since_boot,"
                                         "pi_throttling_active,"
                                         "pi_throttling_since_boot,"
                                         "usb_device_removals_total,"
                                         "pi_throttle_flags,"
                                         "ups_battery_voltage_v,"
                                         "ups_battery_current_a,"
                                         "ups_battery_power_w,"
                                         "ups_battery_level_est_pct,"
                                         "power_sample_age_ms,rgb_exposure_us_latest,rgb_gain_db_latest,"
                                         "rgb_raw_mean_latest,rgb_raw_dark_pct_latest,rgb_raw_bright_pct_latest\n" << std::flush;
                                    if (!monitorLog->good()) {
                                        session->monitorError = "Cannot write monitoring CSV header";
                                        monitorLog.reset();
                                        emit monitoring("Monitoring log unavailable; event recording continues");
                                    }
                                }
                            }
                            sessionStart = std::chrono::steady_clock::now();
                            lastMonitoring = sessionStart;
                            lastLoopStart = sessionStart;
                            previousCpuClock = std::clock();
                            previousRecorderThreadCpu = recorderThreadCpuSeconds();
                            previousSystemTicks = current.performanceMonitoring
                                ? systemCpuTicks() : std::optional<CpuTicks>{};
                            previousWrittenBytes = current.storageMonitoring
                                ? writtenBytes() : std::optional<unsigned long long>{};
                            previousFileSize.reset();
                            previousBlockStats = current.storageMonitoring
                                ? readBlockStats(blockStatsFile) : std::optional<BlockStats>{};
                            previousEvents = previousTriggers = previousRgbFrames = previousRgbBytes = 0;
                            maxPollGapMs = maxWriterCallMs = writerTimeMs = 0;
                            firstEventTimestampUs.reset();
                            eventSecondBin = eventSecondCount = 0;
                            event10MsEndUs = 0;
                            event10MsCount = max10MsCountInterval = 0;
                            lagBaselineTimestampUs.reset();
                            lagLastTimestampUs.reset();
                            latestCaptureLagMs.reset();
                            maxCaptureLagIntervalMs.reset();
                            captureLagAbove50Ms = false;
                            saveMetadata(*session, "recording");
                            emit statistics(0, 0);
                            emit rgbStatistics(0, 0, 0);
                            emit recordingState(true, QString("Recording %1")
                                .arg(QString::fromStdString(sessionDirectory.filename().string())));
                        }
                        catch (const std::exception &e) {
                            if (rgb) {
                                if (session) session->rgb = rgb->stop();
                                rgb.reset();
                            }
                            powerMonitor.reset();
                            monitorLog.reset();
                            exposureLog.reset();
                            writer.reset();
                            session.reset();
                            std::error_code removeError;
                            if (!sessionDirectory.empty()) fs::remove(sessionDirectory, removeError);
                            emit recordingState(false, QString("Cannot start: %1").arg(e.what()));
                        }
                    }

                    pollCamera(true);

                    const auto now = std::chrono::steady_clock::now();
                    if (!session && camera && now - lastIdleEdgeStatus >= 500ms) {
                        emit idleTriggerEdges(idleFallingEdges, idleRisingEdges);
                        lastIdleEdgeStatus = now;
                    }
                    if (camera && previewEnabled_ && !previewRgb
                        && now - lastPreview >= std::chrono::milliseconds(current.previewIntervalMs)) {
                        QImage preview(eventWidth, eventHeight, QImage::Format_RGB888);
                        preview.fill(Qt::black);
                        // Render a short camera-timestamp window. The display interval can be
                        // longer without smearing all motion between screen refreshes.
                        if (newestPreviewTimestampUs && now - lastPreviewEventArrival < 100ms) {
                            const auto windowUs = eventPreviewWindowUs_.load(std::memory_order_relaxed);
                            const auto cutoff = *newestPreviewTimestampUs - windowUs;
                            for (int y = 0; y < eventHeight; ++y) {
                                auto *row = preview.scanLine(y);
                                for (int x = 0; x < eventWidth; ++x) {
                                    const size_t pixel = size_t(y) * eventWidth + x;
                                    if (eventPreviewTimes[pixel] < cutoff) continue;
                                    auto *color = row + x * 3;
                                    if (eventPreviewPolarities[pixel]) {
                                        color[0] = 30; color[1] = 205; color[2] = 255;
                                    }
                                    else {
                                        color[0] = 255; color[1] = 100; color[2] = 160;
                                    }
                                }
                            }
                        }
                        {
                            QMutexLocker lock(&previewMutex_);
                            latestPreview_ = std::move(preview);
                        }
                        lastPreview = now;
                    }
                    if (previewEnabled_ && now - lastImageStatus >= 1s) {
                        if (rgb) emit rgbImageStatus(rgbImageText(rgb->snapshot()));
                        else if (rgbPreview) emit rgbImageStatus(rgbImageText(rgbPreview->snapshot()));
                        else emit rgbImageStatus(current.recordRgb ? "RGB imaging: waiting for camera" : "RGB imaging: disabled");
                        lastImageStatus = now;
                    }
                    if (session && now - lastStatistics >= 500ms) {
                        emit statistics(session->events, session->triggers);
                        if (rgb) {
                            const auto summary = rgb->snapshot();
                            emit rgbStatistics(summary.frames, summary.missingFrameIds, summary.incompleteFrames);
                            if (!summary.error.empty()) throw std::runtime_error(summary.error);
                        }
                        lastStatistics = now;
                    }
                    if (session && now - lastDiskCheck >= 500ms) {
                        const auto availableBytes = fs::space(session->directory).available;
                        lastDiskFreeMiB = availableBytes / (1024.0 * 1024.0);
                        if (availableBytes < 1ULL * 1024 * 1024 * 1024) {
                            throw std::runtime_error("Low disk space (under 1 GiB)");
                        }
                        lastDiskCheck = now;
                    }
                    sampleMonitor(now);
                    if (!camera || previewRgb || now - lastPreview < 2ms) {
                        std::this_thread::sleep_for(1ms);
                    }
                }
                }
                catch (...) {
                    // The monitor lambda and its capture state live in this scope.
                    // Persist the failure interval before the outer handler drains RGB.
                    if (powerMonitor) powerMonitor->stop();
                    if (session) sampleMonitor(std::chrono::steady_clock::now(), true);
                    powerMonitor.reset();
                    throw;
                }
            }
            catch (const std::exception &e) {
                const QString error = QString::fromUtf8(e.what());
                if (session) {
                    if (rgb) { session->rgb = rgb->stop(); rgb.reset(); }
                    if (exposureLog) { exposureLog->flush(); exposureLog.reset(); }
                    const auto beforeFinalize = std::chrono::steady_clock::now();
                    if (writer) writer.reset();
                    session->endUtc = utcNow();
                    if (session->settings.recordEvents)
                        session->finalizeMs = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - beforeFinalize).count();
                    monitorLog.reset();
                    try {
                        saveReport(*session, "interrupted", error);
                    }
                    catch (const std::exception &reportFailure) {
                        session->reportError = QString::fromUtf8(reportFailure.what());
                        session->reportFile.clear();
                    }
                    try {
                        saveMetadata(*session, "interrupted", error);
                    }
                    catch (...) {
                        // Keep the original capture/write error visible.
                    }
                    const QString reportStatus = session->reportError.isEmpty()
                        ? QString(" | Report saved") : QString(" | Report: ") + session->reportError;
                    emit recordingState(false, "Recording interrupted: " + error + reportStatus);
                }
                emit cameraStatus("Camera error: " + error + "; retrying", false);
            }
            for (int i = 0; i < 20; ++i) {
                std::this_thread::sleep_for(100ms);
                std::lock_guard lock(commandsMutex_);
                if (quit_) {
                    return;
                }
            }
        }
    }

    std::mutex commandsMutex_;
    const Settings initial_;
    const bool previewEnabled_;
    std::optional<Settings> apply_;
    std::optional<Settings> start_;
    std::optional<bool> previewSelection_;
    std::atomic<int> eventPreviewWindowUs_{10'000};
    bool stop_ = false;
    bool quit_ = false;
    QMutex previewMutex_;
    QImage latestPreview_;
    QMutex rgbPreviewMutex_;
    QImage latestRgbPreview_;
    std::thread thread_;
};

class MainWindow final : public QWidget {
public:
    MainWindow(Recorder &recorder, Settings initial) : recorder_(recorder), settings_(std::move(initial)) {
        setWindowTitle("DVXplorer + Daheng Recorder");
        resize(850, 600);

        auto *root = new QVBoxLayout(this);
        pages_ = new QStackedWidget(this);
        root->addWidget(pages_);

        auto *live = new QWidget(this);
        auto *liveLayout = new QVBoxLayout(live);
        previewTitle_ = new QLabel(live);
        eventWindowButton_ = new QPushButton(live);
        noiseFilterButton_ = new QPushButton(live);
        auto *previewHeader = new QHBoxLayout;
        previewHeader->addWidget(previewTitle_);
        previewHeader->addStretch();
        previewHeader->addWidget(eventWindowButton_);
        previewHeader->addWidget(noiseFilterButton_);
        liveLayout->addLayout(previewHeader);
        preview_ = new QLabel(live);
        preview_->setAlignment(Qt::AlignCenter);
        preview_->setWordWrap(true);
        preview_->setMargin(12);
        preview_->setMinimumSize(440, 300);
        preview_->setStyleSheet("background:#101317;color:white;font-size:20px");
        liveLayout->addWidget(preview_, 1);
        status_ = new QLabel("Connecting to DVXplorer...", live);
        status_->setWordWrap(true);
        liveLayout->addWidget(status_);
        rgbStatus_ = new QLabel("Connecting to Daheng...", live);
        rgbStatus_->setWordWrap(true);
        liveLayout->addWidget(rgbStatus_);
        rgbImageStatus_ = new QLabel("RGB imaging: waiting for camera", live);
        rgbImageStatus_->setWordWrap(true);
        liveLayout->addWidget(rgbImageStatus_);
        counts_ = new QLabel("Events: 0 | Triggers: 0", live);
        liveLayout->addWidget(counts_);
        idleEdges_ = new QLabel("Preview trigger edges (not saved): falling 0 | rising 0", live);
        liveLayout->addWidget(idleEdges_);
        rgbCounts_ = new QLabel("RGB: 0 frames | Missing IDs: 0 | Incomplete: 0", live);
        liveLayout->addWidget(rgbCounts_);
        monitorStatus_ = new QLabel("Monitoring off", live);
        monitorStatus_->setWordWrap(true);
        liveLayout->addWidget(monitorStatus_);
        auto *buttons = new QHBoxLayout;
        record_ = new QPushButton("Start recording", live);
        previewButton_ = new QPushButton(live);
        settingsButton_ = new QPushButton("Settings", live);
        record_->setMinimumHeight(52);
        previewButton_->setMinimumHeight(52);
        settingsButton_->setMinimumHeight(52);
        buttons->addWidget(record_);
        buttons->addWidget(previewButton_);
        buttons->addWidget(settingsButton_);
        liveLayout->addLayout(buttons);
        pages_->addWidget(live);

        auto *settingsPage = new QWidget(this);
        auto *settingsLayout = new QVBoxLayout(settingsPage);
        auto *scroll = new QScrollArea(settingsPage);
        scroll->setWidgetResizable(true);
        auto *formContainer = new QWidget(scroll);
        auto *form = new QFormLayout(formContainer);
        output_ = new QLineEdit(settings_.outputDirectory, formContainer);
        auto *browse = new QPushButton("Browse", formContainer);
        auto *outputRow = new QWidget(formContainer);
        auto *outputLayout = new QHBoxLayout(outputRow);
        outputLayout->setContentsMargins(0, 0, 0, 0);
        outputLayout->addWidget(output_);
        outputLayout->addWidget(browse);
        form->addRow("Recording directory", outputRow);
        on_ = spin(0, 17, 9, formContainer);
        off_ = spin(0, 17, 9, formContainer);
        interval_ = spin(33, 250, 50, formContainer);
        recordEvents_ = new QCheckBox("Record DVXplorer events and triggers", formContainer);
        recordRgb_ = new QCheckBox("Record Daheng RGB frames", formContainer);
        performance_ = new QCheckBox("Performance monitoring (CPU, memory, event rate, loop delays)", formContainer);
        temperature_ = new QCheckBox("Temperature monitoring", formContainer);
        storage_ = new QCheckBox("Storage monitoring (write rate, stalls, disk backlog)", formContainer);
        power_ = new QCheckBox("Power monitoring (5 V, throttling, USB disconnections)", formContainer);
        upsHatB_ = new QCheckBox("Waveshare UPS HAT (B) battery readings (I2C)", formContainer);
        connect(power_, &QCheckBox::toggled, upsHatB_, &QCheckBox::setEnabled);
        rgbSerial_ = new QLineEdit(formContainer);
        rgbSerial_->setPlaceholderText("Auto-select MER2-302-56U3C");
        exposureMode_ = new QComboBox(formContainer);
        exposureMode_->addItems({"Camera unchanged", "Fixed", "Automatic (bounded)"});
        ultraShort_ = new QCheckBox("UltraShort RGB exposure (1–100 us)", formContainer);
        exposureUs_ = spin(1, 1'000'000, 1000, formContainer);
        exposureUs_->setSuffix(" us");
        autoExposureMax_ = spin(20, 1'000'000, 2000, formContainer);
        autoExposureMax_->setSuffix(" us");
        gainMode_ = new QComboBox(formContainer);
        gainMode_->addItems({"Camera unchanged", "Fixed", "Automatic (bounded)"});
        gainDb_ = decimalSpin(0, 24, 6, 0.1, " dB", formContainer);
        autoGainMax_ = decimalSpin(0, 24, 12, 0.1, " dB", formContainer);
        previewGamma_ = decimalSpin(1, 3, 2.2, 0.1, "", formContainer);
        previewRed_ = decimalSpin(0.25, 4, 1, 0.05, " x", formContainer);
        previewBlue_ = decimalSpin(0.25, 4, 1, 0.05, " x", formContainer);
        brightness_ = new QCheckBox("Sample raw RGB brightness (1 Hz)", formContainer);
        frameRateLimit_ = spin(0, 56, 0, formContainer);
        frameRateLimit_->setSpecialValueText("Off (camera maximum)");
        loadSettings(settings_);
        form->addRow("ON contrast (0-17)", on_);
        form->addRow("OFF contrast (0-17)", off_);
        form->addRow("Preview interval (ms)", interval_);
        form->addRow(recordEvents_);
        form->addRow(recordRgb_);
        form->addRow("RGB serial (optional)", rgbSerial_);
        form->addRow("RGB exposure mode", exposureMode_);
        form->addRow(ultraShort_);
        form->addRow("RGB exposure", exposureUs_);
        form->addRow("Auto exposure maximum", autoExposureMax_);
        form->addRow("RGB gain mode", gainMode_);
        form->addRow("Fixed gain", gainDb_);
        form->addRow("Auto gain maximum", autoGainMax_);
        form->addRow("Preview gamma", previewGamma_);
        form->addRow("Preview white balance: red", previewRed_);
        form->addRow("Preview white balance: blue", previewBlue_);
        form->addRow(brightness_);
        form->addRow("RGB maximum frame rate", frameRateLimit_);
        form->addRow(performance_);
        form->addRow(temperature_);
        form->addRow(storage_);
        form->addRow(power_);
        form->addRow(upsHatB_);
        auto *note = new QLabel("ON/OFF contrast changes camera sensitivity. The preview interval affects only the screen. "
            "Select at least one recording source. RGB frames are saved as uncompressed BayerRG8 with a frame index. "
            "Only the selected camera image is displayed; Daheng still acquires while idle when RGB is enabled, "
            "so Line2 (pin 5) outputs ExposureActive and the DVXplorer counts input edges without recording. "
            "Monitoring samples once per second and saves a CSV beside the recording. "
            "UltraShort requires strong lighting. Fixed exposure/gain are recommended for comparable recordings. "
            "Automatic modes can vary during recording; set a short maximum exposure to control blur. "
            "Gamma (1 = linear) and white balance multipliers change only the displayed image. "
            "Camera settings are locked during recording.", formContainer);
        note->setWordWrap(true);
        form->addRow(note);
        scroll->setWidget(formContainer);
        settingsLayout->addWidget(scroll);
        auto *settingsButtons = new QHBoxLayout;
        apply_ = new QPushButton("Apply settings", settingsPage);
        auto *cancel = new QPushButton("Cancel", settingsPage);
        apply_->setMinimumHeight(52);
        cancel->setMinimumHeight(52);
        settingsButtons->addWidget(apply_);
        settingsButtons->addWidget(cancel);
        settingsLayout->addLayout(settingsButtons);
        pages_->addWidget(settingsPage);

        connect(exposureMode_, &QComboBox::currentIndexChanged, this, [this](int mode) {
            ultraShort_->setEnabled(mode == 1);
            exposureUs_->setEnabled(mode == 1);
            autoExposureMax_->setEnabled(mode == 2);
        });
        connect(gainMode_, &QComboBox::currentIndexChanged, this, [this](int mode) {
            gainDb_->setEnabled(mode == 1);
            autoGainMax_->setEnabled(mode == 2);
        });
        connect(ultraShort_, &QCheckBox::toggled, this, [this](bool enabled) {
            exposureUs_->setRange(enabled ? 1 : 20, enabled ? 100 : 1'000'000);
        });

        connect(browse, &QPushButton::clicked, this, [this] {
            const QString folder = QFileDialog::getExistingDirectory(this, "Recording directory", output_->text());
            if (!folder.isEmpty()) output_->setText(folder);
        });
        connect(settingsButton_, &QPushButton::clicked, this, [this] {
            if (!recording_ && !busy_) pages_->setCurrentIndex(1);
        });
        connect(cancel, &QPushButton::clicked, this, [this] {
            loadSettings(settings_);
            pages_->setCurrentIndex(0);
        });
        connect(apply_, &QPushButton::clicked, this, [this] {
            Settings draft = readSettings();
            if (!draft.recordEvents && !draft.recordRgb) {
                status_->setText("Enable RGB, events, or both in Settings");
                pages_->setCurrentIndex(0);
                return;
            }
            if (draft.outputDirectory.trimmed().isEmpty()) {
                status_->setText("Choose a recording directory");
                pages_->setCurrentIndex(0);
                return;
            }
            if (draft.rgbManualExposure && (draft.rgbExposureUs < (draft.rgbUltraShortExposure ? 1 : 20)
                || draft.rgbExposureUs > (draft.rgbUltraShortExposure ? 100 : 1'000'000))) {
                status_->setText("Choose an RGB exposure time in the selected mode's range");
                pages_->setCurrentIndex(0);
                return;
            }
            pendingSettings_ = std::move(draft);
            busy_ = true;
            updateButtons();
            pages_->setCurrentIndex(0);
            status_->setText("Applying settings...");
            recorder_.apply(*pendingSettings_);
        });
        connect(record_, &QPushButton::clicked, this, [this] {
            if (recording_) {
                record_->setEnabled(false);
                status_->setText("Finalizing recording...");
                recorder_.stop();
            }
            else if (ready_ && !busy_) {
                busy_ = true;
                updateButtons();
                status_->setText("Starting recording...");
                recorder_.start(settings_);
            }
        });
        previewRgb_ = settings_.recordRgb && !settings_.recordEvents;
        recorder_.selectPreview(previewRgb_);
        recorder_.setEventPreviewWindowMs(eventWindowMs_);
        refreshPreview();
        connect(previewButton_, &QPushButton::clicked, this, [this] {
            if (recording_ || busy_ || !settings_.recordEvents || !settings_.recordRgb) return;
            previewRgb_ = !previewRgb_;
            recorder_.selectPreview(previewRgb_);
            refreshPreview();
            updateButtons();
        });
        connect(eventWindowButton_, &QPushButton::clicked, this, [this] {
            if (previewRgb_ || !settings_.recordEvents) return;
            eventWindowMs_ = eventWindowMs_ == 5 ? 10 : eventWindowMs_ == 10 ? 20
                : eventWindowMs_ == 20 ? 50 : 5;
            recorder_.setEventPreviewWindowMs(eventWindowMs_);
            updateButtons();
        });
        connect(noiseFilterButton_, &QPushButton::clicked, this, [this] {
            if (previewRgb_ || !settings_.recordEvents) return;
            filterEventNoise_ = !filterEventNoise_;
            updateButtons();
        });

        connect(&recorder_, &Recorder::cameraStatus, this, [this](const QString &message, bool ready) {
            ready_ = ready;
            if (!ready) { busy_ = false; recording_ = false; }
            status_->setText(message);
            updateButtons();
        });
        connect(&recorder_, &Recorder::recordingState, this, [this](bool recording, const QString &message) {
            recording_ = recording;
            busy_ = false;
            idleEdges_->setText(recording ? "Preview trigger edges: paused during recording"
                : "Preview trigger edges (not saved): falling 0 | rising 0");
            status_->setText(message);
            updateButtons();
        });
        connect(&recorder_, &Recorder::rgbCameraStatus, this, [this](const QString &message) {
            rgbStatus_->setText(message);
            if (previewRgb_ && !message.startsWith("RGB live:")) {
                lastImage_ = {};
                preview_->clear();
                preview_->setText(message.startsWith("RGB recording:")
                    ? "Waiting for RGB frames..." : message);
            }
        });
        connect(&recorder_, &Recorder::settingsApplied, this, [this](bool success, const QString &message) {
            busy_ = false;
            if (success && pendingSettings_) {
                settings_ = *pendingSettings_;
                saveSettings(settings_);
                if (!settings_.recordEvents) previewRgb_ = true;
                if (!settings_.recordRgb) previewRgb_ = false;
                recorder_.selectPreview(previewRgb_);
                refreshPreview();
                if (!settings_.recordEvents) counts_->setText("DVXplorer events: not recorded");
                else counts_->setText("Events: 0 | Triggers: 0");
                if (!settings_.recordEvents) idleEdges_->setText("Preview trigger input: disabled");
                if (!settings_.recordRgb) rgbCounts_->setText("RGB frames: not recorded");
                else rgbCounts_->setText("RGB: 0 frames | Missing IDs: 0 | Incomplete: 0");
            }
            pendingSettings_.reset();
            status_->setText(message);
            updateButtons();
        });
        connect(&recorder_, &Recorder::idleTriggerEdges, this, [this](quint64 falling, quint64 rising) {
            if (!recording_ && settings_.recordEvents)
                idleEdges_->setText(QString("Preview trigger edges (not saved): falling %1 | rising %2")
                    .arg(groupedCount(falling), groupedCount(rising)));
        });
        connect(&recorder_, &Recorder::statistics, this, [this](quint64 events, quint64 triggers) {
            if (!settings_.recordEvents) return;
            counts_->setText(QString("Events: %1 | Triggers: %2")
                .arg(groupedCount(events), groupedCount(triggers)));
        });
        connect(&recorder_, &Recorder::rgbStatistics, this,
            [this](quint64 frames, quint64 missing, quint64 incomplete) {
                if (!settings_.recordRgb) return;
                rgbCounts_->setText(QString("RGB: %1 frames | Missing IDs: %2 | Incomplete: %3")
                    .arg(groupedCount(frames), groupedCount(missing), groupedCount(incomplete)));
            });
        connect(&recorder_, &Recorder::rgbImageStatus, rgbImageStatus_, &QLabel::setText);
        connect(&recorder_, &Recorder::monitoring, this, [this](const QString &message) {
            monitorStatus_->setText(message);
        });
        auto *timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this] {
            QImage image;
            if ((previewRgb_ ? recorder_.takeRgbPreview(image) : recorder_.takePreview(image))) {
                if (!previewRgb_ && filterEventNoise_) suppressIsolatedEventPixels(image);
                lastImage_ = QPixmap::fromImage(std::move(image));
                preview_->setPixmap(lastImage_.scaled(preview_->size(), Qt::KeepAspectRatio, Qt::FastTransformation));
            }
        });
        timer->start(16); // Poll often enough to display every 33 ms event frame.
        if (!settings_.recordEvents) {
            counts_->setText("DVXplorer events: not recorded");
            idleEdges_->setText("Preview trigger input: disabled");
        }
        if (!settings_.recordRgb) rgbCounts_->setText("RGB frames: not recorded");
        updateButtons();
    }

private:
    // The filter touches only the screen image; recorded events are unchanged.
    static void suppressIsolatedEventPixels(QImage &image) {
        const QImage original = image; // Image detaches on the first write.
        const auto active = [&original](int x, int y) {
            const auto *pixel = original.constScanLine(y) + x * 3;
            return pixel[0] || pixel[1] || pixel[2];
        };
        for (int y = 0; y < image.height(); ++y) {
            auto *row = image.scanLine(y);
            for (int x = 0; x < image.width(); ++x) {
                if (!active(x, y)) continue;
                bool supported = false;
                for (int dy = -1; dy <= 1 && !supported; ++dy) {
                    const int neighborY = y + dy;
                    if (neighborY < 0 || neighborY >= image.height()) continue;
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int neighborX = x + dx;
                        if ((dx || dy) && neighborX >= 0 && neighborX < image.width()
                            && active(neighborX, neighborY)) {
                            supported = true;
                            break;
                        }
                    }
                }
                if (!supported) {
                    row[x * 3] = 0;
                    row[x * 3 + 1] = 0;
                    row[x * 3 + 2] = 0;
                }
            }
        }
    }

    static QSpinBox *spin(int minimum, int maximum, int value, QWidget *parent) {
        auto *box = new QSpinBox(parent);
        box->setRange(minimum, maximum);
        box->setValue(value);
        box->setMinimumHeight(40);
        return box;
    }

    static QDoubleSpinBox *decimalSpin(double minimum, double maximum, double value,
        double step, const QString &suffix, QWidget *parent) {
        auto *box = new QDoubleSpinBox(parent);
        box->setDecimals(2);
        box->setRange(minimum, maximum);
        box->setSingleStep(step);
        box->setSuffix(suffix);
        box->setValue(value);
        box->setMinimumHeight(40);
        return box;
    }

    Settings readSettings() const {
        return {output_->text().trimmed(), on_->value(), off_->value(), interval_->value(),
            performance_->isChecked(), temperature_->isChecked(), storage_->isChecked(),
            rgbSerial_->text().trimmed(), recordEvents_->isChecked(), recordRgb_->isChecked(),
            exposureMode_->currentIndex() == 1, exposureMode_->currentIndex() == 1 && ultraShort_->isChecked(), exposureUs_->value(),
            frameRateLimit_->value(), power_->isChecked(), upsHatB_->isChecked(),
            exposureMode_->currentIndex() == 2, autoExposureMax_->value(), gainMode_->currentIndex(),
            gainDb_->value(), autoGainMax_->value(), previewGamma_->value(), previewRed_->value(),
            previewBlue_->value(), brightness_->isChecked()};
    }

    void loadSettings(const Settings &settings) {
        output_->setText(settings.outputDirectory);
        on_->setValue(settings.contrastOn);
        off_->setValue(settings.contrastOff);
        interval_->setValue(settings.previewIntervalMs);
        performance_->setChecked(settings.performanceMonitoring);
        temperature_->setChecked(settings.temperatureMonitoring);
        storage_->setChecked(settings.storageMonitoring);
        power_->setChecked(settings.powerMonitoring);
        upsHatB_->setChecked(settings.upsHatBMonitoring);
        upsHatB_->setEnabled(settings.powerMonitoring);
        rgbSerial_->setText(settings.rgbSerial);
        recordEvents_->setChecked(settings.recordEvents);
        recordRgb_->setChecked(settings.recordRgb);
        exposureMode_->setCurrentIndex(settings.rgbManualExposure ? 1 : settings.rgbAutoExposure ? 2 : 0);
        ultraShort_->setChecked(settings.rgbUltraShortExposure);
        ultraShort_->setEnabled(settings.rgbManualExposure);
        exposureUs_->setEnabled(settings.rgbManualExposure);
        exposureUs_->setRange(settings.rgbUltraShortExposure ? 1 : 20,
            settings.rgbUltraShortExposure ? 100 : 1'000'000);
        exposureUs_->setValue(settings.rgbExposureUs);
        frameRateLimit_->setValue(settings.rgbFrameRateLimitFps);
        autoExposureMax_->setValue(settings.rgbAutoExposureMaxUs);
        autoExposureMax_->setEnabled(settings.rgbAutoExposure);
        gainMode_->setCurrentIndex(settings.rgbGainMode);
        gainDb_->setValue(settings.rgbGainDb);
        gainDb_->setEnabled(settings.rgbGainMode == 1);
        autoGainMax_->setValue(settings.rgbAutoGainMaxDb);
        autoGainMax_->setEnabled(settings.rgbGainMode == 2);
        previewGamma_->setValue(settings.rgbPreviewGamma);
        previewRed_->setValue(settings.rgbPreviewRed);
        previewBlue_->setValue(settings.rgbPreviewBlue);
        brightness_->setChecked(settings.rgbBrightnessMonitoring);
    }

    void refreshPreview() {
        lastImage_ = {};
        preview_->clear();
        previewTitle_->setText(previewRgb_ ? "Daheng RGB" : "DVXplorer events");
        preview_->setText(previewRgb_ ? "Waiting for Daheng RGB..." : "Waiting for DVXplorer events...");
    }

    void updateButtons() {
        record_->setText(recording_ ? "Stop recording" : "Start recording");
        record_->setEnabled(recording_ || (ready_ && !busy_));
        previewButton_->setText(previewRgb_ ? "Preview: RGB" : "Preview: Events");
        previewButton_->setEnabled(!recording_ && !busy_ && settings_.recordEvents && settings_.recordRgb);
        eventWindowButton_->setText(QString("Window: %1 ms").arg(eventWindowMs_));
        eventWindowButton_->setEnabled(!previewRgb_ && settings_.recordEvents);
        noiseFilterButton_->setText(filterEventNoise_ ? "Noise filter: On" : "Noise filter: Off");
        noiseFilterButton_->setEnabled(!previewRgb_ && settings_.recordEvents);
        settingsButton_->setEnabled(!recording_ && !busy_);
    }

    Recorder &recorder_;
    Settings settings_;
    std::optional<Settings> pendingSettings_;
    QStackedWidget *pages_ = nullptr;
    QLabel *previewTitle_ = nullptr;
    QPushButton *eventWindowButton_ = nullptr;
    QPushButton *noiseFilterButton_ = nullptr;
    QLabel *preview_ = nullptr;
    QLabel *status_ = nullptr;
    QLabel *rgbStatus_ = nullptr;
    QLabel *rgbImageStatus_ = nullptr;
    QLabel *counts_ = nullptr;
    QLabel *idleEdges_ = nullptr;
    QLabel *rgbCounts_ = nullptr;
    QLabel *monitorStatus_ = nullptr;
    QPushButton *record_ = nullptr;
    QPushButton *previewButton_ = nullptr;
    QPushButton *settingsButton_ = nullptr;
    QPushButton *apply_ = nullptr;
    QLineEdit *output_ = nullptr;
    QSpinBox *on_ = nullptr;
    QSpinBox *off_ = nullptr;
    QSpinBox *interval_ = nullptr;
    QCheckBox *performance_ = nullptr;
    QCheckBox *temperature_ = nullptr;
    QCheckBox *storage_ = nullptr;
    QCheckBox *power_ = nullptr;
    QCheckBox *upsHatB_ = nullptr;
    QCheckBox *recordEvents_ = nullptr;
    QCheckBox *recordRgb_ = nullptr;
    QLineEdit *rgbSerial_ = nullptr;
    QComboBox *exposureMode_ = nullptr;
    QSpinBox *autoExposureMax_ = nullptr;
    QComboBox *gainMode_ = nullptr;
    QDoubleSpinBox *gainDb_ = nullptr;
    QDoubleSpinBox *autoGainMax_ = nullptr;
    QDoubleSpinBox *previewGamma_ = nullptr;
    QDoubleSpinBox *previewRed_ = nullptr;
    QDoubleSpinBox *previewBlue_ = nullptr;
    QCheckBox *brightness_ = nullptr;
    QCheckBox *ultraShort_ = nullptr;
    QSpinBox *exposureUs_ = nullptr;
    QSpinBox *frameRateLimit_ = nullptr;
    QPixmap lastImage_;
    int eventWindowMs_ = 10;
    bool filterEventNoise_ = true;
    bool previewRgb_ = false;
    bool ready_ = false;
    bool recording_ = false;
    bool busy_ = false;
};
} // namespace dvxrec

namespace {
volatile std::sig_atomic_t stopRequested = 0;

void requestStop(int) {
    stopRequested = 1;
}

void logHeadless(const QString &message) {
    std::cout << message.toLocal8Bit().constData() << std::endl;
}
} // namespace

int main(int argc, char **argv) {
    bool headless = false;
    bool autostart = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--headless") headless = true;
        if (std::string_view(argv[i]) == "--autostart") autostart = true;
    }
    if (headless && autostart) {
        std::cerr << "Choose either --headless or --autostart.\n";
        return 2;
    }
    if (headless) {
        QString output;
        for (int i = 1; i < argc; ++i) {
            const std::string_view argument(argv[i]);
            if (argument == "--headless") continue;
            if (argument == "--output" && ++i < argc) {
                output = QString::fromLocal8Bit(argv[i]);
                continue;
            }
            std::cerr << "Usage: dvxplorer_recorder --headless --output /path/to/ssd/recordings\n";
            return 2;
        }
        if (output.trimmed().isEmpty()) {
            std::cerr << "Specify the recording directory with --output (use the SSD mount).\n";
            return 2;
        }
        const auto outputPath = dvxrec::nativePath(output);
        if (!outputPath.is_absolute() || !std::filesystem::is_directory(outputPath)) {
            std::cerr << "--output must be an existing absolute directory on the intended storage device.\n";
            return 2;
        }
        QCoreApplication application(argc, argv);
        dvxrec::Settings settings = dvxrec::loadSavedSettings();
        settings.outputDirectory = output;
        dvxrec::Recorder recorder(settings, false);
        bool started = false;
        bool stopping = false;
        QObject::connect(&recorder, &dvxrec::Recorder::cameraStatus, &application,
            [&](const QString &message, bool ready) {
                logHeadless(message);
                if (ready && !started && !stopping) recorder.start(settings);
            });
        QObject::connect(&recorder, &dvxrec::Recorder::recordingState, &application,
            [&](bool recording, const QString &message) {
                logHeadless(message);
                if (recording) {
                    started = true;
                    if (stopRequested && !stopping) {
                        stopping = true;
                        recorder.stop();
                    }
                }
                else {
                    application.exit(message.startsWith("Saved ") ? 0 : 1);
                }
            });
        QObject::connect(&recorder, &dvxrec::Recorder::rgbCameraStatus, &application,
            [](const QString &message) { logHeadless(message); });
        QObject::connect(&recorder, &dvxrec::Recorder::monitoring, &application,
            [](const QString &message) { if (!message.isEmpty()) logHeadless(message); });
        std::signal(SIGINT, requestStop);
        std::signal(SIGTERM, requestStop);
        QTimer signalTimer;
        QObject::connect(&signalTimer, &QTimer::timeout, &application, [&] {
            if (stopRequested && !stopping) {
                stopping = true;
                if (started) {
                    logHeadless("Stopping and finalizing recording...");
                    recorder.stop();
                }
                else {
                    application.exit(130);
                }
            }
        });
        signalTimer.start(100);
        recorder.launch();
        logHeadless(settings.recordEvents
            ? "Waiting for DVXplorer; Ctrl+C stops and saves after recording starts."
            : "Starting RGB-only recording; Ctrl+C stops and saves after recording starts.");
        return application.exec();
    }
    QApplication application(argc, argv);
    const dvxrec::Settings initial = dvxrec::loadSavedSettings();
    dvxrec::Recorder recorder(initial);
    dvxrec::MainWindow window(recorder, initial);
    bool started = false;
    bool stopping = false;
    bool recording = false;
    if (autostart) {
        QObject::connect(&recorder, &dvxrec::Recorder::cameraStatus, &application,
            [&](const QString &message, bool ready) {
                if (ready && !started && !stopping) recorder.start(initial);
                if (!ready) logHeadless(message);
            });
    }
    QObject::connect(&recorder, &dvxrec::Recorder::recordingState, &application,
        [&](bool isRecording, const QString &message) {
            recording = isRecording;
            if (isRecording) started = true;
            logHeadless(message);
            if (!isRecording && (autostart || stopping)) {
                application.exit(message.startsWith("Saved ") ? 0 : 1);
            }
        });
    QObject::connect(&recorder, &dvxrec::Recorder::rgbCameraStatus, &application,
        [](const QString &message) { logHeadless(message); });
    std::signal(SIGINT, requestStop);
    std::signal(SIGTERM, requestStop);
    auto *signalTimer = new QTimer(&application);
    QObject::connect(signalTimer, &QTimer::timeout, &application, [&] {
        if (stopRequested && !stopping) {
            stopping = true;
            if (recording) {
                logHeadless("Stopping and finalizing recording...");
                recorder.stop();
            }
            else {
                application.exit(0);
            }
        }
    });
    signalTimer->start(100);
    window.show();
    recorder.launch();
    return application.exec();
}

#include "main.moc"
