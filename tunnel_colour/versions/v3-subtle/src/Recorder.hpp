#pragma once

#include "MayaFlux/MayaFlux.hpp"

#include "MayaFlux/IO/CodecContext/AudioEncodeContext.hpp"
#include "MayaFlux/IO/CodecContext/FFmpegDemuxContext.hpp"
#include "MayaFlux/IO/CodecContext/FFmpegMuxContext.hpp"
#include "MayaFlux/IO/IOManager.hpp"
#include "MayaFlux/Kakshya/Source/SoundFileContainer.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace tunnel {

/// Interleaved samples of a sound file, with its rate and channel count.
struct Sound {
    std::vector<double> samples;
    uint32_t rate {};
    uint32_t channels {};
    [[nodiscard]] uint64_t frames() const { return channels > 0 ? samples.size() / channels : 0; }
};

inline Sound read_sound(const std::string& path)
{
    using namespace MayaFlux;
    Sound sound;
    const auto container = get_io_manager()->load_audio(path);
    if (!container)
        return sound;
    sound.rate = container->get_sample_rate();
    sound.channels = std::max(container->get_num_channels(), 1U);

    const auto& data = container->get_data();
    std::vector<const std::vector<double>*> lanes;
    for (const auto& variant : data)
        if (const auto* lane = std::get_if<std::vector<double>>(&variant))
            lanes.push_back(lane);

    if (lanes.size() == sound.channels && sound.channels > 1) {
        const size_t frames = lanes.front()->size();
        sound.samples.resize(frames * sound.channels);
        for (size_t f = 0; f < frames; ++f)
            for (size_t c = 0; c < sound.channels; ++c)
                sound.samples[f * sound.channels + c] = c < lanes.size() && f < lanes[c]->size() ? (*lanes[c])[f] : 0.0;
    } else {
        const auto interleaved = container->get_data_as_double();
        sound.samples.assign(interleaved.begin(), interleaved.end());
    }
    return sound;
}

/// Raise the sound so its loudest sample sits at -3 dB, by at most 26 dB. The
/// recording of the program's output is quiet; this is one flat gain, no compression.
inline double normalise(Sound& sound)
{
    double peak {};
    for (const double s : sound.samples)
        peak = std::max(peak, std::abs(s));
    if (peak <= 0.0)
        return 1.0;
    const double gain = std::min(std::pow(10.0, -3.0 / 20.0) / peak, std::pow(10.0, 26.0 / 20.0));
    for (double& s : sound.samples)
        s *= gain;
    return gain;
}

/// Put a MayaFlux window capture and its sound capture into one file.
///
/// The window capture stamps frames at the nominal rate it was started with, so a
/// slower program gives a picture shorter than the sound. The video packets are
/// copied as they are, with their timestamps stretched so the picture lasts as long
/// as the sound, and the sound is encoded next to them. Everything goes through
/// MayaFlux's own FFmpeg contexts (demux, mux, audio encoder).
inline bool combine(const std::string& video_path, const std::string& sound_path, const std::string& out_path)
{
    using namespace MayaFlux;

    Sound sound = read_sound(sound_path);
    if (sound.frames() == 0) {
        MF_PRINT("combine: no sound in {}", sound_path);
        return false;
    }
    const double gain = normalise(sound);
    const double sound_seconds = static_cast<double>(sound.frames()) / sound.rate;

    IO::FFmpegDemuxContext demux;
    if (!demux.open(video_path)) {
        MF_PRINT("combine: cannot open {}: {}", video_path, demux.last_error());
        return false;
    }
    const int video_index = demux.find_best_stream(AVMEDIA_TYPE_VIDEO);
    AVStream* in = video_index >= 0 ? demux.get_stream(video_index) : nullptr;
    const double video_seconds = demux.duration_seconds();
    if (!in || video_seconds <= 0.0) {
        MF_PRINT("combine: no video stream in {}", video_path);
        return false;
    }
    const double stretch = sound_seconds / video_seconds;

    IO::FFmpegMuxContext mux;
    if (!mux.open(out_path)) {
        MF_PRINT("combine: cannot write {}: {}", out_path, mux.last_error());
        return false;
    }
    AVStream* out = mux.add_stream();
    if (!out || avcodec_parameters_copy(out->codecpar, in->codecpar) < 0) {
        MF_PRINT("combine: cannot add the video stream");
        return false;
    }
    out->codecpar->codec_tag = 0;
    out->time_base = in->time_base;

    IO::AudioEncodeContext audio;
    if (!audio.open(mux, sound.rate, sound.channels, AV_CODEC_ID_NONE)) {
        MF_PRINT("combine: audio encoder: {}", audio.last_error());
        return false;
    }
    if (!mux.write_header()) {
        MF_PRINT("combine: header: {}", mux.last_error());
        return false;
    }

    uint64_t sent {};
    const auto send_sound_until = [&](double seconds) {
        const uint64_t target = std::min(sound.frames(), static_cast<uint64_t>(std::max(seconds, 0.0) * sound.rate));
        while (sent < target) {
            const auto count = static_cast<uint32_t>(std::min<uint64_t>(1024, target - sent));
            audio.encode_frames(std::span<const double>(sound.samples.data() + sent * sound.channels,
                                    static_cast<size_t>(count) * sound.channels),
                count, mux);
            sent += count;
        }
    };
    const auto stretched = [stretch](int64_t ts) {
        return ts == AV_NOPTS_VALUE ? ts : static_cast<int64_t>(std::llround(static_cast<double>(ts) * stretch));
    };

    AVPacket* packet = av_packet_alloc();
    uint64_t frames {};
    while (av_read_frame(demux.format_context, packet) >= 0) {
        if (packet->stream_index != video_index) {
            av_packet_unref(packet);
            continue;
        }
        packet->pts = stretched(packet->pts);
        packet->dts = stretched(packet->dts);
        packet->duration = stretched(packet->duration);
        av_packet_rescale_ts(packet, in->time_base, out->time_base);
        packet->stream_index = out->index;
        packet->pos = -1;
        if (packet->dts != AV_NOPTS_VALUE)
            send_sound_until(static_cast<double>(packet->dts) * av_q2d(out->time_base));
        mux.write_packet(packet);
        ++frames;
    }
    send_sound_until(sound_seconds);
    audio.drain(mux);
    av_packet_free(&packet);
    mux.close();

    MF_PRINT("combined {} ({} frames stretched x{:.2f} to {:.1f} s, sound raised {:.1f} dB)",
        out_path, frames, stretch, sound_seconds, 20.0 * std::log10(gain));
    return true;
}

} // namespace tunnel
