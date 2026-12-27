#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace relayim::protocol {

struct NeedMore {};

enum class FrameError { invalid_length, truncated_frame, stream_closed };

// std::string 持有一帧完整正文，可以包含零字节。
using FrameResult = std::variant<NeedMore, std::string, FrameError>;

class FrameCodec {
public:
    static constexpr std::size_t header_size = 4;
    static constexpr std::size_t max_body_size = 65536;
    using Header = std::array<std::uint8_t, header_size>;

    FrameCodec() = default;
    FrameCodec(const FrameCodec&) = delete;
    FrameCodec& operator=(const FrameCodec&) = delete;

    static std::optional<Header> encode_header(std::size_t size) noexcept;
    static std::optional<std::uint32_t> decode_header(const Header& header) noexcept;
    static std::optional<std::string> encode(std::string_view body);

    // 每次最多交付一帧，推进 input 至未消费字节。NeedMore 表示已消费整个片段。
    FrameResult push(std::string_view& input);
    // EOF 或超时调用。残帧被丢弃，解码器进入终止状态。
    std::optional<FrameError> finish() noexcept;

private:
    Header header_{};
    std::size_t header_used_ = 0;
    std::size_t expected_ = 0;
    std::string body_;
    std::optional<FrameError> error_;
    bool finished_ = false;
};

} // namespace relayim::protocol
