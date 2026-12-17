#pragma once

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <iostream>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <syncstream>
#include <thread>
#include <utility>

#include <fcntl.h>
#include <linux/i2c.h>
#include <linux/i2c-dev.h>
#include <linux/netlink.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

namespace dvxrec {

struct PowerSample {
    std::chrono::steady_clock::time_point sampledAt{};
    std::optional<double> voltage, batteryVoltage, batteryCurrent, batteryPower, batteryLevel;
    std::optional<unsigned> flags;
    std::optional<double> usbFanLimitMa;
    std::optional<unsigned long long> usbRemovals;
};

// These commands are fixed strings. GNU timeout bounds the firmware query;
// neither the subprocess nor I2C access runs on the capture thread.
inline std::string readFirmware(const char *command) {
    std::string result;
    if (FILE *pipe = ::popen(command, "r")) {
        char buffer[256];
        while (std::fgets(buffer, sizeof(buffer), pipe)) result += buffer;
        if (::pclose(pipe) != 0) result.clear();
    }
    return result;
}

inline std::optional<double> parseSupplyVoltage(const std::string &output) {
    const auto channel = output.find("EXT5V_V ");
    const auto equals = output.find('=', channel);
    if (channel == std::string::npos || equals == std::string::npos) return std::nullopt;
    const char *begin = output.c_str() + equals + 1;
    char *end = nullptr;
    const double value = std::strtod(begin, &end);
    if (end == begin || *end != 'V' || !std::isfinite(value) || value <= 0 || value > 6)
        return std::nullopt;
    return value;
}

inline std::optional<unsigned> parseThrottleFlags(const std::string &output) {
    constexpr std::string_view prefix = "throttled=0x";
    if (!output.starts_with(prefix)) return std::nullopt;
    const char *begin = output.c_str() + prefix.size();
    char *end = nullptr;
    errno = 0;
    const auto result = std::strtoul(begin, &end, 16);
    if (end == begin || (*end != '\n' && *end != '\r' && *end != '\0') || errno || result > UINT32_MAX)
        return std::nullopt;
    return static_cast<unsigned>(result);
}

inline std::optional<double> usbFanLimitMa() {
    // Device-tree cells are big endian, not text or native-endian integers.
    std::ifstream file("/proc/device-tree/chosen/power/usb_max_current_enable", std::ios::binary);
    unsigned char bytes[4]{};
    if (!file.read(reinterpret_cast<char *>(bytes), sizeof(bytes))) return std::nullopt;
    return (bytes[0] || bytes[1] || bytes[2] || bytes[3]) ? 1600.0 : 600.0;
}

inline bool usbDeviceRemoved(std::string_view message) {
    bool removed = false, usb = false, device = false;
    while (!message.empty()) {
        const auto end = message.find('\0');
        const auto field = message.substr(0, end);
        removed |= field == "ACTION=remove";
        usb |= field == "SUBSYSTEM=usb";
        device |= field == "DEVTYPE=usb_device";
        if (end == std::string_view::npos) break;
        message.remove_prefix(end + 1);
    }
    return removed && usb && device;
}

inline std::optional<std::uint16_t> readIna219Register(int fd, std::uint8_t reg) {
    // Repeated-start register read, with no writes to the sensor configuration.
    std::uint8_t bytes[2]{};
    i2c_msg messages[2]{{0x42, 0, 1, &reg}, {0x42, I2C_M_RD, 2, bytes}};
    i2c_rdwr_ioctl_data transfer{messages, 2};
    if (::ioctl(fd, I2C_RDWR, &transfer) != 2) return std::nullopt;
    return static_cast<std::uint16_t>((bytes[0] << 8) | bytes[1]);
}

inline void decodeBattery(PowerSample &sample, std::uint16_t configuration,
                          std::uint16_t bus, std::uint16_t shunt) {
    // Waveshare UPS HAT (B): INA219, 0.1-ohm shunt, 2S Li-ion pack.
    // Require continuous shunt+bus measurement; the INA219 powers up in this mode.
    if ((configuration & 7) != 7) return;
    const double voltage = (bus >> 3) * 0.004;
    if (voltage < 5 || voltage > 9) return;
    sample.batteryVoltage = voltage;
    sample.batteryLevel = std::clamp((voltage - 6.0) / 2.4 * 100.0, 0.0, 100.0);
    const int signedShunt = shunt >= 0x8000 ? static_cast<int>(shunt) - 65536 : shunt;
    const int fullScale = 4000 << ((configuration >> 11) & 3);
    // Saturation or ADC overflow: a number at the limit is not a valid current.
    if (std::abs(signedShunt) >= fullScale - 8 || (bus & 1)) return;
    const double current = signedShunt * 0.0001; // 10 µV / 0.1 ohm
    sample.batteryCurrent = current; // negative = discharge, positive = charge
    sample.batteryPower = voltage * current;
}

inline void readBattery(PowerSample &sample) {
    // Only called when the operator explicitly enables this HAT model.
    const int fd = ::open("/dev/i2c-1", O_RDWR | O_CLOEXEC);
    if (fd < 0) return;
    // Do not access a device already bound to a kernel driver.
    if (::ioctl(fd, I2C_SLAVE, 0x42) == 0) {
        const auto configuration = readIna219Register(fd, 0);
        const auto bus = readIna219Register(fd, 2);
        const auto shunt = readIna219Register(fd, 1);
        if (configuration && bus && shunt) decodeBattery(sample, *configuration, *bus, *shunt);
    }
    ::close(fd);
}

class PowerMonitor {
public:
    PowerMonitor(bool battery, std::string sessionName)
        : battery_(battery), sessionName_(std::move(sessionName)) {
        // Kernel uevents are available without reading privileged kernel logs.
        socket_ = ::socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT);
        if (socket_ >= 0) {
            sockaddr_nl address{};
            address.nl_family = AF_NETLINK;
            address.nl_groups = 1;
            int bufferSize = 256 * 1024;
            (void)::setsockopt(socket_, SOL_SOCKET, SO_RCVBUF, &bufferSize, sizeof(bufferSize));
            if (::bind(socket_, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0) {
                ::close(socket_);
                socket_ = -1;
            }
        }
        try {
            thread_ = std::thread([this] { run(); });
        }
        catch (...) {
            if (socket_ >= 0) ::close(socket_);
            throw;
        }
    }

    ~PowerMonitor() { stop(); if (socket_ >= 0) ::close(socket_); }
    PowerMonitor(const PowerMonitor &) = delete;
    PowerMonitor &operator=(const PowerMonitor &) = delete;

    PowerSample snapshot() const {
        std::lock_guard lock(mutex_);
        return latest_;
    }

    void stop() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_one();
        if (thread_.joinable()) thread_.join();
    }

private:
    void drainUsb() {
        if (socket_ < 0 || !usbValid_) return;
        char data[8192];
        for (;;) {
            sockaddr_nl sender{};
            socklen_t length = sizeof(sender);
            const auto size = ::recvfrom(socket_, data, sizeof(data), MSG_TRUNC,
                reinterpret_cast<sockaddr *>(&sender), &length);
            if (size < 0) {
                if (errno == EINTR) continue;
                if (errno != EAGAIN && errno != EWOULDBLOCK) usbValid_ = false;
                break;
            }
            if (size == 0) { usbValid_ = false; break; }
            if (size > static_cast<ssize_t>(sizeof(data))) { usbValid_ = false; break; }
            if (sender.nl_pid != 0) continue;
            const std::string_view message(data, static_cast<size_t>(size));
            if (usbDeviceRemoved(message)) {
                ++usbRemovals_;
                const auto end = message.find('\0');
                std::osyncstream(std::clog) << utcTime() << " [power " << sessionName_ << "] USB "
                    << message.substr(0, end) << '\n' << std::flush;
            }
        }
    }

    static std::string utcTime() {
        const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm utc{};
        if (!::gmtime_r(&now, &utc)) return {};
        char text[32]{};
        std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &utc);
        return text;
    }

    static std::string number(const std::optional<double> &value) {
        if (!value) return "n/a";
        std::ostringstream stream;
        stream.precision(4);
        stream << *value;
        return stream.str();
    }

    void run() {
        using namespace std::chrono_literals;
        const auto started = std::chrono::steady_clock::now();
        for (;;) {
            const auto next = std::chrono::steady_clock::now() + 1s;
            PowerSample sample;
            sample.usbFanLimitMa = usbFanLimitMa();
            sample.voltage = parseSupplyVoltage(readFirmware(
                "timeout -k 0.1s 0.3s vcgencmd pmic_read_adc EXT5V_V 2>/dev/null"));
            sample.flags = parseThrottleFlags(readFirmware(
                "timeout -k 0.1s 0.3s vcgencmd get_throttled 2>/dev/null"));
            if (battery_) readBattery(sample);
            drainUsb();
            if (socket_ >= 0 && usbValid_) sample.usbRemovals = usbRemovals_;
            sample.sampledAt = std::chrono::steady_clock::now();
            std::osyncstream(std::clog) << utcTime() << " [power " << sessionName_ << " +"
                << std::chrono::duration<double>(sample.sampledAt - started).count()
                << "s] 5V=" << number(sample.voltage) << "V flags="
                << (sample.flags ? std::to_string(*sample.flags) : "n/a")
                << " undervoltage=" << (sample.flags ? ((*sample.flags & 1u) ? "YES" : "no") : "n/a")
                << " throttled=" << (sample.flags ? ((*sample.flags & 4u) ? "YES" : "no") : "n/a")
                << " USB/fan limit=" << number(sample.usbFanLimitMa) << "mA"
                << " USB removals=" << (sample.usbRemovals ? std::to_string(*sample.usbRemovals) : "n/a")
                << " battery=" << number(sample.batteryVoltage) << "V "
                << number(sample.batteryCurrent) << "A " << number(sample.batteryPower) << "W"
                << " battery level estimate=" << number(sample.batteryLevel) << "%"
                << '\n' << std::flush;
            {
                std::unique_lock lock(mutex_);
                latest_ = sample;
                if (wake_.wait_until(lock, next, [this] { return stopping_; })) break;
            }
        }
        // Capture removals queued since the last sample, including during finalization.
        drainUsb();
        std::lock_guard lock(mutex_);
        latest_.usbRemovals = socket_ >= 0 && usbValid_
            ? std::optional<unsigned long long>(usbRemovals_) : std::nullopt;
    }

    const bool battery_;
    const std::string sessionName_;
    int socket_ = -1;
    bool usbValid_ = true;
    unsigned long long usbRemovals_ = 0;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    PowerSample latest_;
    std::thread thread_;
};

} // namespace dvxrec
