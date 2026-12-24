// Pictures and sound decoded with libavcodec, in the layouts <media/streams.h> gives them: planes of
// gray, 4:2:0, 4:2:2 or 4:4:4 samples, converted with libswscale from any other, and interleaved
// 16-bit samples of one or two channels, converted and mixed down with libswresample.
#include "ffmpeg.h"
#include <algorithm>
#include <cstring>
#include <optional>
#include <vector>

namespace ffmpeg_media {
namespace {

using desktop::media::Packet;
using desktop::media::Picture;

// A decoder's context, freed with it.
struct Context {
  AVCodecContext *context = nullptr;
  ~Context() { avcodec_free_context(&context); }
};

struct Frame {
  AVFrame *frame = av_frame_alloc();
  ~Frame() { av_frame_free(&frame); }
};

// A packet for the decoder, with its bytes and time.
AVPacket *packetOf(const Packet &from) {
  auto *packet = av_packet_alloc();
  if (!packet || av_new_packet(packet, static_cast<int>(from.data.size())) < 0) {
    av_packet_free(&packet);
    return nullptr;
  }
  if (!from.data.empty()) {
    std::memcpy(packet->data, from.data.data(), from.data.size());
  }
  packet->pts = from.pts;
  packet->duration = from.duration;
  if (from.key) {
    packet->flags |= AV_PKT_FLAG_KEY;
  }
  return packet;
}

// Opens a decoder for `track`, with `threads` threads.
bool openContext(Context &made, const Track &track, int threads) {
  made.context = avcodec_alloc_context3(nullptr);
  if (!made.context) {
    return false;
  }
  const auto *decoder = configure(*made.context, track);
  if (!decoder) {
    return false;
  }
  made.context->thread_count = threads;
  made.context->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
  return avcodec_open2(made.context, decoder, nullptr) >= 0;
}

// What a frame's samples are, or where it does not say, the track's.
Color colorOfFrame(const AVFrame &frame, const Color &track) {
  auto said = [&frame](AVFrameSideDataType type) -> const void * {
    const auto *found = av_frame_get_side_data(&frame, type);
    return found ? found->data : nullptr;
  };
  auto format = static_cast<AVPixelFormat>(frame.format);
  auto fullRange = frame.color_range == AVCOL_RANGE_JPEG || format == AV_PIX_FMT_YUVJ420P ||
                   format == AV_PIX_FMT_YUVJ422P || format == AV_PIX_FMT_YUVJ444P;
  auto color =
      colorOf(frame.color_primaries, frame.color_trc, frame.colorspace, fullRange,
              static_cast<const AVContentLightMetadata *>(said(AV_FRAME_DATA_CONTENT_LIGHT_LEVEL)),
              static_cast<const AVMasteringDisplayMetadata *>(
                  said(AV_FRAME_DATA_MASTERING_DISPLAY_METADATA)))
          .over(track);
  // The decoder's own say of its range stands with any matrix.
  color.fullRange = fullRange;
  return color;
}

class FfVideo : public VideoDecoder {
public:
  bool open(const Track &track, unsigned threads) {
    track_ = track;
    return openContext(context_, track, static_cast<int>(std::clamp(threads, 1u, 16u)));
  }

  ~FfVideo() override { sws_freeContext(converter_); }

  bool send(const Packet &packet) override {
    auto *made = packetOf(packet);
    if (!made) {
      return false;
    }
    auto sent = avcodec_send_packet(context_.context, made);
    if (sent == AVERROR(EAGAIN)) {
      // It holds pictures not yet received; the packet goes in once they are.
      waiting_ = made;
      return true;
    }
    av_packet_free(&made);
    return sent >= 0;
  }

  bool receive(Picture &picture) override {
    for (;;) {
      av_frame_unref(frame_.frame);
      auto received = avcodec_receive_frame(context_.context, frame_.frame);
      if (received == AVERROR(EAGAIN) && waiting_) {
        auto sent = avcodec_send_packet(context_.context, waiting_);
        av_packet_free(&waiting_);
        if (sent >= 0) {
          continue;
        }
        return false;
      }
      if (received < 0) {
        return false;
      }
      return pictureOf(*frame_.frame, picture);
    }
  }

  void drain() override {
    if (waiting_) {
      avcodec_send_packet(context_.context, waiting_);
      av_packet_free(&waiting_);
    }
    avcodec_send_packet(context_.context, nullptr);
  }

  void reset() override {
    av_packet_free(&waiting_);
    avcodec_flush_buffers(context_.context);
  }

private:
  // The frame as the engine's planes, converted where its layout is none of theirs.
  bool pictureOf(const AVFrame &frame, Picture &picture) {
    picture = Picture{};
    auto format = static_cast<AVPixelFormat>(frame.format);
    const auto *layout = av_pix_fmt_desc_get(format);
    if (!layout || frame.width <= 0 || frame.height <= 0) {
      return false;
    }
    picture.pts = frame.best_effort_timestamp != AV_NOPTS_VALUE ? frame.best_effort_timestamp
                  : frame.pts != AV_NOPTS_VALUE                ? frame.pts
                                                               : 0;
    picture.width = static_cast<uint32_t>(frame.width);
    picture.height = static_cast<uint32_t>(frame.height);
    picture.color = colorOfFrame(frame, track_.color);
    const AVFrame *shown = &frame;
    if (!direct(*layout, frame)) {
      shown = converted(frame, *layout);
      if (!shown) {
        return false;
      }
      layout = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(shown->format));
      // libswscale makes BT.601's limited range from RGB.
      if (layout->log2_chroma_w == 0 && (av_pix_fmt_desc_get(format)->flags & AV_PIX_FMT_FLAG_RGB)) {
        picture.color.matrix = 6;
        picture.color.fullRange = false;
      }
    }
    picture.depth = static_cast<uint8_t>(layout->comp[0].depth);
    auto planes = layout->nb_components >= 3 ? 3 : 1;
    picture.chroma = planes == 1                    ? Picture::Chroma::kGray
                     : layout->log2_chroma_w == 0   ? Picture::Chroma::kFull444
                     : layout->log2_chroma_h == 0   ? Picture::Chroma::kHalf422
                                                    : Picture::Chroma::kHalf420;
    for (int plane = 0; plane < planes; ++plane) {
      picture.planes[plane] = shown->data[plane];
      picture.strides[plane] = static_cast<size_t>(shown->linesize[plane]);
    }
    return true;
  }

  // Whether the engine takes the frame's samples as they are: gray, or planes of 4:2:0, 4:2:2 or
  // 4:4:4 samples, perhaps with an alpha plane it leaves alone, little-endian at 8 to 16 bits, with
  // rows from the top down.
  static bool direct(const AVPixFmtDescriptor &layout, const AVFrame &frame) {
    constexpr auto kRefused = AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_BE |
                              AV_PIX_FMT_FLAG_BITSTREAM | AV_PIX_FMT_FLAG_FLOAT |
                              AV_PIX_FMT_FLAG_HWACCEL;
    if (layout.flags & kRefused) {
      return false;
    }
    auto depth = layout.comp[0].depth;
    if (depth < 8 || depth > 16) {
      return false;
    }
    auto components = layout.nb_components - ((layout.flags & AV_PIX_FMT_FLAG_ALPHA) ? 1 : 0);
    if (components != 1 && components != 3) {
      return false;
    }
    for (int component = 0; component < components; ++component) {
      const auto &each = layout.comp[component];
      if (each.plane != component || each.offset != 0 || each.step != (depth > 8 ? 2 : 1) ||
          each.depth != depth || each.shift != 0 || frame.linesize[component] <= 0) {
        return false;
      }
    }
    auto width = layout.log2_chroma_w, height = layout.log2_chroma_h;
    return components == 1 || (width == 1 && height == 1) || (width == 1 && height == 0) ||
           (width == 0 && height == 0);
  }

  // The frame as 8-bit planes of 4:4:4 samples where it has as many, or RGB, or 4:2:0 otherwise.
  const AVFrame *converted(const AVFrame &frame, const AVPixFmtDescriptor &layout) {
    auto full = (layout.flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL)) ||
                layout.log2_chroma_w == 0;
    auto into = full ? AV_PIX_FMT_YUV444P : AV_PIX_FMT_YUV420P;
    auto &made = *output_.frame;
    if (made.width != frame.width || made.height != frame.height || made.format != into) {
      av_frame_unref(&made);
      made.width = frame.width;
      made.height = frame.height;
      made.format = into;
      if (av_frame_get_buffer(&made, 0) < 0) {
        return nullptr;
      }
    }
    converter_ = sws_getCachedContext(converter_, frame.width, frame.height,
                                      static_cast<AVPixelFormat>(frame.format), frame.width,
                                      frame.height, into, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!converter_ || sws_scale(converter_, frame.data, frame.linesize, 0, frame.height, made.data,
                                 made.linesize) < 0) {
      return nullptr;
    }
    return &made;
  }

  Track track_;
  Context context_;
  Frame frame_, output_;
  AVPacket *waiting_ = nullptr;
  SwsContext *converter_ = nullptr;
};

class FfAudio : public AudioDecoder {
public:
  bool open(const Track &track) {
    if (!openContext(context_, track, 1)) {
      return false;
    }
    rate = track.rate;
    channels = std::clamp(track.channels, 1u, 2u);
    return true;
  }

  ~FfAudio() override {
    swr_free(&mixer_);
    av_channel_layout_uninit(&inLayout_);
  }

  bool decode(const Packet &packet, std::vector<int16_t> &into) override {
    auto *made = packetOf(packet);
    if (!made) {
      return false;
    }
    auto sent = avcodec_send_packet(context_.context, made);
    while (sent == AVERROR(EAGAIN)) {
      if (!take(into)) {
        break;
      }
      sent = avcodec_send_packet(context_.context, made);
    }
    av_packet_free(&made);
    if (sent < 0) {
      return false;
    }
    take(into);
    return true;
  }

  void reset() override {
    avcodec_flush_buffers(context_.context);
    swr_free(&mixer_);
  }

private:
  // Every frame decoded so far, appended; whether there was any.
  bool take(std::vector<int16_t> &into) {
    auto any = false;
    while (avcodec_receive_frame(context_.context, frame_.frame) >= 0) {
      any = true;
      append(*frame_.frame, into);
      av_frame_unref(frame_.frame);
    }
    return any;
  }

  // A frame's samples, converted to 16 bits, and mixed down to two channels from more.
  void append(const AVFrame &frame, std::vector<int16_t> &into) {
    if (!mixer_ || frame.format != inFormat_ || frame.sample_rate != inRate_ ||
        av_channel_layout_compare(&frame.ch_layout, &inLayout_) != 0) {
      swr_free(&mixer_);
      av_channel_layout_uninit(&inLayout_);
      if (av_channel_layout_copy(&inLayout_, &frame.ch_layout) < 0) {
        return;
      }
      inFormat_ = frame.format;
      inRate_ = frame.sample_rate;
      AVChannelLayout out;
      av_channel_layout_default(&out, frame.ch_layout.nb_channels >= 2 ? 2 : 1);
      if (swr_alloc_set_opts2(&mixer_, &out, AV_SAMPLE_FMT_S16, frame.sample_rate,
                              &frame.ch_layout, static_cast<AVSampleFormat>(frame.format),
                              frame.sample_rate, 0, nullptr) < 0 ||
          swr_init(mixer_) < 0) {
        swr_free(&mixer_);
        return;
      }
      rate = static_cast<uint32_t>(frame.sample_rate);
      channels = static_cast<uint32_t>(out.nb_channels);
    }
    auto most = swr_get_out_samples(mixer_, frame.nb_samples);
    if (most <= 0) {
      return;
    }
    auto at = into.size();
    into.resize(at + static_cast<size_t>(most) * channels);
    auto *out = reinterpret_cast<uint8_t *>(into.data() + at);
    auto made = swr_convert(mixer_, &out, most, frame.extended_data, frame.nb_samples);
    into.resize(at + static_cast<size_t>(std::max(made, 0)) * channels);
  }

  Context context_;
  Frame frame_;
  SwrContext *mixer_ = nullptr;
  AVChannelLayout inLayout_{};
  int inFormat_ = -1, inRate_ = 0;
};
} // namespace

std::unique_ptr<VideoDecoder> openVideo(const Track &track, unsigned threads) {
  auto decoder = std::make_unique<FfVideo>();
  return decoder->open(track, threads) ? std::move(decoder) : nullptr;
}

std::unique_ptr<AudioDecoder> openAudio(const Track &track) {
  auto decoder = std::make_unique<FfAudio>();
  return decoder->open(track) ? std::move(decoder) : nullptr;
}
} // namespace ffmpeg_media
