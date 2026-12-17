#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace dvxrec {

// Diagnostics use the received Bayer samples, before any preview corrections.
struct RgbBrightness {
    std::array<std::uint64_t, 16> histogram{};
    std::uint64_t samples = 0, sum = 0, dark = 0, bright = 0, frames = 0;
    void add(const std::uint8_t *pixels, std::uint32_t width, std::uint32_t height) {
        // Sample all four Bayer phases on a sparse grid (roughly 1/64 of pixels).
        for (std::uint32_t y = 0; y + 1 < height; y += 16) {
            for (std::uint32_t x = 0; x + 1 < width; x += 16) {
                const auto p = std::size_t(y) * width + x;
                for (auto v : {pixels[p], pixels[p + 1], pixels[p + width], pixels[p + width + 1]}) {
                    ++histogram[v / 16]; ++samples; sum += v;
                    dark += v <= 5; bright += v >= 250;
                }
            }
        }
        ++frames;
    }
    void merge(const RgbBrightness &other) {
        for (std::size_t i = 0; i < histogram.size(); ++i) histogram[i] += other.histogram[i];
        samples += other.samples; sum += other.sum; dark += other.dark;
        bright += other.bright; frames += other.frames;
    }
};

inline std::array<std::uint8_t, 256> rgbPreviewLut(double gamma, double multiplier) {
    std::array<std::uint8_t, 256> lut{};
    for (std::size_t i = 0; i < lut.size(); ++i) {
        const double linear = std::clamp(i * multiplier / 255.0, 0.0, 1.0);
        lut[i] = static_cast<std::uint8_t>(std::lround(255 * std::pow(linear, 1.0 / gamma)));
    }
    return lut;
}
} // namespace dvxrec
