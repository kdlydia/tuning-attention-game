// NOLINTBEGIN
#pragma once

#include "MayaFlux/MayaFlux.hpp"

#include "MayaFlux/Buffers/Container/VideoContainerBuffer.hpp"
#include "MayaFlux/Buffers/Textures/TextureArrayBuffer.hpp"
#include "MayaFlux/IO/IOManager.hpp"
#include "MayaFlux/IO/Keys.hpp"
#include "MayaFlux/Kakshya/Processors/FrameAccessProcessor.hpp"
#include "MayaFlux/Kakshya/Source/DynamicSoundStream.hpp"
#include "MayaFlux/Kakshya/Source/SoundFileContainer.hpp"
#include "MayaFlux/Kakshya/Source/TextureCollection.hpp"
#include "MayaFlux/Kakshya/Source/VideoFileContainer.hpp"
#include "MayaFlux/Kinesis/Tendency/TimeMap.hpp"
#include "MayaFlux/Kriya/Chimera.hpp"
#include "MayaFlux/Kriya/TapSet.hpp"
#include "MayaFlux/Registry/BackendRegistry.hpp"
#include "MayaFlux/Registry/Service/BufferService.hpp"

#include "Pen.hpp"
#include "Recorder.hpp"

#include <filesystem>
#include <future>
#include <random>

void settings()
{
    MayaFlux::Config::get_global_input_config().tablet.enabled = true;
}

namespace tunnel {

constexpr uint32_t WIDTH = 640;
constexpr uint32_t HEIGHT = 360;
constexpr double RING_SECONDS = 6.0;
constexpr double NEAR = 0.1;
constexpr uint32_t MAP_W = 16;
constexpr uint32_t MAP_H = 9;

/// Layer order. The shader uses the same numbers.
enum Layer : uint32_t {
    A_NOW,
    A_PRESS,
    A_WANDER,
    A_TILT,
    A_REWIND,
    A_DEEP,
    B_NOW,
    B_HOVER,
    B_TILT,
    B_STUTTER,
    A_HELD,
    B_HELD,
    LAYERS
};

/// Taps of walk A's sound, then walk B's.
enum TapA : size_t { TAP_A_NOW, TAP_A_REWIND, TAP_A_TILT };
enum TapB : size_t { TAP_B_NOW, TAP_B_TILT };

/// Push block of tunnel_chimera.frag. mode bits 0-7 pick the mode, bit 8 says
/// the weights address is valid, bit 9 the trail address, bit 10 draws the pen,
/// bit 11 the attention map address.
struct Push {
    uint64_t weights {};
    uint64_t trail {};
    uint32_t layer_count { LAYERS };
    uint32_t trail_count {};
    uint32_t trail_head {};
    uint32_t mode {};
    glm::vec4 pen {};
    glm::vec4 tilt {};
    glm::vec4 motion {};
    glm::vec4 clock {};
    glm::vec4 symbol {};
    glm::vec4 extra {};
    uint64_t map {};
    uint32_t map_w { MAP_W };
    uint32_t map_h { MAP_H };
    glm::vec4 colour {};
};
static_assert(sizeof(Push) == 160);
static_assert(offsetof(Push, map) == 128);
static_assert(offsetof(Push, colour) == 144);
static_assert(offsetof(Push, pen) == 32);
static_assert(offsetof(Push, symbol) == 96);
static_assert(offsetof(Push, extra) == 112);

constexpr double RECORD_SECONDS = 60.0;

constexpr uint32_t MODES = 4;
constexpr std::array<const char*, MODES> MODE_NAMES { "time brush", "tilt smear", "slit", "mosaic" };

/// A host-visible buffer the shader reads by device address.
inline std::shared_ptr<MayaFlux::Buffers::VKBuffer> make_storage(size_t bytes)
{
    using namespace MayaFlux;
    const auto service = Registry::BackendRegistry::instance().get_service<Registry::Service::BufferService>();
    if (!service)
        return nullptr;
    auto buffer = std::make_shared<Buffers::VKBuffer>(
        bytes, Buffers::VKBuffer::Usage::STORAGE_BDA, Kakshya::DataModality::UNKNOWN);
    service->initialize_buffer(buffer);
    return buffer;
}

/// The sound a video carried, copied into a stream a TapSet can read.
inline std::shared_ptr<MayaFlux::Kakshya::DynamicSoundStream> to_stream(
    const std::shared_ptr<MayaFlux::Kakshya::SoundFileContainer>& sound)
{
    using namespace MayaFlux;
    if (!sound)
        return nullptr;

    const uint32_t channels = std::max(sound->get_num_channels(), 1U);
    const auto& data = sound->get_data();

    std::vector<std::vector<double>> split;
    std::vector<std::span<const double>> spans;
    if (data.size() == channels) {
        for (const auto& variant : data)
            if (const auto* samples = std::get_if<std::vector<double>>(&variant))
                spans.emplace_back(*samples);
    }
    if (spans.size() != channels) {
        spans.clear();
        const auto interleaved = sound->get_data_as_double();
        split.assign(channels, {});
        for (auto& lane : split)
            lane.reserve(interleaved.size() / channels);
        for (size_t i = 0; i < interleaved.size(); ++i)
            split[i % channels].push_back(interleaved[i]);
        for (const auto& lane : split)
            spans.emplace_back(lane);
    }
    if (spans.empty() || spans.front().empty())
        return nullptr;

    auto stream = std::make_shared<Kakshya::DynamicSoundStream>(sound->get_sample_rate(), channels);
    stream->write_frames(spans, 0);
    return stream;
}

/// One video, its own frame cursor, and the ring its frames are recorded into.
struct Walk {
    std::shared_ptr<MayaFlux::Kakshya::VideoFileContainer> video;
    std::shared_ptr<MayaFlux::Buffers::VideoContainerBuffer> picture;
    std::shared_ptr<MayaFlux::Kakshya::FrameAccessProcessor> cursor;
    std::shared_ptr<MayaFlux::Kakshya::TextureCollection> ring;
    double fps { 30.0 };
    uint64_t frames {};
    uint64_t recorded { std::numeric_limits<uint64_t>::max() };
    double owed {};

    /// Move the cursor (in pen time only as far as the pen moved) and record a
    /// frame into the ring only when the cursor reached a new one.
    void step(bool pen_time, double advance, double dt)
    {
        if (!cursor)
            return;
        cursor->set_auto_advance(!pen_time);
        if (pen_time) {
            owed += advance * fps * dt;
            const auto whole = static_cast<uint64_t>(owed);
            if (whole > 0) {
                owed -= static_cast<double>(whole);
                const uint64_t last = frames > 0 ? frames - 1 : 0;
                const uint64_t next = std::min(cursor->get_current_frame() + whole, last);
                cursor->set_current_frame(next);
                video->update_read_position_for_channel(0, next);
            }
        }
        const uint64_t shown = cursor->get_current_frame();
        if (shown != recorded) {
            if (const auto image = picture->get_texture())
                ring->append(image, MayaFlux::Portal::Graphics::SubmitMode::ASYNC);
            recorded = shown;
        }
    }
};

/// Everything the frame clock keeps between frames.
struct Controls {
    std::shared_ptr<Pen> pen { std::make_shared<Pen>() };
    std::shared_ptr<MayaFlux::Buffers::TextureArrayBuffer> array;
    std::shared_ptr<MayaFlux::Buffers::VKBuffer> trail;
    Walk walk_a;
    Walk walk_b;
    MayaFlux::Kriya::TapSet taps_a;
    MayaFlux::Kriya::TapSet taps_b;

    std::shared_ptr<std::atomic<double>> press_lag { std::make_shared<std::atomic<double>>(NEAR) };
    std::shared_ptr<std::atomic<double>> hover_lag { std::make_shared<std::atomic<double>>(0.5) };
    std::shared_ptr<std::atomic<double>> wander_a { std::make_shared<std::atomic<double>>(0.3) };
    std::shared_ptr<std::atomic<double>> wander_b { std::make_shared<std::atomic<double>>(1.0) };
    std::atomic<bool> toggle_time { false };
    std::atomic<bool> toggle_overlay { false };
    std::atomic<bool> toggle_record { false };
    std::shared_ptr<MayaFlux::Core::Window> window;
    bool overlay { true };
    bool quitting {};
    uint32_t video_capture {};
    uint32_t audio_capture {};
    double record_start { -1.0 };
    std::string record_base;
    float jerk {};

    bool pen_time { true };
    double time {};
    double tilt_a_lag {};
    double tilt_b_lag {};
    double rewind_lag {};
    double last { -1.0 };
    uint64_t touches {};
    uint64_t flicks {};
    uint64_t taps {};
    size_t crossings {};
    double stutter_moment { 1.0 };
    uint32_t buttons {};
    uint32_t mode {};
    bool swapped {};
    float motion {};
    float pressure {};
    float speed {};
    float curvature {};
    float scribble {};
    float held {};
    float tilt_rate {};

    float calm {};
    float agitation {};
    glm::vec2 tilt_smooth {};
    glm::vec2 tilt_prev {};
    float tilt_speed {};
    glm::vec2 vel_smooth {};
    glm::vec2 vel_prev {};
    float accel {};
    double last_debug {};
    float attention {};
    glm::vec2 tone {};
    std::array<float, MAP_W * MAP_H> map {};
    std::array<glm::vec4, MAP_W * MAP_H> ink {};
    float ink_phase {};
    bool ink_ready {};
    std::shared_ptr<MayaFlux::Buffers::VKBuffer> map_buffer;

    std::mt19937 rng { 261114 };
};

/// Combines still running; finish() waits for them before the engine ends.
inline std::vector<std::future<void>>& combines()
{
    static auto& list = *new std::vector<std::future<void>>();
    return list;
}

inline std::mutex& combines_lock()
{
    static auto& lock = *new std::mutex();
    return lock;
}

/// Set by finish() once Await() has returned.
inline std::atomic<bool>& awaited()
{
    static auto& flag = *new std::atomic<bool>(false);
    return flag;
}

/// Record this window's frames and this program's sound, nothing else on screen.
inline void start_recording(Controls& s, double t)
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::path(MayaFlux::Config::project_root()) / "media";
    fs::create_directories(dir);
    const auto stamp = std::format("{:%Y%m%d-%H%M%S}", std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
    s.record_base = (dir / ("pen-" + stamp)).string();
    const auto io = MayaFlux::get_io_manager();
    s.video_capture = io->capture_window(s.window, s.record_base + ".mp4", 60.0);
    s.audio_capture = io->capture_output(s.record_base + ".wav");
    s.record_start = t;
    MF_PRINT("recording {} for {} s (S stops it early)", s.record_base, RECORD_SECONDS);
}

inline void stop_recording(Controls& s)
{
    const auto io = MayaFlux::get_io_manager();
    if (s.video_capture != 0)
        io->stop_video_capture(s.video_capture);
    if (s.audio_capture != 0)
        io->stop_audio_capture(s.audio_capture);
    s.video_capture = 0;
    s.audio_capture = 0;
    s.record_start = -1.0;
    MF_PRINT("saved {}.mp4 and {}.wav, combining", s.record_base, s.record_base);

    const std::string base = s.record_base;
    std::scoped_lock lock(combines_lock());
    combines().push_back(std::async(std::launch::async, [base] {
        MayaFlux::get_io_manager()->wait_for_pending_saves();
        combine(base + ".mp4", base + ".wav", base + "-with-sound.mp4");
    }));
}

inline float ramp(float edge0, float edge1, float x)
{
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0F, 1.0F);
    return t * t * (3.0F - 2.0F * t);
}

/// The slow state the colour shader cannot keep itself.
///
/// Calm is slow, steady, light movement, or resting with the pen in range. It
/// builds attention over about 12 s. Rushing (speed past a slow pace, jerky
/// movement, quick tilting, heavy pressure, scribbling, flicks, taps) raises
/// agitation, which drains attention within a few seconds. Out of range,
/// attention fades over a minute and a half. The tone follows the pen's lean
/// only while calm and only over about 8 s, so quick tilts change nothing. The
/// map remembers where attention rested, spreads it slowly to neighbouring
/// cells, and loses it where the pen rushes. The same cells hold ink: new colour
/// laid down where the pen rests calmly, from a palette walked slowly as calm time
/// adds up (one step per 40 s), turned a little by the held lean. Ink spreads
/// slowly, bleaches under rushing and fades over about three minutes.
inline void update_colour(Controls& s, const PenView& v, float dt)
{
    if (!s.ink_ready) {
        s.ink.fill(glm::vec4(1.0F, 1.0F, 1.0F, 0.0F));
        s.ink_ready = true;
    }
    const float in_range = v.proximity ? 1.0F : 0.0F;
    const float step = std::max(dt, 1e-3F);
    const auto follow = [dt](float seconds) { return 1.0F - std::exp(-dt / seconds); };

    // Judge calm from smoothed signals: tilt comes in whole steps and raw jerk is
    // mostly sensor jitter, so neither may read as agitation by itself.
    s.tilt_smooth += (v.tilt - s.tilt_smooth) * follow(0.25F);
    s.tilt_speed += (glm::length(s.tilt_smooth - s.tilt_prev) / step - s.tilt_speed) * follow(0.15F);
    s.tilt_prev = s.tilt_smooth;
    s.vel_smooth += (v.velocity - s.vel_smooth) * follow(0.15F);
    s.accel += (glm::length(s.vel_smooth - s.vel_prev) / step - s.accel) * follow(0.15F);
    s.vel_prev = s.vel_smooth;

    const float steady = 1.0F - ramp(0.6F, 1.5F, s.speed);
    const float smooth = 1.0F - ramp(3.0F, 15.0F, s.accel);
    const float still_lean = 1.0F - ramp(0.3F, 1.2F, s.tilt_speed);
    const float light = 1.0F - 0.6F * ramp(0.5F, 1.0F, s.pressure);
    s.calm = in_range * steady * smooth * still_lean * light * (1.0F - s.scribble);

    s.agitation += in_range * (1.0F - s.calm) * 1.5F * dt;
    s.agitation -= s.agitation * dt / 3.0F;
    s.agitation = std::clamp(s.agitation, 0.0F, 1.0F);

    s.attention += (s.calm * (1.0F - s.attention) / 12.0F
                       - s.agitation * s.attention / 2.5F
                       - (1.0F - in_range) * s.attention / 90.0F)
        * dt;
    s.attention = std::clamp(s.attention, 0.0F, 1.0F);

    s.tone += (v.tilt - s.tone) * (s.calm * dt / 8.0F);

    constexpr std::array<float, 6> palette { 0.50F, 0.62F, 0.75F, 0.92F, 0.08F, 0.25F };
    s.ink_phase += s.calm * dt / 40.0F;
    const float along = std::fmod(s.ink_phase, float(palette.size()));
    const auto from = static_cast<size_t>(along);
    float turn = palette[(from + 1) % palette.size()] - palette[from];
    turn -= std::round(turn);
    float hue = palette[from] + turn * ramp(0.0F, 1.0F, along - float(from));
    hue += 0.12F * std::clamp(glm::length(s.tone) * 1.5F, 0.0F, 1.0F) * std::atan2(s.tone.y, s.tone.x) / 6.2831853F;
    hue -= std::floor(hue);
    const glm::vec3 k = glm::abs(glm::fract(glm::vec3(hue) + glm::vec3(0.0F, 2.0F / 3.0F, 1.0F / 3.0F)) * 6.0F - 3.0F) - 1.0F;
    const glm::vec3 fresh = glm::mix(glm::vec3(1.0F), glm::clamp(k, 0.0F, 1.0F), 0.75F);

    const glm::vec2 at { v.pos.x * MAP_W, v.pos.y * MAP_H };
    const auto cell = [&](int x, int y) {
        return s.map[static_cast<size_t>(std::clamp(y, 0, int(MAP_H) - 1)) * MAP_W
            + static_cast<size_t>(std::clamp(x, 0, int(MAP_W) - 1))];
    };
    const auto ink_at = [&](int x, int y) {
        return s.ink[static_cast<size_t>(std::clamp(y, 0, int(MAP_H) - 1)) * MAP_W
            + static_cast<size_t>(std::clamp(x, 0, int(MAP_W) - 1))];
    };
    std::array<glm::vec4, MAP_W * MAP_H> next_ink {};
    std::array<float, MAP_W * MAP_H> next {};
    for (int y = 0; y < int(MAP_H); ++y) {
        for (int x = 0; x < int(MAP_W); ++x) {
            float m = cell(x, y);
            const float around = 0.25F * (cell(x - 1, y) + cell(x + 1, y) + cell(x, y - 1) + cell(x, y + 1));
            const glm::vec2 d = (glm::vec2(float(x) + 0.5F, float(y) + 0.5F) - at) / 2.0F;
            const float near = in_range * std::exp(-glm::dot(d, d));
            m += (around - m) * 0.08F * dt;
            m += near * s.calm * (1.0F - m) * dt / 5.0F;
            m -= near * s.agitation * m * dt / 1.5F;
            m -= m * dt / 120.0F;
            next[static_cast<size_t>(y) * MAP_W + static_cast<size_t>(x)] = std::clamp(m, 0.0F, 1.0F);

            glm::vec4 i = ink_at(x, y);
            const glm::vec4 ink_around = 0.25F * (ink_at(x - 1, y) + ink_at(x + 1, y) + ink_at(x, y - 1) + ink_at(x, y + 1));
            const float laying = near * s.calm;
            if (i.a < 0.01F && laying > 0.05F)
                i = glm::vec4(fresh, i.a);
            i = glm::vec4(glm::vec3(i) + (glm::vec3(fresh) - glm::vec3(i)) * std::min(laying * dt / 4.0F, 1.0F), i.a);
            i.a += laying * (1.0F - i.a) * dt / 6.0F;
            i += (ink_around - i) * 0.04F * dt;
            i.a -= near * s.agitation * i.a * dt / 2.0F;
            i.a -= i.a * dt / 180.0F;
            i.a = std::clamp(i.a, 0.0F, 1.0F);
            next_ink[static_cast<size_t>(y) * MAP_W + static_cast<size_t>(x)] = i;
        }
    }
    s.map = next;
    s.ink = next_ink;

    if (std::getenv("TUNNEL_DEBUG") && now_seconds() - s.last_debug > 2.0) {
        s.last_debug = now_seconds();
        MF_PRINT("calm {:.2f} = steady {:.2f} x smooth {:.2f} x lean {:.2f} x light {:.2f} | attention {:.2f} agitation {:.2f} | speed {:.2f} accel {:.1f} tilt/s {:.2f} in range {}",
            s.calm, steady, smooth, still_lean, light, s.attention, s.agitation, s.speed, s.accel, s.tilt_speed, v.proximity);
    }
}

/// Runs on the frame clock after the layers are fed.
inline void frame(MayaFlux::Kriya::Chimera& c, Controls& s)
{
    using MayaFlux::Kinesis::TimeMaps::triangle;

    const double t = now_seconds();
    const double dt = s.last < 0.0 ? 1.0 / 60.0 : std::clamp(t - s.last, 0.0, 0.1);
    s.last = t;
    const PenView v = s.pen->view();

    if (s.toggle_time.exchange(false)) {
        s.pen_time = !s.pen_time;
        MF_PRINT("time: {}", s.pen_time ? "moves with the pen" : "runs on its own");
    }

    if (!s.quitting && s.window && s.window->should_close()) {
        s.quitting = true;
        if (s.record_start >= 0.0)
            stop_recording(s);
        MF_PRINT("window closed, shutting down");
        MayaFlux::Unblock();
        return;
    }

    if (s.toggle_overlay.exchange(false))
        s.overlay = !s.overlay;
    if (s.toggle_record.exchange(false)) {
        if (s.record_start < 0.0)
            start_recording(s, t);
        else
            stop_recording(s);
    }
    if (s.record_start >= 0.0 && t - s.record_start >= RECORD_SECONDS)
        stop_recording(s);

    const auto ease = [dt](float current, float target, float rate) {
        return current + (target - current) * static_cast<float>(1.0 - std::exp(-rate * dt));
    };
    s.jerk = ease(s.jerk, v.jerk / (v.jerk + 300.0F), 10.0F);
    const float fresh_motion = t - v.last_frame < 0.06 ? v.motion : 0.0F;
    s.motion = ease(s.motion, fresh_motion, fresh_motion > s.motion ? 20.0F : 6.0F);
    s.pressure = ease(s.pressure, v.pressure, 12.0F);
    s.speed = ease(s.speed, v.speed, 8.0F);
    s.curvature = ease(s.curvature, std::min(v.curvature, 200.0F), 6.0F);
    s.scribble = ease(s.scribble, v.scribble ? 1.0F : 0.0F, 5.0F);
    s.tilt_rate = ease(s.tilt_rate, v.tilt_rate, 8.0F);

    const double advance = s.pen_time ? static_cast<double>(s.motion) : 1.0;
    s.time += advance * dt;
    s.pen->clock->store(s.time);

    s.walk_a.step(s.pen_time, advance, dt);
    s.walk_b.step(s.pen_time, advance, dt);

    s.press_lag->store(NEAR + s.pressure * (RING_SECONDS - 0.8));
    s.hover_lag->store(NEAR + (1.0 - v.hover) * 3.0);
    s.wander_a->store(triangle(0.3, 2.5, 0.35, 0.3).fn(s.time));
    s.wander_b->store(triangle(0.5, 2.0, 0.6, 1.0).fn(s.time));

    const double tilt_speed_a = std::clamp(1.0 + v.tilt.x * 3.0, -2.0, 3.0);
    const double tilt_speed_b = std::clamp(1.0 + v.tilt.y * 3.0, -2.0, 3.0);
    c.speed(A_TILT, tilt_speed_a * advance);
    c.speed(B_TILT, tilt_speed_b * advance);
    c.speed(A_REWIND, -advance);

    const auto keep_in_ring = [&](uint32_t layer, double& lag, double speed, double far_reset, double near_reset) {
        lag += (advance - speed) * dt;
        if (lag > RING_SECONDS - 0.4) {
            c.cut(layer, far_reset);
            lag = far_reset;
        } else if (lag < 0.08 && advance > 0.01) {
            c.cut(layer, near_reset);
            lag = near_reset;
        }
    };
    keep_in_ring(A_TILT, s.tilt_a_lag, tilt_speed_a * advance, 0.3, 2.0);
    keep_in_ring(B_TILT, s.tilt_b_lag, tilt_speed_b * advance, 0.3, 2.0);
    keep_in_ring(A_REWIND, s.rewind_lag, -advance, 0.15, 0.15);

    if (v.touches != s.touches) {
        s.touches = v.touches;
        c.cut(A_HELD, NEAR);
        c.cut(B_HELD, NEAR);
    }
    s.held = v.contact ? 1.0F : ease(s.held, 0.0F, 0.8F);
    c.level(A_HELD, s.held);
    c.level(B_HELD, s.held);

    if (v.flicks != s.flicks) {
        s.flicks = v.flicks;
        s.agitation = std::min(s.agitation + 0.3F, 1.0F);
        std::uniform_real_distribution<double> moment(0.2, 3.0);
        c.cut(A_WANDER, moment(s.rng));
        c.cut(B_STUTTER, moment(s.rng));
    }
    if (v.taps != s.taps) {
        s.taps = v.taps;
        s.agitation = std::min(s.agitation + 0.3F, 1.0F);
        std::uniform_real_distribution<double> deep(3.5, RING_SECONDS - 0.3);
        c.cut(A_DEEP, deep(s.rng));
    }
    if (v.crossings != s.crossings) {
        s.crossings = v.crossings;
        if (v.scribble) {
            if (s.scribble < 0.3F) {
                std::uniform_real_distribution<double> moment(0.3, 2.5);
                s.stutter_moment = moment(s.rng);
            }
            c.cut(A_WANDER, s.stutter_moment);
            c.cut(B_STUTTER, s.stutter_moment);
        }
    }

    const uint32_t pressed = v.buttons & ~s.buttons;
    s.buttons = v.buttons;
    if ((pressed & 1U) != 0U) {
        s.mode = (s.mode + 1) % MODES;
        MF_PRINT("mode: {}", MODE_NAMES.at(s.mode));
    }
    if ((pressed & 2U) != 0U && s.walk_b.ring) {
        s.swapped = !s.swapped;
        const Walk& first = s.swapped ? s.walk_b : s.walk_a;
        const Walk& second = s.swapped ? s.walk_a : s.walk_b;
        for (const uint32_t layer : { A_NOW, A_PRESS, A_WANDER, A_TILT, A_REWIND, A_DEEP, A_HELD })
            c.set(layer, first.ring, first.fps);
        for (const uint32_t layer : { B_NOW, B_HOVER, B_TILT, B_STUTTER, B_HELD })
            c.set(layer, second.ring, second.fps);
        MF_PRINT("walks {}", s.swapped ? "swapped" : "back");
    }

    update_colour(s, v, static_cast<float>(dt));

    // The walk recordings are quiet (about -38 dB on average, peaks near -4 dB), so the
    // sound is doubled (+6 dB). Much more would clip on the peaks without a limiter.
    constexpr double SOUND_GAIN = 2.0;
    const double gate = SOUND_GAIN * (s.pen_time ? std::clamp((s.motion - 0.02) / 0.3, 0.0, 1.0) : 1.0);
    const double main_a = s.swapped ? 0.3 : 0.5;
    const double main_b = s.swapped ? 0.5 : 0.3;
    if (s.taps_a.tap_count() == 3) {
        s.taps_a.speed(TAP_A_NOW, advance);
        s.taps_a.speed(TAP_A_REWIND, -advance);
        s.taps_a.speed(TAP_A_TILT, tilt_speed_a * advance);
        s.taps_a.level(TAP_A_NOW, main_a * gate);
        s.taps_a.level(TAP_A_REWIND, 0.4 * s.pressure * gate);
        s.taps_a.level(TAP_A_TILT, 0.35 * std::min(std::abs(v.tilt.x) * 2.0, 1.0) * gate);
    }
    if (s.taps_b.tap_count() == 2) {
        s.taps_b.speed(TAP_B_NOW, advance);
        s.taps_b.speed(TAP_B_TILT, tilt_speed_b * advance);
        s.taps_b.level(TAP_B_NOW, main_b * gate);
        s.taps_b.level(TAP_B_TILT, 0.3 * std::min(std::abs(v.tilt.y) * 2.0, 1.0) * gate);
    }

    if (!s.trail)
        s.trail = make_storage(TRAIL * sizeof(glm::vec4));
    if (!s.map_buffer)
        s.map_buffer = make_storage(MAP_W * MAP_H * (sizeof(float) + sizeof(glm::vec4)));

    Push p {};
    uint32_t ready {};
    if (const auto weights = s.array->get_weights_buffer()) {
        p.weights = weights->get_device_address();
        if (p.weights != 0)
            ready |= 1U << 8U;
    }
    if (s.trail && s.trail->get_mapped_ptr() && s.trail->get_device_address() != 0) {
        std::memcpy(s.trail->get_mapped_ptr(), v.trail.data(), sizeof(v.trail));
        p.trail = s.trail->get_device_address();
        ready |= 1U << 9U;
    }
    p.trail_count = v.trail_count;
    p.trail_head = v.trail_head;
    p.mode = s.mode | ready | (s.overlay ? 1U << 10U : 0U);
    p.pen = { v.pos.x, v.pos.y, s.pressure, v.hover };
    p.tilt = { v.tilt.x, v.tilt.y, v.rotation, v.slider };
    p.motion = { v.velocity.x, v.velocity.y, s.speed, s.curvature };
    p.clock = { static_cast<float>(s.time), v.contact ? 1.0F : 0.0F, s.swapped ? 1.0F : 0.0F, s.held };
    p.symbol = { static_cast<float>(v.cell.x), static_cast<float>(v.cell.y), s.scribble, s.motion };
    if (s.map_buffer && s.map_buffer->get_mapped_ptr() && s.map_buffer->get_device_address() != 0) {
        auto* bytes = static_cast<uint8_t*>(s.map_buffer->get_mapped_ptr());
        std::memcpy(bytes, s.map.data(), sizeof(s.map));
        std::memcpy(bytes + sizeof(s.map), s.ink.data(), sizeof(s.ink));
        p.map = s.map_buffer->get_device_address();
        p.mode |= 1U << 11U;
    }
    p.colour = { s.attention, s.tone.x, s.tone.y, s.agitation };
    p.extra = {
        static_cast<float>(v.buttons),
        v.proximity ? 1.0F : 0.0F,
        s.jerk,
        s.record_start >= 0.0 ? static_cast<float>((t - s.record_start) / RECORD_SECONDS) : -1.0F,
    };
    s.array->set_push_constants(p);
}

/// Hook a loaded video, take its frame cursor, and give it a ring.
inline Walk make_walk(const std::shared_ptr<MayaFlux::Kakshya::VideoFileContainer>& video)
{
    using namespace MayaFlux;
    Walk walk;
    if (!video)
        return walk;
    walk.video = video;
    walk.picture = get_io_manager()->hook_video_container_to_buffer(video);
    walk.cursor = std::dynamic_pointer_cast<Kakshya::FrameAccessProcessor>(video->get_default_processor());
    walk.fps = video->get_frame_rate() > 0.0 ? video->get_frame_rate() : 30.0;
    walk.frames = video->get_num_frames();
    walk.ring = std::make_shared<Kakshya::TextureCollection>(Kakshya::TextureCollectionSpec {
        .width = WIDTH, .height = HEIGHT, .ring_layers = static_cast<uint32_t>(RING_SECONDS * walk.fps) });
    return walk;
}

} // namespace tunnel

void compose()
{
    using namespace MayaFlux;
    using namespace tunnel;

    // Leaked on purpose: destroying these after MayaFlux::End() reaches into a stopped engine.
    if (const char* base = std::getenv("TUNNEL_COMBINE")) {
        // Unblock() before Await() starts is lost on Linux, so keep asking until finish() says Await() returned.
        std::scoped_lock lock(combines_lock());
        combines().push_back(std::async(std::launch::async, [b = std::string(base)] {
            combine(b + ".mp4", b + ".wav", b + "-with-sound.mp4");
            while (!awaited().load()) {
                Unblock();
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }));
        return;
    }

    static auto& state = *new std::shared_ptr<Controls>(std::make_shared<Controls>());
    if (const char* time = std::getenv("TUNNEL_TIME"); time && std::string_view(time) == "free")
        state->pen_time = false;

    const IO::VideoLoadConfig load {
        .video_options = IO::VideoReadOptions::EXTRACT_AUDIO,
        .target_width = WIDTH,
        .target_height = HEIGHT,
    };
    const auto io = get_io_manager();
    const auto pick = [&](const char* variable) {
        if (const char* path = std::getenv(variable))
            return io->load_video(path, load);
        return choose_video(load);
    };
    auto [video_a, sound_a] = pick("TUNNEL_WALK_A");
    if (!video_a) {
        MF_PRINT("No video chosen.");
        return;
    }
    auto [video_b, sound_b] = pick("TUNNEL_WALK_B");

    state->walk_a = make_walk(video_a);
    state->walk_b = make_walk(video_b);
    const Walk& a = state->walk_a;
    const Walk& b = state->walk_b.ring ? state->walk_b : state->walk_a;

    auto window = create_window({ .title = "Tunnel Colour", .width = 1280, .height = 720 });
    state->window = window;

    auto builder = create_chimera(
        Kakshya::VideoStreamSpec { .width = WIDTH, .height = HEIGHT, .ring_frames = LAYERS },
        Portal::Graphics::RenderConfig { .target_window = window, .fragment_shader = "tunnel_colour.frag" },
        Portal::Graphics::FitMode::STRETCH);

    const auto follow = [](std::shared_ptr<std::atomic<double>> lag) {
        return Kinesis::TimeMap { .fn = [lag](const double&) { return lag->load(); } };
    };

    builder
        .layer().from(a.ring, a.fps).lag(NEAR).every_n_frames(2)
        .layer().from(a.ring, a.fps).lag(follow(state->press_lag)).every_n_frames(2)
        .layer().from(a.ring, a.fps).lag(follow(state->wander_a)).every_n_frames(2)
        .layer().from(a.ring, a.fps).speed(0.0).every_n_frames(2)
        .layer().from(a.ring, a.fps).speed(0.0).every_n_frames(2)
        .layer().from(a.ring, a.fps).lag(5.0).every_n_frames(4)
        .layer().from(b.ring, b.fps).lag(NEAR).enters_after(1.5).every_n_frames(2)
        .layer().from(b.ring, b.fps).lag(follow(state->hover_lag)).every_n_frames(2)
        .layer().from(b.ring, b.fps).speed(0.0).every_n_frames(2)
        .layer().from(b.ring, b.fps).lag(follow(state->wander_b)).every_n_frames(3)
        .layer().from(a.ring, a.fps).speed(0.0).level(0.0).every_n_frames(2)
        .layer().from(b.ring, b.fps).speed(0.0).level(0.0).every_n_frames(2)
        .every(1.0 / 60.0, [](Kriya::Chimera& c) { frame(c, *state); });

    state->array = builder.get_buffer();
    state->array->set_push_constants(Push {});

    static auto& chimera = *new Kriya::Chimera(builder.start());
    if (chimera.layer_count() == 0) {
        MF_PRINT("Chimera did not start.");
        return;
    }

    if (auto stream = to_stream(sound_a)) {
        state->taps_a = create_tap_set_from_stream(stream)
                            .tap().on_channels({ 0, 1 }).level(0.0)
                            .tap().on_channels({ 0, 1 }).speed(-1.0).level(0.0)
                            .tap().on_channels({ 0, 1 }).level(0.0)
                            .start();
    }
    if (auto stream = to_stream(sound_b)) {
        state->taps_b = create_tap_set_from_stream(stream)
                            .tap().on_channels({ 0, 1 }).level(0.0)
                            .tap().on_channels({ 0, 1 }).level(0.0)
                            .start();
    }
    MF_PRINT("sound: walk A {} taps, walk B {} taps", state->taps_a.tap_count(), state->taps_b.tap_count());

    on_key_pressed(window, IO::Keys::Space, [] { state->toggle_time.store(true); }, "tunnel_time");
    on_key_pressed(window, IO::Keys::O, [] { state->toggle_overlay.store(true); }, "tunnel_overlay");
    on_key_pressed(window, IO::Keys::S, [] { state->toggle_record.store(true); }, "tunnel_record");
    on_key_pressed(window, IO::Keys::R, [] { state->toggle_record.store(true); }, "tunnel_record_r");
    window->show();
    MF_PRINT("time: {} (Space switches)", state->pen_time ? "moves with the pen" : "runs on its own");

    const auto config = Nodes::Input::TabletConfig::pressure();
    static auto& tablet = *new std::shared_ptr<Nodes::Input::TabletNode>(std::getenv("TUNNEL_TABLET")
            ? vega.read_tablet(config, Core::InputBinding::tablet(0))
            : vega.read_tablet(config));
    if (!tablet) {
        MF_PRINT("No tablet chosen.");
        return;
    }
    tablet->on_frame([pen = state->pen](Nodes::Input::TabletContext& ctx) { pen->on_frame(ctx); });
    MF_PRINT("Tablet ready. Barrel button 1 changes mode, button 2 swaps the walks, S records 60 s.");
    if (std::getenv("TUNNEL_TEST_RECORD"))
        state->toggle_record.store(true);
}
/// Called by main after Await() and before End(): lets combines finish.
void finish()
{
    tunnel::awaited().store(true);
    std::scoped_lock lock(tunnel::combines_lock());
    for (auto& job : tunnel::combines())
        if (job.valid())
            job.wait();
}
// NOLINTEND
