// Reads an MPEG transport stream, decodes its AC-4 audio, and gives Kodi the video
// untouched and the sound as PCM, so an unmodified Kodi can play ATSC 3.0.
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include <kodi/AddonBase.h>
#include <kodi/Filesystem.h>
#include <kodi/addon-instance/Inputstream.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libavutil/time.h>
}

namespace
{
std::string AvError(int code)
{
  char text[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(code, text, sizeof(text));
  return text;
}

struct CodecContextDeleter
{
  void operator()(AVCodecContext* context) const { avcodec_free_context(&context); }
};

// The decoder for one AC-4 track, and what Kodi was last told about its sound.
struct Ac4Track
{
  std::unique_ptr<AVCodecContext, CodecContextDeleter> decoder;
  int channels = 0;
  int sampleRate = 0;
  uint64_t frames = 0;
  uint64_t errors = 0;
};

std::string ChannelText(int channels)
{
  switch (channels)
  {
    case 1:
      return "1.0";
    case 2:
      return "2.0";
    case 6:
      return "5.1";
    case 8:
      return "7.1";
    default:
      return std::to_string(channels) + " ch";
  }
}
} // namespace

class ATTR_DLL_LOCAL Ac4InputStream : public kodi::addon::CInstanceInputStream
{
public:
  explicit Ac4InputStream(const kodi::addon::IInstanceInfo& instance)
    : CInstanceInputStream(instance)
  {
  }
  ~Ac4InputStream() override { Close(); }

  void GetCapabilities(kodi::addon::InputstreamCapabilities& capabilities) override
  {
    uint32_t mask = INPUTSTREAM_SUPPORTS_IDEMUX;
    if (!m_live)
      mask |= INPUTSTREAM_SUPPORTS_ITIME | INPUTSTREAM_SUPPORTS_SEEK | INPUTSTREAM_SUPPORTS_PAUSE;
    capabilities.SetMask(mask);
  }

  bool Open(const kodi::addon::InputstreamProperty& props) override
  {
    Close();
    m_abort = false;
    const std::string url = props.GetURL();
    if (!m_file.OpenFile(url, ADDON_READ_TRUNCATED | ADDON_READ_NO_CACHE))
    {
      kodi::Log(ADDON_LOG_ERROR, "Could not open the stream");
      return false;
    }
    m_live = m_file.GetLength() <= 0;

    constexpr int bufferSize = 64 * 1024;
    m_io = avio_alloc_context(static_cast<unsigned char*>(av_malloc(bufferSize)), bufferSize, 0,
                              this, ReadData, nullptr, m_live ? nullptr : SeekData);
    m_format = avformat_alloc_context();
    if (!m_io || !m_format)
      return false;
    m_format->pb = m_io;
    m_format->flags |= AVFMT_FLAG_CUSTOM_IO;
    m_format->interrupt_callback = {Interrupted, this};
    // Reading stops as soon as every track is known. Some stations' sound starts 2 s after the
    // picture, and one key frame can be 6 s from the next, so allow for both.
    m_format->probesize = 32 * 1000 * 1000;
    m_format->max_analyze_duration = 10 * AV_TIME_BASE;
    // FFmpeg holds back every track while it guesses at an unlabeled one, so let it guess briefly.
    m_format->max_probe_packets = 5;

    const int64_t opened = av_gettime_relative();
    int result = avformat_open_input(&m_format, "", av_find_input_format("mpegts"), nullptr);
    if (result < 0) // this also frees m_format
    {
      kodi::Log(ADDON_LOG_ERROR, "Not a transport stream: %s", AvError(result).c_str());
      return false;
    }
    result = avformat_find_stream_info(m_format, nullptr);
    if (result < 0)
    {
      kodi::Log(ADDON_LOG_ERROR, "No streams found: %s", AvError(result).c_str());
      return false;
    }
    kodi::Log(ADDON_LOG_INFO, "Looked at %lld bytes in %lld ms",
              static_cast<long long>(avio_tell(m_io)), static_cast<long long>((av_gettime_relative() - opened) / 1000));
    m_start = m_format->start_time == AV_NOPTS_VALUE ? 0 : m_format->start_time;

    for (unsigned int i = 0; i < m_format->nb_streams; ++i)
    {
      const AVCodecParameters* par = m_format->streams[i]->codecpar;
      kodi::Log(ADDON_LOG_INFO, "Stream %u: %s, %d channels, %d Hz, %dx%d", i,
                avcodec_get_name(par->codec_id), par->ch_layout.nb_channels, par->sample_rate,
                par->width, par->height);
      if (par->codec_id == AV_CODEC_ID_AC4 && !OpenDecoder(i))
        return false;
    }
    return true;
  }

  void Close() override
  {
    for (const auto& [index, track] : m_ac4)
      kodi::Log(ADDON_LOG_INFO, "AC-4 stream %d: %llu frames decoded, %llu errors", index,
                static_cast<unsigned long long>(track.frames),
                static_cast<unsigned long long>(track.errors));
    m_ac4.clear();
    m_enabled.clear();
    while (!m_queue.empty())
    {
      FreeDemuxPacket(m_queue.front());
      m_queue.pop_front();
    }
    if (m_format)
      avformat_close_input(&m_format);
    if (m_io)
    {
      av_freep(&m_io->buffer);
      avio_context_free(&m_io);
    }
    m_file.Close();
  }

  bool IsRealTimeStream() override { return m_live; }

  bool GetStreamIds(std::vector<unsigned int>& ids) override
  {
    for (unsigned int i = 0; m_format && i < m_format->nb_streams; ++i)
    {
      const AVCodecParameters* par = m_format->streams[i]->codecpar;
      if ((par->codec_type == AVMEDIA_TYPE_VIDEO && par->width > 0) ||
          (par->codec_type == AVMEDIA_TYPE_AUDIO && par->sample_rate > 0))
        ids.push_back(i);
    }
    return !ids.empty();
  }

  bool GetStream(int id, kodi::addon::InputstreamInfo& info) override
  {
    if (!m_format || id < 0 || id >= static_cast<int>(m_format->nb_streams))
      return false;
    AVStream* stream = m_format->streams[id];
    const AVCodecParameters* par = stream->codecpar;

    info.SetPhysicalIndex(id);
    if (const AVDictionaryEntry* language = av_dict_get(stream->metadata, "language", nullptr, 0))
      info.SetLanguage(language->value);

    if (par->codec_type == AVMEDIA_TYPE_VIDEO)
    {
      info.SetStreamType(INPUTSTREAM_TYPE_VIDEO);
      info.SetCodecName(avcodec_get_name(par->codec_id));
      info.SetWidth(par->width);
      info.SetHeight(par->height);
      const AVRational sar = av_guess_sample_aspect_ratio(m_format, stream, nullptr);
      const float pixel = sar.num > 0 && sar.den > 0 ? static_cast<float>(av_q2d(sar)) : 1.0f;
      info.SetAspect(pixel * par->width / par->height);
      const AVRational rate = av_guess_frame_rate(m_format, stream, nullptr);
      if (rate.num > 0 && rate.den > 0)
      {
        info.SetFpsRate(rate.num);
        info.SetFpsScale(rate.den);
      }
      if (par->extradata_size > 0)
        info.SetExtraData(par->extradata, par->extradata_size);
      return true;
    }

    info.SetStreamType(INPUTSTREAM_TYPE_AUDIO);
    const auto track = m_ac4.find(id);
    if (track != m_ac4.end())
    {
      const int channels = track->second.channels;
      info.SetCodecName("pcm_f32le");
      info.SetCodecInternalName("ac-4");
      info.SetName("AC-4 " + ChannelText(channels));
      info.SetChannels(channels);
      info.SetSampleRate(track->second.sampleRate);
      info.SetBitsPerSample(32);
      info.SetBlockAlign(channels * 4);
      info.SetBitRate(track->second.sampleRate * channels * 32);
      return true;
    }
    info.SetCodecName(avcodec_get_name(par->codec_id));
    info.SetChannels(par->ch_layout.nb_channels);
    info.SetSampleRate(par->sample_rate);
    info.SetBitRate(static_cast<unsigned int>(par->bit_rate));
    if (par->extradata_size > 0)
      info.SetExtraData(par->extradata, par->extradata_size);
    return true;
  }

  void EnableStream(int id, bool enable) override
  {
    m_enabled[id] = enable;
    // A track that was off starts from a clean decoder.
    const auto track = m_ac4.find(id);
    if (enable && track != m_ac4.end())
      avcodec_flush_buffers(track->second.decoder.get());
  }

  bool OpenStream(int id) override
  {
    m_enabled[id] = true;
    return true;
  }

  DEMUX_PACKET* DemuxRead() override
  {
    if (!m_queue.empty())
    {
      DEMUX_PACKET* next = m_queue.front();
      m_queue.pop_front();
      return next;
    }
    if (!m_format || m_abort)
      return nullptr;

    AVPacket* packet = av_packet_alloc();
    const int result = av_read_frame(m_format, packet);
    if (result < 0)
    {
      av_packet_free(&packet);
      if (result == AVERROR(EAGAIN))
        return AllocateDemuxPacket(0);
      kodi::Log(ADDON_LOG_INFO, "End of stream: %s", AvError(result).c_str());
      return nullptr;
    }

    DEMUX_PACKET* out = nullptr;
    const int id = packet->stream_index;
    const auto enabled = m_enabled.find(id);
    if (enabled != m_enabled.end() && enabled->second)
    {
      const auto track = m_ac4.find(id);
      if (track != m_ac4.end())
      {
        Decode(id, track->second, packet);
        if (!m_queue.empty())
        {
          out = m_queue.front();
          m_queue.pop_front();
        }
      }
      else
      {
        out = AllocateDemuxPacket(packet->size);
        if (out)
        {
          std::memcpy(out->pData, packet->data, packet->size);
          out->iSize = packet->size;
          Stamp(out, id, packet->pts, packet->dts, packet->duration);
          out->recoveryPoint = (packet->flags & AV_PKT_FLAG_KEY) != 0;
        }
      }
    }
    av_packet_free(&packet);
    return out ? out : AllocateDemuxPacket(0);
  }

  void DemuxAbort() override { m_abort = true; }
  void DemuxReset() override {}

  void DemuxFlush() override
  {
    while (!m_queue.empty())
    {
      FreeDemuxPacket(m_queue.front());
      m_queue.pop_front();
    }
    for (auto& [index, track] : m_ac4)
      avcodec_flush_buffers(track.decoder.get());
  }

  bool DemuxSeekTime(double milliseconds, bool backwards, double& startpts) override
  {
    if (!m_format || m_live)
      return false;
    const int64_t target = static_cast<int64_t>(milliseconds * 1000) + m_start;
    if (av_seek_frame(m_format, -1, target, backwards ? AVSEEK_FLAG_BACKWARD : 0) < 0)
      return false;
    DemuxFlush();
    startpts = milliseconds * 1000;
    return true;
  }

  bool GetTimes(kodi::addon::InputstreamTimes& times) override
  {
    if (!m_format || m_live)
      return false;
    times.SetStartTime(0);
    times.SetPtsStart(0);
    times.SetPtsBegin(0);
    times.SetPtsEnd(m_format->duration > 0 ? static_cast<double>(m_format->duration) : 0);
    return true;
  }

private:
  static int ReadData(void* opaque, uint8_t* buffer, int size)
  {
    auto* self = static_cast<Ac4InputStream*>(opaque);
    if (self->m_abort)
      return AVERROR_EXIT;
    ssize_t got = self->m_file.Read(buffer, size);
    // On a live channel, no data yet is not the end: wait up to 10 s for more.
    for (int wait = 0; got == 0 && self->m_live && wait < 1000; ++wait)
    {
      if (self->m_abort)
        return AVERROR_EXIT;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      got = self->m_file.Read(buffer, size);
    }
    if (got < 0)
      return AVERROR(EIO);
    return got == 0 ? AVERROR_EOF : static_cast<int>(got);
  }

  static int64_t SeekData(void* opaque, int64_t offset, int whence)
  {
    auto* self = static_cast<Ac4InputStream*>(opaque);
    if (whence & AVSEEK_SIZE)
      return self->m_file.GetLength();
    return self->m_file.Seek(offset, whence & ~AVSEEK_FORCE);
  }

  static int Interrupted(void* opaque) { return static_cast<Ac4InputStream*>(opaque)->m_abort; }

  bool OpenDecoder(int index)
  {
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_AC4);
    Ac4Track track;
    track.decoder.reset(codec ? avcodec_alloc_context3(codec) : nullptr);
    if (!track.decoder)
      return false;
    AVCodecContext* context = track.decoder.get();
    avcodec_parameters_to_context(context, m_format->streams[index]->codecpar);
    context->pkt_timebase = m_format->streams[index]->time_base;
    // Height channels have no layout Kodi can be told about here, so they go into 5.1.
    av_opt_set(context, "downmix", "5.1", AV_OPT_SEARCH_CHILDREN);
    const int result = avcodec_open2(context, codec, nullptr);
    if (result < 0)
    {
      kodi::Log(ADDON_LOG_ERROR, "AC-4 decoder: %s", AvError(result).c_str());
      return false;
    }
    const AVCodecParameters* par = m_format->streams[index]->codecpar;
    track.channels = std::min(par->ch_layout.nb_channels, 6);
    track.sampleRate = par->sample_rate;
    m_ac4.emplace(index, std::move(track));
    return true;
  }

  void Stamp(DEMUX_PACKET* out, int id, int64_t pts, int64_t dts, int64_t duration) const
  {
    const AVRational base = m_format->streams[id]->time_base;
    const auto convert = [&](int64_t value) {
      return value == AV_NOPTS_VALUE
                 ? static_cast<double>(STREAM_NOPTS_VALUE)
                 : static_cast<double>(av_rescale_q(value, base, AV_TIME_BASE_Q) - m_start);
    };
    out->iStreamId = id;
    out->pts = convert(pts);
    out->dts = convert(dts);
    out->duration = duration > 0 ? static_cast<double>(av_rescale_q(duration, base, AV_TIME_BASE_Q)) : 0;
  }

  void Decode(int id, Ac4Track& track, const AVPacket* packet)
  {
    AVCodecContext* context = track.decoder.get();
    if (avcodec_send_packet(context, packet) < 0)
    {
      ++track.errors;
      return;
    }
    AVFrame* frame = av_frame_alloc();
    while (avcodec_receive_frame(context, frame) >= 0)
    {
      const int channels = frame->ch_layout.nb_channels;
      if (frame->format != AV_SAMPLE_FMT_FLTP || channels <= 0)
      {
        ++track.errors;
        av_frame_unref(frame);
        continue;
      }
      if (++track.frames == 1 || channels != track.channels || frame->sample_rate != track.sampleRate)
      {
        char layout[64] = {};
        av_channel_layout_describe(&frame->ch_layout, layout, sizeof(layout));
        kodi::Log(ADDON_LOG_INFO, "AC-4 stream %d decodes to %s at %d Hz", id, layout,
                  frame->sample_rate);
      }
      if (channels != track.channels || frame->sample_rate != track.sampleRate)
      {
        track.channels = channels;
        track.sampleRate = frame->sample_rate;
        if (DEMUX_PACKET* change = AllocateDemuxPacket(0))
        {
          change->iStreamId = DEMUX_SPECIALID_STREAMCHANGE;
          m_queue.push_back(change);
        }
      }
      const int bytes = frame->nb_samples * channels * static_cast<int>(sizeof(float));
      if (DEMUX_PACKET* out = AllocateDemuxPacket(bytes))
      {
        auto* samples = reinterpret_cast<float*>(out->pData);
        for (int c = 0; c < channels; ++c)
        {
          const auto* source = reinterpret_cast<const float*>(frame->extended_data[c]);
          for (int s = 0; s < frame->nb_samples; ++s)
            samples[s * channels + c] = source[s];
        }
        out->iSize = bytes;
        const int64_t pts = frame->pts != AV_NOPTS_VALUE ? frame->pts : packet->pts;
        Stamp(out, id, pts, pts, 0);
        out->duration = 1e6 * frame->nb_samples / frame->sample_rate;
        m_queue.push_back(out);
      }
      av_frame_unref(frame);
    }
    av_frame_free(&frame);
  }

  kodi::vfs::CFile m_file;
  AVIOContext* m_io = nullptr;
  AVFormatContext* m_format = nullptr;
  std::map<int, Ac4Track> m_ac4;
  std::map<int, bool> m_enabled;
  std::deque<DEMUX_PACKET*> m_queue;
  std::atomic<bool> m_abort{false};
  bool m_live = false;
  int64_t m_start = 0;
};

class ATTR_DLL_LOCAL Ac4Addon : public kodi::addon::CAddonBase
{
public:
  ADDON_STATUS CreateInstance(const kodi::addon::IInstanceInfo& instance,
                              KODI_ADDON_INSTANCE_HDL& hdl) override
  {
    if (!instance.IsType(ADDON_INSTANCE_INPUTSTREAM))
      return ADDON_STATUS_UNKNOWN;
    hdl = new Ac4InputStream(instance);
    return ADDON_STATUS_OK;
  }
};

ADDONCREATOR(Ac4Addon)
