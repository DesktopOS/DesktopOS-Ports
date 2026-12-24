// FFmpeg's codecs as DesktopOS names them, and tracks' configurations as <media/streams.h> keeps
// them, which differ from FFmpeg's extradata for a few codecs.
#include "ffmpeg.h"
#include <algorithm>
#include <cstring>
#include <vector>

namespace ffmpeg_media {
namespace {

// A FourCC as <media/streams.h> writes one, its first character in the highest byte.
constexpr uint32_t fourcc(const char (&name)[5]) {
  return static_cast<uint32_t>(static_cast<uint8_t>(name[0])) << 24 |
         static_cast<uint32_t>(static_cast<uint8_t>(name[1])) << 16 |
         static_cast<uint32_t>(static_cast<uint8_t>(name[2])) << 8 |
         static_cast<uint32_t>(static_cast<uint8_t>(name[3]));
}

struct Named {
  AVCodecID id;
  Codec codec;
};

constexpr Named kNamed[] = {
    {AV_CODEC_ID_H264, Codec::kH264},
    {AV_CODEC_ID_HEVC, Codec::kHevc},
    {AV_CODEC_ID_VP8, Codec::kVp8},
    {AV_CODEC_ID_VP9, Codec::kVp9},
    {AV_CODEC_ID_AV1, Codec::kAv1},
    {AV_CODEC_ID_AAC, Codec::kAac},
    {AV_CODEC_ID_OPUS, Codec::kOpus},
    {AV_CODEC_ID_VORBIS, Codec::kVorbis},
    {AV_CODEC_ID_MP3, Codec::kMp3},
    {AV_CODEC_ID_FLAC, Codec::kFlac},
    {AV_CODEC_ID_MPEG1VIDEO, Codec::kMpeg1Video},
    {AV_CODEC_ID_MPEG2VIDEO, Codec::kMpeg2Video},
    {AV_CODEC_ID_MPEG4, Codec::kMpeg4Part2},
    {AV_CODEC_ID_MSMPEG4V1, Codec::kMsMpeg4v1},
    {AV_CODEC_ID_MSMPEG4V2, Codec::kMsMpeg4v2},
    {AV_CODEC_ID_MSMPEG4V3, Codec::kMsMpeg4v3},
    {AV_CODEC_ID_H263, Codec::kH263},
    {AV_CODEC_ID_FLV1, Codec::kSorensonSpark},
    {AV_CODEC_ID_VP6, Codec::kVp6},
    {AV_CODEC_ID_VP6F, Codec::kVp6},
    {AV_CODEC_ID_VP6A, Codec::kVp6},
    {AV_CODEC_ID_WMV1, Codec::kWmv1},
    {AV_CODEC_ID_WMV2, Codec::kWmv2},
    {AV_CODEC_ID_WMV3, Codec::kWmv3},
    {AV_CODEC_ID_VC1, Codec::kVc1},
    {AV_CODEC_ID_THEORA, Codec::kTheora},
    {AV_CODEC_ID_MJPEG, Codec::kMjpeg},
    {AV_CODEC_ID_PRORES, Codec::kProRes},
    {AV_CODEC_ID_DNXHD, Codec::kDnxhd},
    {AV_CODEC_ID_DVVIDEO, Codec::kDv},
    {AV_CODEC_ID_RAWVIDEO, Codec::kRawVideo},
    {AV_CODEC_ID_AC3, Codec::kAc3},
    {AV_CODEC_ID_EAC3, Codec::kEac3},
    {AV_CODEC_ID_DTS, Codec::kDts},
    {AV_CODEC_ID_TRUEHD, Codec::kTrueHd},
    {AV_CODEC_ID_MP2, Codec::kMp2},
    {AV_CODEC_ID_ALAC, Codec::kAlac},
    {AV_CODEC_ID_ADPCM_MS, Codec::kAdpcmMs},
    {AV_CODEC_ID_ADPCM_IMA_WAV, Codec::kAdpcmIma},
    {AV_CODEC_ID_ADPCM_IMA_QT, Codec::kAdpcmIma},
    {AV_CODEC_ID_WMAV1, Codec::kWma1},
    {AV_CODEC_ID_WMAV2, Codec::kWma2},
    {AV_CODEC_ID_WMAPRO, Codec::kWmaPro},
    {AV_CODEC_ID_WMALOSSLESS, Codec::kWmaLossless},
    {AV_CODEC_ID_AMR_NB, Codec::kAmrNb},
    {AV_CODEC_ID_AMR_WB, Codec::kAmrWb},
    {AV_CODEC_ID_APE, Codec::kApe},
    {AV_CODEC_ID_WAVPACK, Codec::kWavPack},
};

// PCM's layouts, which the system names by one codec and the track's bits and flags.
struct Pcm {
  AVCodecID id;
  uint16_t bits;
  bool bigEndian, floating;
};

constexpr Pcm kPcm[] = {
    {AV_CODEC_ID_PCM_U8, 8, false, false},     {AV_CODEC_ID_PCM_S16LE, 16, false, false},
    {AV_CODEC_ID_PCM_S16BE, 16, true, false},  {AV_CODEC_ID_PCM_S24LE, 24, false, false},
    {AV_CODEC_ID_PCM_S24BE, 24, true, false},  {AV_CODEC_ID_PCM_S32LE, 32, false, false},
    {AV_CODEC_ID_PCM_S32BE, 32, true, false},  {AV_CODEC_ID_PCM_F32LE, 32, false, true},
    {AV_CODEC_ID_PCM_F32BE, 32, true, true},   {AV_CODEC_ID_PCM_F64LE, 64, false, true},
    {AV_CODEC_ID_PCM_F64BE, 64, true, true},
};

// QuickTime's name for 8-bit signed PCM, which <media/streams.h> tells from unsigned by it.
constexpr uint32_t kSigned8 = fourcc("twos");

std::vector<uint8_t> bytesOf(const AVCodecParameters &parameters) {
  if (!parameters.extradata || parameters.extradata_size <= 0) {
    return {};
  }
  return {parameters.extradata, parameters.extradata + parameters.extradata_size};
}

// Xiph's lacing of a sequence of headers, as Matroska keeps Theora's, from FFmpeg's, which puts each
// after its length in two bytes; FFmpeg's own when it is not that.
std::vector<uint8_t> xiphLaced(std::vector<uint8_t> headers) {
  std::vector<std::vector<uint8_t>> parts;
  size_t at = 0;
  while (at + 2 <= headers.size() && parts.size() < 3) {
    size_t size = static_cast<size_t>(headers[at]) << 8 | headers[at + 1];
    if (size == 0 || size > headers.size() - at - 2) {
      return headers;
    }
    parts.emplace_back(headers.begin() + static_cast<ptrdiff_t>(at + 2),
                       headers.begin() + static_cast<ptrdiff_t>(at + 2 + size));
    at += 2 + size;
  }
  if (parts.size() != 3 || at != headers.size()) {
    return headers;
  }
  std::vector<uint8_t> laced{2};
  for (size_t part = 0; part < 2; ++part) {
    auto size = parts[part].size();
    for (; size >= 255; size -= 255) {
      laced.push_back(255);
    }
    laced.push_back(static_cast<uint8_t>(size));
  }
  for (const auto &part : parts) {
    laced.insert(laced.end(), part.begin(), part.end());
  }
  return laced;
}
} // namespace

Codec codecOf(const AVCodecParameters &parameters) {
  for (const auto &each : kNamed) {
    if (each.id == parameters.codec_id) {
      return each.codec;
    }
  }
  if (parameters.codec_id == AV_CODEC_ID_PCM_S8) {
    return Codec::kPcm;
  }
  for (const auto &each : kPcm) {
    if (each.id == parameters.codec_id) {
      return Codec::kPcm;
    }
  }
  return Codec::kUnknown;
}

// FFmpeg numbers these as ISO/IEC 23091-2 does, as <media/streams.h> has them, with more of its own
// past it. BT.470 System B/G's matrix is taken as BT.601's, which it is, and any the system has none
// for as unsaid.
Color colorOf(AVColorPrimaries primaries, AVColorTransferCharacteristic transfer,
              AVColorSpace matrix, bool fullRange, const AVContentLightMetadata *light,
              const AVMasteringDisplayMetadata *mastering) {
  auto numbered = [](int value) {
    return value > 0 && value < 256 ? static_cast<uint8_t>(value) : Color::kUnsaid;
  };
  Color color{numbered(primaries), numbered(transfer)};
  switch (matrix) {
  case AVCOL_SPC_BT709:
  case AVCOL_SPC_SMPTE170M:
  case AVCOL_SPC_BT2020_NCL:
    color.matrix = static_cast<uint8_t>(matrix);
    break;
  case AVCOL_SPC_BT470BG:
    color.matrix = 6;
    break;
  default:
    break;
  }
  color.fullRange = fullRange;
  color.peak = Color::peakOf(
      light ? light->MaxCLL : 0,
      mastering && mastering->has_luminance ? av_q2d(mastering->max_luminance) : 0);
  return color;
}

void describe(const AVStream &stream, Track &track) {
  const auto &parameters = *stream.codecpar;
  track.video = parameters.codec_type == AVMEDIA_TYPE_VIDEO;
  track.codec = codecOf(parameters);
  // FFmpeg keeps a FourCC's first character in its lowest byte, and a format tag as it is.
  track.tag = parameters.codec_tag > 0xffff ? __builtin_bswap32(parameters.codec_tag)
                                            : parameters.codec_tag;
  track.config = bytesOf(parameters);
  if (track.video) {
    track.width = static_cast<uint32_t>(std::max(parameters.width, 0));
    track.height = static_cast<uint32_t>(std::max(parameters.height, 0));
    auto said = [&parameters](AVPacketSideDataType type) -> const void * {
      const auto *found = av_packet_side_data_get(parameters.coded_side_data,
                                                  parameters.nb_coded_side_data, type);
      return found ? found->data : nullptr;
    };
    track.color = colorOf(
        parameters.color_primaries, parameters.color_trc, parameters.color_space,
        parameters.color_range == AVCOL_RANGE_JPEG,
        static_cast<const AVContentLightMetadata *>(said(AV_PKT_DATA_CONTENT_LIGHT_LEVEL)),
        static_cast<const AVMasteringDisplayMetadata *>(
            said(AV_PKT_DATA_MASTERING_DISPLAY_METADATA)));
  } else {
    track.rate = static_cast<uint32_t>(std::max(parameters.sample_rate, 0));
    track.channels = static_cast<uint32_t>(std::max(parameters.ch_layout.nb_channels, 0));
    track.blockAlign = static_cast<uint32_t>(std::max(parameters.block_align, 0));
    track.delay = static_cast<uint64_t>(std::max(parameters.initial_padding, 0));
  }
  track.bits = static_cast<uint16_t>(std::clamp(parameters.bits_per_coded_sample, 0, 64));
  track.bitRate = static_cast<uint32_t>(std::clamp<int64_t>(parameters.bit_rate, 0, UINT32_MAX));
  if (stream.duration != AV_NOPTS_VALUE && stream.duration > 0) {
    track.duration = av_rescale_q(stream.duration, stream.time_base, kMicroseconds);
  }

  switch (parameters.codec_id) {
  case AV_CODEC_ID_H264:
  case AV_CODEC_ID_HEVC:
    // A decoder configuration record, or, as transport streams and AVI carry them, none: the
    // parameter sets are in the stream, after start codes as the units are.
    if (!track.config.empty() && track.config[0] != 1) {
      track.config.clear();
    }
    break;
  case AV_CODEC_ID_THEORA:
    track.config = xiphLaced(std::move(track.config));
    break;
  case AV_CODEC_ID_ALAC:
    // The ALACSpecificConfig, without the box FFmpeg keeps it in.
    if (track.config.size() >= 36 && std::memcmp(track.config.data() + 4, "alac", 4) == 0) {
      track.config = {track.config.begin() + 12, track.config.begin() + 36};
    }
    break;
  case AV_CODEC_ID_FLAC:
    // The metadata blocks after the marker a FLAC stream begins with, from the stream information
    // block alone.
    if (track.config.size() == 34) {
      std::vector<uint8_t> blocks{'f', 'L', 'a', 'C', 0x80, 0, 0, 34};
      blocks.insert(blocks.end(), track.config.begin(), track.config.end());
      track.config = std::move(blocks);
    }
    break;
  case AV_CODEC_ID_VP6F:
    track.tag = fourcc("VP6F");
    break;
  case AV_CODEC_ID_VP6A:
    track.tag = fourcc("VP6A");
    break;
  case AV_CODEC_ID_ADPCM_IMA_QT:
    track.tag = fourcc("ima4");
    break;
  case AV_CODEC_ID_PCM_S8:
    track.bits = 8;
    track.tag = kSigned8;
    break;
  default:
    for (const auto &each : kPcm) {
      if (each.id == parameters.codec_id) {
        track.bits = each.bits;
        track.bigEndian = each.bigEndian;
        track.floating = each.floating;
      }
    }
    break;
  }
}

const AVCodec *configure(AVCodecContext &context, const Track &track) {
  auto id = AV_CODEC_ID_NONE;
  for (const auto &each : kNamed) {
    if (each.codec == track.codec) {
      id = each.id;
      break;
    }
  }
  switch (track.codec) {
  case Codec::kVp6:
    id = track.tag == fourcc("VP6F")   ? AV_CODEC_ID_VP6F
         : track.tag == fourcc("VP6A") ? AV_CODEC_ID_VP6A
                                       : AV_CODEC_ID_VP6;
    break;
  case Codec::kAdpcmIma:
    id = track.tag == fourcc("ima4") ? AV_CODEC_ID_ADPCM_IMA_QT : AV_CODEC_ID_ADPCM_IMA_WAV;
    break;
  case Codec::kPcm:
    id = AV_CODEC_ID_NONE;
    if (track.bits == 8) {
      id = track.tag == kSigned8 ? AV_CODEC_ID_PCM_S8 : AV_CODEC_ID_PCM_U8;
    }
    for (const auto &each : kPcm) {
      if (track.bits != 8 && each.bits == track.bits && each.bigEndian == track.bigEndian &&
          each.floating == track.floating) {
        id = each.id;
      }
    }
    break;
  default:
    break;
  }
  const auto *decoder = id == AV_CODEC_ID_NONE ? nullptr : avcodec_find_decoder(id);
  if (!decoder) {
    return nullptr;
  }

  context.codec_type = track.video ? AVMEDIA_TYPE_VIDEO : AVMEDIA_TYPE_AUDIO;
  context.codec_id = id;
  context.codec_tag = track.tag > 0xffff ? __builtin_bswap32(track.tag) : track.tag;
  context.bits_per_coded_sample = track.bits;
  context.bit_rate = track.bitRate;
  context.pkt_timebase = kMicroseconds;
  if (track.video) {
    context.width = static_cast<int>(track.width);
    context.height = static_cast<int>(track.height);
  } else {
    context.sample_rate = static_cast<int>(track.rate);
    context.block_align = static_cast<int>(track.blockAlign);
    av_channel_layout_default(&context.ch_layout, static_cast<int>(std::max(track.channels, 1u)));
  }

  auto config = track.config;
  if (track.codec == Codec::kAlac && config.size() == 24) {
    // FFmpeg's decoder takes it in the box MP4 keeps it in.
    std::vector<uint8_t> box{0, 0, 0, 36, 'a', 'l', 'a', 'c', 0, 0, 0, 0};
    box.insert(box.end(), config.begin(), config.end());
    config = std::move(box);
  }
  if (!config.empty()) {
    context.extradata = static_cast<uint8_t *>(
        av_mallocz(config.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    if (!context.extradata) {
      return nullptr;
    }
    std::memcpy(context.extradata, config.data(), config.size());
    context.extradata_size = static_cast<int>(config.size());
  }
  return decoder;
}
} // namespace ffmpeg_media
