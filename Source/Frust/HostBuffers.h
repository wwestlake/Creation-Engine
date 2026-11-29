#pragma once

#include <cstdint>
#include <optional>
#include <span>

namespace ce::frust
{
// Host-side views of FRust's own buffer types, read in place while a host function runs.
//
// Ownership and lifetime: FRust owns the memory. The host reads it only for the duration of the call, copies anything it
// keeps, and never stores or frees a pointer it was handed. Writes go only into an Array the caller passed for that purpose.
//
// A Vector<T> arrives as a pointer to { data, length, capacity } (see FrustLang LANGUAGE_GAPS.md #3), so its length is
// known and checked. An Array<T, N> arrives as a bare pointer: N is a compile-time constant of the FRust type, so the
// caller must pass the element count and the host can only bound it by a limit, not by the allocation.
struct VectorHeader
{
    const void* data;
    std::int64_t length;
    std::int64_t capacity;
};

inline constexpr std::int64_t maximumHostBufferElements = std::int64_t{1} << 24;

template <typename T>
[[nodiscard]] std::optional<std::span<const T>> ReadVector(const void* header, std::int64_t maximumElements = maximumHostBufferElements)
{
    if (header == nullptr) return std::nullopt;
    const auto& vector = *static_cast<const VectorHeader*>(header);
    if (vector.length < 0 || vector.length > vector.capacity || vector.length > maximumElements) return std::nullopt;
    if (vector.length > 0 && vector.data == nullptr) return std::nullopt;
    return std::span<const T>(static_cast<const T*>(vector.data), static_cast<std::size_t>(vector.length));
}

template <typename T>
[[nodiscard]] std::optional<std::span<const T>> ReadArray(const void* data, std::int64_t count, std::int64_t maximumElements = maximumHostBufferElements)
{
    if (data == nullptr || count < 0 || count > maximumElements) return std::nullopt;
    return std::span<const T>(static_cast<const T*>(data), static_cast<std::size_t>(count));
}

template <typename T>
[[nodiscard]] std::optional<std::span<T>> WriteArray(void* data, std::int64_t count, std::int64_t maximumElements = maximumHostBufferElements)
{
    if (data == nullptr || count < 0 || count > maximumElements) return std::nullopt;
    return std::span<T>(static_cast<T*>(data), static_cast<std::size_t>(count));
}
} // namespace ce::frust
