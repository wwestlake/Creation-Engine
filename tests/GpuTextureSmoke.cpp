// Block compression of texture assets (Material/GpuTexture.h): formats chosen, every level present and the right size, the
// decoded image close to the source, damaged payloads refused.
#include "Material/GpuTexture.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace ce::material;

namespace
{
int failures = 0;
void Check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++failures;
}

double Psnr(const std::vector<std::uint8_t>& source, int channels, const std::vector<std::uint8_t>& decoded, int w, int h, int compare)
{
    double error = 0;
    for (int i = 0; i < w * h; ++i)
        for (int k = 0; k < compare; ++k) {
            const double d = static_cast<double>(source[static_cast<std::size_t>(i * channels + k)]) - decoded[static_cast<std::size_t>(i * 4 + k)];
            error += d * d;
        }
    const double mse = error / (static_cast<double>(w) * h * compare);
    return mse <= 1e-9 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / mse);
}
} // namespace

int main()
{
    // An opaque photo-like image: smooth gradients plus mild noise, sized so neither side is a multiple of four.
    const int w = 301, h = 203;
    std::vector<std::uint8_t> rgb(static_cast<std::size_t>(w * h * 3));
    std::srand(7);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            auto* p = &rgb[static_cast<std::size_t>((y * w + x) * 3)];
            p[0] = static_cast<std::uint8_t>(std::min(255, x * 255 / w + std::rand() % 6));
            p[1] = static_cast<std::uint8_t>(std::min(255, y * 255 / h + std::rand() % 6));
            p[2] = static_cast<std::uint8_t>(128 + 100 * std::sin(x * 0.05) * std::cos(y * 0.05));
        }
    const auto bc1 = CompressTexture(rgb.data(), w, h, 3, 4, 0xABCD, 12345);
    const auto header = ParseGpuTexture(bc1.data(), bc1.size());
    Check(header.has_value(), "opaque image compresses and parses");
    if (header) {
        Check(header->format == GpuTextureFormat::bc1, "opaque RGB becomes BC1");
        Check(header->levels.size() == 9, "301 x 203 has 9 levels (down to 1 x 1)");
        Check(header->levels.back().width == 1 && header->levels.back().height == 1, "last level is 1 x 1");
        Check(header->sourceRevision == 4 && header->sourceCrc == 0xABCD && header->sourceBytes == 12345 && header->sourceChannels == 3,
              "header keeps source revision, checksum, size and channels");
        std::uint64_t levelBytes = 0;
        for (const auto& l : header->levels) levelBytes += l.size;
        Check(header->levels[0].size == 76u * 51u * 8u, "level 0 is 76 x 51 blocks of 8 bytes");
        const double ratio = static_cast<double>(UncompressedBytes(w, h, 4)) / static_cast<double>(levelBytes);
        std::printf("  BC1: %zu bytes for %d x %d, %.1fx smaller than RGBA8 with mips\n", bc1.size(), w, h, ratio);
        Check(ratio > 7.5, "BC1 is about 8x smaller than RGBA8");
        const auto decoded = DecodeLevel(*header, bc1.data(), bc1.size(), 0);
        const double psnr = Psnr(rgb, 3, decoded, w, h, 3);
        std::printf("  BC1 level 0 PSNR %.1f dB\n", psnr);
        Check(psnr > 32.0, "BC1 decodes close to the source (PSNR > 32 dB)");
        Check(DecodeLevel(*header, bc1.data(), bc1.size(), 8).size() == 4, "the 1 x 1 level decodes");
    }

    // Colour with alpha: a soft-edged disc.
    const int s = 128;
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(s * s * 4));
    for (int y = 0; y < s; ++y)
        for (int x = 0; x < s; ++x) {
            auto* p = &rgba[static_cast<std::size_t>((y * s + x) * 4)];
            const double d = std::hypot(x - s / 2.0, y - s / 2.0) / (s / 2.0);
            p[0] = 220; p[1] = static_cast<std::uint8_t>(80 + x); p[2] = 40;
            p[3] = static_cast<std::uint8_t>(std::clamp(255.0 * (1.2 - d * 1.2), 0.0, 255.0));
        }
    const auto bc3 = CompressTexture(rgba.data(), s, s, 4, 1, 0, 0);
    const auto h3 = ParseGpuTexture(bc3.data(), bc3.size());
    Check(h3 && h3->format == GpuTextureFormat::bc3, "translucent RGBA becomes BC3");
    if (h3) {
        Check(h3->levels.size() == 8 && h3->levels[0].size == 32u * 32u * 16u, "128 x 128 BC3: 8 levels, 16-byte blocks");
        const auto decoded = DecodeLevel(*h3, bc3.data(), bc3.size(), 0);
        double alphaError = 0;
        for (int i = 0; i < s * s; ++i) alphaError = std::max(alphaError, std::abs(static_cast<double>(rgba[static_cast<std::size_t>(i * 4 + 3)]) - decoded[static_cast<std::size_t>(i * 4 + 3)]));
        std::printf("  BC3 largest alpha error %.0f of 255, colour PSNR %.1f dB\n", alphaError, Psnr(rgba, 4, decoded, s, s, 3));
        Check(alphaError <= 12.0, "BC3 alpha within 12 of the source everywhere");
    }
    std::vector<std::uint8_t> opaqueRgba(rgba);
    for (int i = 0; i < s * s; ++i) opaqueRgba[static_cast<std::size_t>(i * 4 + 3)] = 255;
    const auto h1 = CompressTexture(opaqueRgba.data(), s, s, 4, 1, 0, 0);
    Check(ParseGpuTexture(h1.data(), h1.size()) && ParseGpuTexture(h1.data(), h1.size())->format == GpuTextureFormat::bc1,
          "RGBA whose alpha is all 255 becomes BC1");

    // One channel (a mask or height map).
    std::vector<std::uint8_t> grey(static_cast<std::size_t>(64 * 64));
    for (int i = 0; i < 64 * 64; ++i) grey[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((i % 64) * 4);
    const auto bc4 = CompressTexture(grey.data(), 64, 64, 1, 1, 0, 0);
    const auto h4 = ParseGpuTexture(bc4.data(), bc4.size());
    Check(h4 && h4->format == GpuTextureFormat::bc4, "one channel becomes BC4");
    if (h4) {
        const auto decoded = DecodeLevel(*h4, bc4.data(), bc4.size(), 0);
        Check(Psnr(grey, 1, decoded, 64, 64, 1) > 40.0, "BC4 decodes a ramp closely (PSNR > 40 dB)");
    }

    // Damage.
    auto truncated = bc1;
    truncated.resize(truncated.size() - 10);
    Check(!ParseGpuTexture(truncated.data(), truncated.size()).has_value(), "a truncated payload is refused");
    auto foreign = bc1;
    foreign[0] = 'X';
    Check(!ParseGpuTexture(foreign.data(), foreign.size()).has_value(), "a payload without the DJGT mark is refused");
    Check(CompressTexture(rgb.data(), 0, 10, 3, 0, 0, 0).empty(), "an empty image is refused");
    Check(GpuTextureLogicalPath("Derived/", "asset:1234-abcd") == "Derived/textures/asset1234-abcd.djgt",
          "logical path keeps letters, digits and '-'");

    std::printf("%s (%d failures)\n", failures == 0 ? "ALL PASSED" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}
