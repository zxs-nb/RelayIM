#include "protocol/frame_codec.hpp"

#include <algorithm>
#include <utility>

namespace relayim::protocol {

std::optional<FrameCodec::Header> FrameCodec::encode_header(std::size_t size) noexcept
{
    if (size == 0 || size > max_body_size) {
        return std::nullopt;
    }
    return Header{static_cast<std::uint8_t>(size >> 24),
                  static_cast<std::uint8_t>(size >> 16),
                  static_cast<std::uint8_t>(size >> 8),
                  static_cast<std::uint8_t>(size)};
}

std::optional<std::uint32_t> FrameCodec::decode_header(const Header& header) noexcept
{
    std::uint32_t size = 0;
    for (auto byte : header) {
        size = (size << 8) | byte;
    }
    if (size == 0 || size > max_body_size) {
        return std::nullopt;
    }
    return size;
}

std::optional<std::string> FrameCodec::encode(std::string_view body)
{
    const auto header = encode_header(body.size());
    if (!header) {
        return std::nullopt;
    }
    std::string encoded;
    encoded.reserve(header_size + body.size());
    encoded.append(reinterpret_cast<const char*>(header->data()), header->size());
    encoded.append(body);
    return encoded;
}

FrameResult FrameCodec::push(std::string_view& input)
{
    if (error_) {
        return *error_;
    }
    if (finished_) {
        return FrameError::stream_closed;
    }
    if (expected_ == 0) {
        while (header_used_ < header_size && !input.empty()) {
            header_[header_used_++] = static_cast<std::uint8_t>(input.front());
            input.remove_prefix(1);
        }
        if (header_used_ < header_size) {
            return NeedMore{};
        }
        const auto size = decode_header(header_);
        if (!size) {
            error_ = FrameError::invalid_length;
            return *error_;
        }
        expected_ = *size;
    }

    const auto count = std::min(expected_ - body_.size(), input.size());
    if (count != 0) {
        body_.append(input.data(), count);
        input.remove_prefix(count);
    }
    if (body_.size() != expected_) {
        return NeedMore{};
    }

    header_used_ = 0;
    expected_ = 0;
    return std::exchange(body_, {});
}

std::optional<FrameError> FrameCodec::finish() noexcept
{
    if (!finished_) {
        finished_ = true;
        if (!error_ && header_used_ != 0) {
            error_ = FrameError::truncated_frame;
        }
        std::string{}.swap(body_);
    }
    return error_;
}

} // namespace relayim::protocol
