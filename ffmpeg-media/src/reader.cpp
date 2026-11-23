// Containers read with libavformat, through Previewer, which reads the file for the extension:
// each cursor opens a demuxer of its own over the same file, so that a film's pictures and its sound
// are read on their own threads, as <media/streams.h> asks.
#include "ffmpeg.h"
#include <algorithm>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace ffmpeg_media {
namespace {

using desktop::media::Cursor;
using desktop::media::Packet;
using desktop::media::Time;

constexpr int kIoBuffer = 64 * 1024;

// How many packets opening a transport stream looks through for an ADTS stream's first header.
constexpr int kMostLookedFor = 2000;

// FFmpeg's reads of the file, at a place of their own.
class Io {
public:
  explicit Io(std::shared_ptr<Source> source) : source_(std::move(source)) {
    auto *buffer = static_cast<uint8_t *>(av_malloc(kIoBuffer));
    if (buffer) {
      context_ = avio_alloc_context(buffer, kIoBuffer, 0, this, &Io::read, nullptr, &Io::seek);
      if (!context_) {
        av_free(buffer);
      }
    }
  }
  ~Io() {
    if (context_) {
      av_freep(&context_->buffer);
      avio_context_free(&context_);
    }
  }
  Io(const Io &) = delete;
  Io &operator=(const Io &) = delete;

  AVIOContext *context() const { return context_; }

private:
  static int read(void *opaque, uint8_t *into, int size) {
    auto &io = *static_cast<Io *>(opaque);
    auto length = io.source_->length();
    auto count = std::min<uint64_t>(static_cast<uint64_t>(size), length - std::min(io.at_, length));
    if (count == 0) {
      return AVERROR_EOF;
    }
    if (!io.source_->read(io.at_, into, count)) {
      return AVERROR(EIO);
    }
    io.at_ += count;
    return static_cast<int>(count);
  }

  static int64_t seek(void *opaque, int64_t offset, int whence) {
    auto &io = *static_cast<Io *>(opaque);
    auto length = static_cast<int64_t>(io.source_->length());
    switch (whence & ~AVSEEK_FORCE) {
    case AVSEEK_SIZE:
      return length;
    case SEEK_SET:
      break;
    case SEEK_CUR:
      offset += static_cast<int64_t>(io.at_);
      break;
    case SEEK_END:
      offset += length;
      break;
    default:
      return AVERROR(EINVAL);
    }
    if (offset < 0) {
      return AVERROR(EINVAL);
    }
    io.at_ = static_cast<uint64_t>(offset);
    return offset;
  }

  std::shared_ptr<Source> source_;
  uint64_t at_ = 0;
  AVIOContext *context_ = nullptr;
};

// A demuxer over the file.
class Demuxer {
public:
  ~Demuxer() { avformat_close_input(&format_); }

  bool open(std::shared_ptr<Source> source) {
    io_ = std::make_unique<Io>(std::move(source));
    format_ = avformat_alloc_context();
    if (!io_->context() || !format_) {
      return false;
    }
    format_->pb = io_->context();
    format_->flags |= AVFMT_FLAG_CUSTOM_IO;
    // Freed, and set to null, when it fails.
    if (avformat_open_input(&format_, nullptr, nullptr, nullptr) < 0) {
      return false;
    }
    return avformat_find_stream_info(format_, nullptr) >= 0;
  }

  AVFormatContext *format() const { return format_; }

private:
  std::unique_ptr<Io> io_;
  AVFormatContext *format_ = nullptr;
};

struct Packets {
  AVPacket *packet = av_packet_alloc();
  ~Packets() { av_packet_free(&packet); }
};

// An AAC frame's ADTS header, which the system's convention leaves out: its size, or 0 for none.
size_t adtsHeader(const uint8_t *data, size_t size) {
  if (size < 7 || data[0] != 0xff || (data[1] & 0xf6) != 0xf0) {
    return 0;
  }
  return (data[1] & 0x01) ? 7 : 9;
}

// The audio specific config an ADTS header says: the object type, rate and channels.
std::vector<uint8_t> configOf(const uint8_t *header) {
  auto object = ((header[2] >> 6) & 0x3) + 1;
  auto rate = (header[2] >> 2) & 0xf;
  auto channels = ((header[2] & 0x1) << 2) | ((header[3] >> 6) & 0x3);
  return {static_cast<uint8_t>(object << 3 | rate >> 1),
          static_cast<uint8_t>((rate & 1) << 7 | channels << 3)};
}

// What every cursor of one container shares: the file, how each track is told apart in a demuxer of
// its own, and when the presentation starts.
struct Shared {
  std::shared_ptr<Source> source;
  // Each track's stream: its index and identifier, and whether its frames carry ADTS headers.
  struct Stream {
    int index = 0;
    int id = 0;
    AVCodecID codec = AV_CODEC_ID_NONE;
    bool adts = false;
  };
  std::vector<Stream> streams;
  Time start = 0;
};

class FfCursor : public Cursor {
public:
  FfCursor(std::shared_ptr<const Shared> shared, size_t track)
      : shared_(std::move(shared)), stream_(shared_->streams[track]) {}

  bool open() {
    if (!demuxer_.open(shared_->source)) {
      return false;
    }
    auto *format = demuxer_.format();
    // The stream with the track's index, or else its identifier, as the first demuxer found it.
    index_ = -1;
    for (unsigned at = 0; at < format->nb_streams; ++at) {
      const auto *stream = format->streams[at];
      if (static_cast<int>(at) == stream_.index && stream->codecpar->codec_id == stream_.codec) {
        index_ = stream_.index;
      }
    }
    for (unsigned at = 0; index_ < 0 && at < format->nb_streams; ++at) {
      const auto *stream = format->streams[at];
      if (stream->id == stream_.id && stream->codecpar->codec_id == stream_.codec) {
        index_ = static_cast<int>(at);
      }
    }
    if (index_ < 0) {
      return false;
    }
    for (unsigned at = 0; at < format->nb_streams; ++at) {
      format->streams[at]->discard =
          static_cast<int>(at) == index_ ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
    }
    return true;
  }

  bool next(Packet &packet) override {
    if (peeked_) {
      packet = std::move(*peeked_);
      peeked_.reset();
      return true;
    }
    return read(packet);
  }

  Time seek(Time time) override {
    peeked_.reset();
    auto *format = demuxer_.format();
    const auto *stream = format->streams[index_];
    auto target = time + shared_->start;
    if (av_seek_frame(format, index_, av_rescale_q(target, kMicroseconds, stream->time_base),
                      AVSEEK_FLAG_BACKWARD) < 0 &&
        avformat_seek_file(format, -1, INT64_MIN, target, target, 0) < 0) {
      // From the start, where nothing better is known.
      avio_seek(format->pb, 0, SEEK_SET);
      avformat_flush(format);
    }
    // The first packet decoding can begin with from there.
    Packet packet;
    while (read(packet)) {
      if (packet.key) {
        auto at = packet.pts;
        peeked_ = std::move(packet);
        return at;
      }
    }
    return 0;
  }

private:
  bool read(Packet &packet) {
    auto *format = demuxer_.format();
    for (;;) {
      av_packet_unref(packets_.packet);
      if (av_read_frame(format, packets_.packet) < 0) {
        return false;
      }
      const auto *read = packets_.packet;
      if (read->stream_index != index_) {
        continue;
      }
      const auto *stream = format->streams[index_];
      const auto *data = read->data;
      auto size = static_cast<size_t>(std::max(read->size, 0));
      if (stream_.adts) {
        auto header = adtsHeader(data, size);
        data += header;
        size -= header;
      }
      packet.data.assign(data, data + size);
      auto pts = read->pts != AV_NOPTS_VALUE ? read->pts : read->dts;
      packet.pts =
          pts == AV_NOPTS_VALUE ? 0 : av_rescale_q(pts, stream->time_base, kMicroseconds) - shared_->start;
      packet.duration = read->duration > 0 ? av_rescale_q(read->duration, stream->time_base, kMicroseconds) : 0;
      packet.key = (read->flags & AV_PKT_FLAG_KEY) != 0;
      return true;
    }
  }

  std::shared_ptr<const Shared> shared_;
  Shared::Stream stream_;
  Demuxer demuxer_;
  int index_ = -1;
  Packets packets_;
  std::optional<Packet> peeked_;
};

class FfContainer : public Container {
public:
  bool open(std::shared_ptr<Source> source, std::string_view type) {
    shared_ = std::make_shared<Shared>();
    shared_->source = std::move(source);
    if (!demuxer_.open(shared_->source)) {
      return false;
    }
    auto *format_context = demuxer_.format();
    format = desktop::media::shownNameOf(type);
    if (format.empty()) {
      format = format_context->iformat->long_name ? format_context->iformat->long_name : "";
    }
    shared_->start = format_context->start_time != AV_NOPTS_VALUE ? format_context->start_time : 0;
    duration = format_context->duration > 0 ? format_context->duration : 0;
    for (const auto &[key, into] : {std::pair{"title", &tags.title}, std::pair{"artist", &tags.artist},
                                    std::pair{"album", &tags.album}}) {
      if (const auto *entry = av_dict_get(format_context->metadata, key, nullptr, 0)) {
        *into = entry->value;
      }
    }
    for (unsigned at = 0; at < format_context->nb_streams; ++at) {
      const auto *stream = format_context->streams[at];
      const auto &parameters = *stream->codecpar;
      if (stream->disposition & AV_DISPOSITION_ATTACHED_PIC) {
        const auto &picture = stream->attached_pic;
        if (tags.picture.empty() && picture.data && picture.size > 0) {
          tags.picture.assign(picture.data, picture.data + picture.size);
        }
        continue;
      }
      if (parameters.codec_type != AVMEDIA_TYPE_VIDEO && parameters.codec_type != AVMEDIA_TYPE_AUDIO) {
        continue;
      }
      Track track;
      describe(*stream, track);
      if (!track.duration) {
        track.duration = duration;
      }
      Shared::Stream told{static_cast<int>(at), stream->id, parameters.codec_id, false};
      // AAC in ADTS frames, as transport streams carry it, without the configuration the system's
      // decoders take, which the first frame's header says.
      if (parameters.codec_id == AV_CODEC_ID_AAC && track.config.empty()) {
        told.adts = true;
        track.config = firstAdtsConfig(static_cast<int>(at));
      }
      tracks.push_back(std::move(track));
      shared_->streams.push_back(told);
    }
    if (!duration) {
      for (const auto &track : tracks) {
        duration = std::max(duration, track.duration);
      }
    }
    return !tracks.empty();
  }

  std::unique_ptr<Cursor> cursor(size_t track) override {
    if (track >= shared_->streams.size()) {
      return nullptr;
    }
    auto cursor = std::make_unique<FfCursor>(shared_, track);
    return cursor->open() ? std::move(cursor) : nullptr;
  }

private:
  // The configuration the first ADTS header of stream `index` says, read with a demuxer of its own.
  std::vector<uint8_t> firstAdtsConfig(int index) {
    Demuxer looking;
    if (!looking.open(shared_->source)) {
      return {};
    }
    Packets packets;
    for (int read = 0; read < kMostLookedFor && av_read_frame(looking.format(), packets.packet) >= 0; ++read) {
      const auto *packet = packets.packet;
      if (packet->stream_index == index &&
          adtsHeader(packet->data, static_cast<size_t>(std::max(packet->size, 0)))) {
        return configOf(packet->data);
      }
      av_packet_unref(packets.packet);
    }
    return {};
  }

  std::shared_ptr<Shared> shared_;
  Demuxer demuxer_;
};
} // namespace

std::unique_ptr<Container> openContainer(std::shared_ptr<Source> source, std::string_view type) {
  auto container = std::make_unique<FfContainer>();
  return container->open(std::move(source), type) ? std::move(container) : nullptr;
}
} // namespace ffmpeg_media
