#pragma once

// See docs/SDK-services.md.

#include "starlet/sdk/thp.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>

namespace starlet::thp {

class Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct Plane {
    std::uint8_t* data;
    std::size_t size;
};

class VideoDecoder {
public:
    VideoDecoder();
    ~VideoDecoder();
    VideoDecoder(const VideoDecoder&) = delete;
    VideoDecoder& operator=(const VideoDecoder&) = delete;
    // Into GX I8 tiles: Y, U and V. A failed decode leaves the planes unchanged.
    void decode(const std::uint8_t* frame, std::size_t size, unsigned width, unsigned height,
                std::array<Plane, 3> planes);
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// False without a valid start-of-frame segment.
bool frame_size(const std::uint8_t* frame, std::size_t size, unsigned& width, unsigned& height);

constexpr unsigned audio_sample_limit = 8192;

// These throw Error for metadata outside the file or the decoder's limits.
sdk::THPHeader read_header(const std::uint8_t* bytes, std::size_t size, std::uint64_t file_bytes);
sdk::THPFrameCompInfo read_components(const std::uint8_t* bytes, std::size_t size);
sdk::THPVideoInfo read_video_info(const std::uint8_t* bytes, std::size_t size);
sdk::THPAudioInfo read_audio_info(const std::uint8_t* bytes, std::size_t size);
std::array<std::uint32_t, 16> read_frame_sizes(const std::uint8_t* frame, std::size_t size,
                                               const sdk::THPFrameCompInfo& components, unsigned audio_tracks);
// Right before left, interleaved or planar; mono fills both. Returns the samples per channel.
unsigned decode_audio(const std::uint8_t* record, std::size_t size, std::int16_t* output, std::size_t output_samples,
                      unsigned max_samples, bool planar = false);

} // namespace starlet::thp
