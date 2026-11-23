// FFmpegMedia: FFmpeg's demuxers and decoders as a DesktopOS media extension, which the Media service
// starts for Previewer. See ../README.md.
#include "ffmpeg.h"

namespace ffmpeg_media {
namespace {

class Extension : public desktop::media::extension::Provider {
public:
  std::unique_ptr<Container> open(std::shared_ptr<Source> source, std::string_view type) override {
    return openContainer(std::move(source), type);
  }

  std::unique_ptr<VideoDecoder> openVideo(const Track &track, unsigned threads) override {
    return ffmpeg_media::openVideo(track, threads);
  }

  std::unique_ptr<AudioDecoder> openAudio(const Track &track) override {
    return ffmpeg_media::openAudio(track);
  }
};
} // namespace
} // namespace ffmpeg_media

int main() {
  // It has no log, and nothing reads what it would write.
  av_log_set_level(AV_LOG_QUIET);
  ffmpeg_media::Extension extension;
  return desktop::media::extension::serve(extension);
}
