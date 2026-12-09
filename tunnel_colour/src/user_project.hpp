// NOLINTBEGIN
#pragma once

// Tunnel Colour: how it is worked out
//
// 60 times a second the pen's latest state comes in from Pen.hpp, and frame() below turns it
// into where each walk is in time, what the picture looks like, and how loud each voice is.
//
// Motion (Pen.hpp). Speed counts against the pen's own noise, the speed it reads while nearly
// still (0.005 to 0.05 tablet widths a second):
//   sensed = log(1 + speed / noise / 2) / log 26
// so a movement just above the noise already counts and doubling it only adds a step. Wobbly
// movement is divided down, steadiness = 1 / (1 + erratic^2). Tilt and pressure count as changes
// from how they have been held over the last 4 to 5 s.
//   motion = 2.2 * steady speed + 0.8 * tilt change + 0.5 * pressure change + 0.4 per cell crossed, at most 3
//
// Pace (frame). The walk never runs faster than it was walked, and rushing holds it back:
//   pace = tanh(motion) * (1 - 0.8 * agitation)
// direction is -1 while the pen goes back along its own path (within 3% of the screen), else +1.
// Going back replays the frames the rings recorded, up to about 4.4 s; going forwards again
// replays that stretch before the video moves on.
//
// Calm, attention, colour (update_colour).
//   calm = slow * smooth * still lean * light touch * not scribbling
//   agitation rises by (1 - calm) * 1.5 a second and falls over 3 s
//   attention += (calm * (1 - attention) / 12 - agitation * attention / 2.5) * dt
// A 16 x 9 map keeps where attention rested, and ink is laid where the pen rests calmly, from a
// palette that moves one step per 40 s of calm. The shader brings colour back pixel by pixel
// from these, midtones and edges first.
//
// Looks (frame). Each builds while its movement keeps on and fades after; they can mix.
//   tilt smear     playing with the lean           up 3 s, down 10 s
//   slit           long straight strokes           up 3 s, down 10 s
//   mosaic         roaming over 4 to 8 of 12 cells up 4 s, down 12 s
//   kaleidoscope   steady circling one way         up 2.5 s, down 8 s
//   other walk     a lean held calmly to one side  over 6 s
//
// Rushing also blurs the picture outward from the pen (the shader), from agitation 0.15 to 0.85.
//
// Habits (update_habits). Where you draw, which way you move or whether you rest, how hard you
// press and how you lean each grow familiar over about a minute and are forgotten over four.
//   novelty = 1 - familiarity of what you are doing now (0 once it is all worn in)
// A worn habit builds attention, ink and looks more slowly and plays the walk voices softer:
//   attention and ink * (0.3 + 0.7 * novelty),  looks * (0.4 + 0.6 * novelty),
//   walk voices * (0.45 + 0.55 * novelty). Rushing is not softened.
//
// Sound. Each walk's recording is levelled once at load (level_out, near -17 LUFS). Five voices
// play it at pace * direction, gliding over 0.2 s, all scaled by
//   level = volume * min(1, (|pace| - 0.02) / 0.3)        quiet when the pen stops
//   walk A now 0.5, walk B now 0.3 (0.2 moves between them with the other walk)
//   walk A backwards 0.4 * sqrt(pressure)
//   walk A and B tilted 0.35 and 0.3 * lean change, at (1 + 2 * lean change) * pace
// Five rush voices play at fixed speeds that clash (walk A 1.06, -0.94, 1.41; walk B 1.89,
// 0.84), each volume * 0.3 as agitation goes from 0.15 to 0.85. Rushing slows the walk and
// quietens it while they rise, so fast movement turns into noise and calm brings the walk back.
// volume is 1.5, or TUNNEL_VOLUME.

#include "MayaFlux/MayaFlux.hpp"

#include "MayaFlux/Buffers/Container/VideoContainerBuffer.hpp"
#include "MayaFlux/Buffers/Root/RootAudioBuffer.hpp"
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
#include "MayaFlux/Portal/Network/MessageUtils.hpp"
#include "MayaFlux/Registry/BackendRegistry.hpp"
#include "MayaFlux/Registry/Service/BufferService.hpp"
#include "MayaFlux/Vruta/NetworkSource.hpp"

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
constexpr int HABIT_W = 8;
constexpr int HABIT_H = 5;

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
enum TapA : size_t { TAP_A_NOW, TAP_A_REWIND, TAP_A_TILT, TAP_A_RUSH };
enum TapB : size_t { TAP_B_NOW, TAP_B_TILT, TAP_B_RUSH };

/// Rush voices, after the others: the walks at speeds that clash with the walk and each
/// other (a semitone up, a semitone down backwards, a tritone; a major seventh, a minor
/// third down), each on one side or both.
struct RushVoice {
    double speed;
    std::vector<uint32_t> channels;
};
inline const std::array<RushVoice, 3> RUSH_A { { { 1.06, { 0 } }, { -0.94, { 1 } }, { 1.41, { 0, 1 } } } };
inline const std::array<RushVoice, 2> RUSH_B { { { 1.89, { 1 } }, { 0.84, { 0 } } } };

/// Push block of tunnel_colour.frag. mode bit 8 says the weights address is valid,
/// bit 9 the trail address, bit 10 draws the pen, bit 11 the attention map address,
/// bit 12 draws the meters.
/// blend weighs the four picture modes (time brush, tilt smear, slit, mosaic); twist
/// is the spiral (presence, spin, bend) and how far the other walk has come forward.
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
    glm::vec4 blend { 1.0F, 0.0F, 0.0F, 0.0F };
    glm::vec4 twist {};
};
static_assert(sizeof(Push) == 192);
static_assert(offsetof(Push, blend) == 160);
static_assert(offsetof(Push, twist) == 176);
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

/// Even out a walk's sound and bring it up. The walks were recorded near -35 LUFS, 20 dB
/// under normal level, with doors peaking near -4 dBFS, so plain gain would clip. A level
/// follower (up in 20 ms, down over 1 s) sets the gain toward 0.35 RMS, at most 24 times,
/// and tanh rounds off what is faster. Both walks end near -17 LUFS.
inline void level_out(std::vector<std::vector<double>>& lanes, double rate)
{
    constexpr double TARGET = 0.35;
    constexpr double MOST = 24.0;
    const double up = 1.0 - std::exp(-1.0 / (0.02 * rate));
    const double down = 1.0 - std::exp(-1.0 / rate);
    size_t frames = lanes.front().size();
    for (const auto& lane : lanes)
        frames = std::min(frames, lane.size());
    double power = (TARGET / MOST) * (TARGET / MOST);
    for (size_t i = 0; i < frames; ++i) {
        double now = 0.0;
        for (const auto& lane : lanes)
            now += lane[i] * lane[i];
        now /= static_cast<double>(lanes.size());
        power += (now - power) * (now > power ? up : down);
        const double gain = std::min(MOST, TARGET / std::sqrt(power + 1e-12));
        for (auto& lane : lanes)
            lane[i] = std::tanh(gain * lane[i]);
    }
}

/// The sound a video carried, levelled and copied into a stream a TapSet can read.
inline std::shared_ptr<MayaFlux::Kakshya::DynamicSoundStream> to_stream(
    const std::shared_ptr<MayaFlux::Kakshya::SoundFileContainer>& sound)
{
    using namespace MayaFlux;
    if (!sound)
        return nullptr;

    const uint32_t channels = std::max(sound->get_num_channels(), 1U);
    const auto& data = sound->get_data();

    std::vector<std::vector<double>> lanes;
    if (data.size() == channels) {
        for (const auto& variant : data)
            if (const auto* samples = std::get_if<std::vector<double>>(&variant))
                lanes.push_back(*samples);
    }
    if (lanes.size() != channels) {
        const auto interleaved = sound->get_data_as_double();
        lanes.assign(channels, {});
        for (auto& lane : lanes)
            lane.reserve(interleaved.size() / channels);
        for (size_t i = 0; i < interleaved.size(); ++i)
            lanes[i % channels].push_back(interleaved[i]);
    }
    if (lanes.empty() || lanes.front().empty())
        return nullptr;

    level_out(lanes, static_cast<double>(sound->get_sample_rate()));
    const std::vector<std::span<const double>> spans(lanes.begin(), lanes.end());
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
    /// The video frame each ring slot holds, by append count, so going back is
    /// measured in the video's own time even where pen time skipped frames.
    std::vector<uint64_t> held;
    uint64_t appended {};

    /// Move the cursor (in pen time only `forward` seconds of video) and record a
    /// frame into the ring only when the cursor reached a new one.
    void step(bool pen_time, double forward)
    {
        if (!cursor)
            return;
        cursor->set_auto_advance(!pen_time);
        if (pen_time) {
            owed += forward * fps;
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
            if (const auto image = picture->get_texture()) {
                ring->append(image, MayaFlux::Portal::Graphics::SubmitMode::ASYNC);
                if (!held.empty())
                    held[appended % held.size()] = shown;
                ++appended;
            }
            recorded = shown;
        }
    }

    /// Video frame held k appends before the newest.
    [[nodiscard]] double held_at(uint64_t k) const
    {
        return static_cast<double>(held[(appended - 1 - k) % held.size()]);
    }

    /// Ring seconds behind the newest recorded frame to where the video was `back` seconds earlier.
    [[nodiscard]] double ring_back(double back) const
    {
        const uint64_t count = std::min<uint64_t>(appended, held.size());
        if (count < 2 || back <= 0.0)
            return 0.0;
        const double target = held_at(0) - back * fps;
        for (uint64_t k = 1; k < count; ++k) {
            if (held_at(k) <= target) {
                const double span = held_at(k - 1) - held_at(k);
                const double part = span > 0.0 ? (held_at(k - 1) - target) / span : 1.0;
                return (static_cast<double>(k - 1) + part) / fps;
            }
        }
        return static_cast<double>(count - 1) / fps;
    }

    /// Video seconds from the newest recorded frame back to the one `ring_seconds` behind it.
    [[nodiscard]] double video_back(double ring_seconds) const
    {
        const uint64_t count = std::min<uint64_t>(appended, held.size());
        if (count < 2)
            return 0.0;
        const uint64_t k = std::min<uint64_t>(static_cast<uint64_t>(ring_seconds * fps), count - 1);
        return (held_at(0) - held_at(k)) / fps;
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
    /// Gain on every tap; TUNNEL_VOLUME sets it for the room.
    double volume { 1.5 };
    /// Pace and loudness as the voices hear them, gliding over 0.2 s.
    double heard_flow {};
    double heard_gate {};

    std::shared_ptr<std::atomic<double>> now_a { std::make_shared<std::atomic<double>>(NEAR) };
    std::shared_ptr<std::atomic<double>> now_b { std::make_shared<std::atomic<double>>(NEAR) };
    std::shared_ptr<std::atomic<double>> deep_a { std::make_shared<std::atomic<double>>(5.0) };
    std::shared_ptr<std::atomic<double>> press_lag { std::make_shared<std::atomic<double>>(NEAR) };
    std::shared_ptr<std::atomic<double>> hover_lag { std::make_shared<std::atomic<double>>(0.5) };
    std::shared_ptr<std::atomic<double>> wander_a { std::make_shared<std::atomic<double>>(0.3) };
    std::shared_ptr<std::atomic<double>> wander_b { std::make_shared<std::atomic<double>>(1.0) };
    std::atomic<bool> toggle_time { false };
    std::atomic<bool> toggle_overlay { false };
    std::atomic<bool> toggle_record { false };
    std::shared_ptr<MayaFlux::Core::Window> window;
    bool overlay { true };
    /// The meters only show with TUNNEL_DEBUG.
    bool meters {};
    bool quitting {};
    uint32_t video_capture {};
    uint32_t audio_capture {};
    double record_start { -1.0 };
    std::string record_base;
    float jerk {};

    bool pen_time { true };
    double time {};
    double back {};
    double shown {};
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

    float smear {};
    float slit {};
    float mosaic {};
    float spiral {};
    float spin {};
    float swap {};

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
    std::array<std::atomic<float>, 3> imu_angle {};
    std::atomic<uint64_t> imu_messages {};

    /// Habits: how familiar each kind of pen state has grown (see update_habits).
    std::array<float, HABIT_W * HABIT_H> habit_where {};
    std::array<float, 9> habit_heading {};
    std::array<float, 6> habit_press {};
    std::array<float, 25> habit_lean {};
    float familiar {};
    /// 1 for something new, 0 for a worn habit.
    float novelty { 1.0F };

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

/// Habits. Each kind of state the pen is in grows familiar while it lasts (over about a
/// minute, up to 0.8) and is forgotten over about four: where on the tablet (8 x 5 cells),
/// which way it moves or whether it rests (8 headings and still), how hard it presses (hover
/// and 5 steps) and how it leans (5 x 5). novelty is 1 minus how familiar the present state
/// is (smoothed over 1.5 s, 0 once all four are worn). It is never reset, so the next player
/// finds the last one's habits already worn.
inline void update_habits(Controls& s, const PenView& v, float dt)
{
    const auto learn = [dt](auto& bins, int now) {
        for (size_t i = 0; i < bins.size(); ++i) {
            bins[i] -= bins[i] * dt / 240.0F;
            if (static_cast<int>(i) == now)
                bins[i] += (1.0F - bins[i]) * dt / 60.0F;
        }
    };
    const auto at = [](const auto& bins, int i) { return i >= 0 ? bins[static_cast<size_t>(i)] : 0.0F; };
    const auto lean_bin = [](float t) { return t < -0.45F ? 0 : t < -0.15F ? 1 : t <= 0.15F ? 2 : t <= 0.45F ? 3 : 4; };

    int where = -1, heading = -1, press = -1, lean = -1;
    if (v.proximity) {
        where = std::clamp(static_cast<int>(v.pos.y * HABIT_H), 0, HABIT_H - 1) * HABIT_W
            + std::clamp(static_cast<int>(v.pos.x * HABIT_W), 0, HABIT_W - 1);
        const float turn = std::atan2(v.velocity.y, v.velocity.x) / 6.2831853F + 0.5F;
        heading = glm::length(v.velocity) > 0.02F ? static_cast<int>(std::floor(turn * 8.0F + 0.5F)) % 8 : 8;
        press = v.contact ? 1 + std::clamp(static_cast<int>(std::sqrt(v.pressure) * 5.0F), 0, 4) : 0;
        lean = lean_bin(v.tilt.y) * 5 + lean_bin(v.tilt.x);
    }
    learn(s.habit_where, where);
    learn(s.habit_heading, heading);
    learn(s.habit_press, press);
    learn(s.habit_lean, lean);

    const float now = 0.35F * at(s.habit_where, where) + 0.25F * at(s.habit_heading, heading)
        + 0.2F * at(s.habit_press, press) + 0.2F * at(s.habit_lean, lean);
    s.familiar += (now - s.familiar) * (1.0F - std::exp(-dt / 1.5F));
    s.novelty = std::clamp(1.0F - s.familiar / 0.8F, 0.0F, 1.0F);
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

    // Calm in a worn habit builds attention and lays ink at under a third of the rate.
    const float unworn = 0.3F + 0.7F * s.novelty;
    s.attention += (unworn * s.calm * (1.0F - s.attention) / 12.0F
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
            m += near * unworn * s.calm * (1.0F - m) * dt / 5.0F;
            m -= near * s.agitation * m * dt / 1.5F;
            m -= m * dt / 120.0F;
            next[static_cast<size_t>(y) * MAP_W + static_cast<size_t>(x)] = std::clamp(m, 0.0F, 1.0F);

            glm::vec4 i = ink_at(x, y);
            const glm::vec4 ink_around = 0.25F * (ink_at(x - 1, y) + ink_at(x + 1, y) + ink_at(x, y - 1) + ink_at(x, y + 1));
            const float laying = near * unworn * s.calm;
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
        MF_PRINT("calm {:.2f} = steady {:.2f} x smooth {:.2f} x lean {:.2f} x light {:.2f} | attention {:.2f} agitation {:.2f} | speed {:.2f} sensed {:.2f} steadiness {:.2f} motion {:.2f} tilt play {:.2f},{:.2f} press play {:.2f} | in range {}",
            s.calm, steady, smooth, still_lean, light, s.attention, s.agitation, s.speed, v.sensed, v.steadiness, s.motion, v.tilt_play.x, v.tilt_play.y, v.press_play, v.proximity);
        MF_PRINT("direction {:+.2f} retracing {} | back {:.2f} s | path {} points", v.direction, v.retracing, s.back, v.path_points);
        MF_PRINT("tendencies: smear {:.2f} slit {:.2f} mosaic {:.2f} spiral {:.2f} other walk {:.2f} | turn {:+.2f} straight {:.2f} roam {:.0f} curvature {:.1f} hover {:.2f} rotation {:+.2f}",
            s.smear, s.slit, s.mosaic, s.spiral, s.swap, v.turn, v.straight, v.roam, v.curvature, v.hover, v.rotation);
        MF_PRINT("habits: novelty {:.2f} familiar {:.2f}", s.novelty, s.familiar);
        MF_PRINT("imu angle {:+.1f} {:+.1f} {:+.1f} ({} messages)", s.imu_angle[0].load(), s.imu_angle[1].load(),
            s.imu_angle[2].load(), s.imu_messages.load());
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

    // Pen time runs forwards with motion and backwards while the pen goes back over its
    // own path. Going back replays what the rings recorded: the cursors wait, every
    // layer lags further behind, and the sound reads backwards. Going forwards again
    // replays that stretch before the cursors move on, so only what was seen can be
    // revisited. `back` is in video seconds; each walk turns it into ring seconds.
    if (!s.pen_time)
        s.back = 0.0;
    const double step_dt = std::max(dt, 1e-4);
    const Walk& walk_b = s.walk_b.ring ? s.walk_b : s.walk_a;
    // Never faster than the walk was walked (tanh eases motion toward 1, not 3), and
    // rushing slows it to a fifth: agitation builds in about a second, fades over three.
    const double pace = std::tanh(static_cast<double>(s.motion)) * (1.0 - 0.8 * static_cast<double>(s.agitation));
    const double wanted = s.pen_time ? pace * v.direction : 1.0;
    const double reach = std::min(s.walk_a.video_back(RING_SECONDS - 1.6), walk_b.video_back(RING_SECONDS - 1.6));
    double flow = wanted;
    double forward = 0.0;
    if (wanted < 0.0) {
        const double go = std::min(-wanted * step_dt, std::max(reach - s.back, 0.0));
        s.back += go;
        flow = -go / step_dt;
    } else {
        const double replay = std::min(s.back, wanted * step_dt);
        s.back -= replay;
        forward = wanted * step_dt - replay;
    }
    s.time += std::abs(flow) * dt;
    s.shown += flow * dt;
    s.pen->clock->store(s.time);

    const uint64_t before_a = s.walk_a.appended;
    const uint64_t before_b = walk_b.appended;
    s.walk_a.step(s.pen_time, forward);
    s.walk_b.step(s.pen_time, forward);
    const double lag_a = s.walk_a.ring_back(s.back);
    const double lag_b = walk_b.ring_back(s.back);
    const double head_a = static_cast<double>(s.walk_a.appended - before_a) / s.walk_a.fps / step_dt;
    const double head_b = static_cast<double>(walk_b.appended - before_b) / walk_b.fps / step_dt;
    const auto within = [](double lag) { return std::min(lag, RING_SECONDS - 0.2); };

    // sqrt(pressure), so a light touch counts in the picture and the backwards voice.
    // Calm still reads the raw pressure.
    const float touch = std::sqrt(s.pressure);
    const float depth = std::clamp(0.55F * touch + (v.contact ? 0.45F * (0.5F + 0.5F * v.press_play) : 0.0F), 0.0F, 1.0F);
    s.now_a->store(NEAR + lag_a);
    s.now_b->store(NEAR + lag_b);
    s.deep_a->store(within(5.0 + lag_a));
    s.press_lag->store(within(NEAR + depth * (RING_SECONDS - 0.8) + lag_a));
    s.hover_lag->store(within(NEAR + (1.0 - v.hover) * 3.0 + lag_b));
    s.wander_a->store(within(triangle(0.3, 2.5, 0.35, 0.3).fn(s.time) + lag_a));
    s.wander_b->store(within(triangle(0.5, 2.0, 0.6, 1.0).fn(s.time) + lag_b));

    const double tilt_speed_a = 1.0 + 2.0 * v.tilt_play.x;
    const double tilt_speed_b = 1.0 + 2.0 * v.tilt_play.y;
    c.speed(A_TILT, tilt_speed_a * flow);
    c.speed(B_TILT, tilt_speed_b * flow);
    c.speed(A_REWIND, -flow);

    // Speed layers wander through the ring; cut them back when they reach its far end or
    // pass `nearest`, counting from where the picture is now (`from`).
    const auto keep_in_ring = [&](uint32_t layer, double& lag, double head, double speed, double nearest,
                                  double far_reset, double near_reset, double from) {
        lag += (head - speed) * dt;
        if (lag > RING_SECONDS - 0.4) {
            lag = std::min(from + far_reset, RING_SECONDS - 0.5);
            c.cut(layer, lag);
        } else if (lag < nearest && std::abs(flow) > 0.01) {
            lag = std::min(from + near_reset, RING_SECONDS - 0.5);
            c.cut(layer, lag);
        }
    };
    keep_in_ring(A_TILT, s.tilt_a_lag, head_a, tilt_speed_a * flow, lag_a + 0.08, 0.3, 2.0, lag_a);
    keep_in_ring(B_TILT, s.tilt_b_lag, head_b, tilt_speed_b * flow, lag_b + 0.08, 0.3, 2.0, lag_b);
    keep_in_ring(A_REWIND, s.rewind_lag, head_a, -flow, 0.08, 0.15, 0.15, lag_a);

    if (v.touches != s.touches) {
        s.touches = v.touches;
        c.cut(A_HELD, NEAR + lag_a);
        c.cut(B_HELD, NEAR + lag_b);
    }
    s.held = v.contact ? 1.0F : ease(s.held, 0.0F, 0.8F);
    c.level(A_HELD, s.held);
    c.level(B_HELD, s.held);

    if (v.flicks != s.flicks) {
        s.flicks = v.flicks;
        s.agitation = std::min(s.agitation + 0.3F, 1.0F);
        std::uniform_real_distribution<double> moment(0.2, 3.0);
        c.cut(A_WANDER, within(lag_a + moment(s.rng)));
        c.cut(B_STUTTER, within(lag_b + moment(s.rng)));
    }
    if (v.taps != s.taps) {
        s.taps = v.taps;
        s.agitation = std::min(s.agitation + 0.3F, 1.0F);
        std::uniform_real_distribution<double> deep(3.5, RING_SECONDS - 0.3);
        c.cut(A_DEEP, within(lag_a + deep(s.rng)));
    }
    if (v.crossings != s.crossings) {
        s.crossings = v.crossings;
        if (v.scribble) {
            if (s.scribble < 0.3F) {
                std::uniform_real_distribution<double> moment(0.3, 2.5);
                s.stutter_moment = moment(s.rng);
            }
            c.cut(A_WANDER, within(lag_a + s.stutter_moment));
            c.cut(B_STUTTER, within(lag_b + s.stutter_moment));
        }
    }

    // The barrel buttons are left unmapped on purpose: a button invites working out
    // its rule instead of exploring.

    update_habits(s, v, static_cast<float>(dt));
    update_colour(s, v, static_cast<float>(dt));

    // What the buttons did in v1 (cycle the picture modes, swap the walks) now comes
    // from tendencies. Each builds while its tendency holds and fades after it stops,
    // so nothing switches on one movement:
    // - tilt smear: playing with the lean, away from how the pen is held;
    // - slit: long straight strokes;
    // - mosaic: roaming across many of the lattice's cells;
    // - spiral (the kaleidoscope folded around the pen): circling steadily one way;
    //   it turns the way the pen circles;
    // - the other walk: a lean held calmly to one side brings walk B forward, the
    //   other side takes it back.
    // Time brush is what is left while none of these holds.
    const auto build = [dt](float& presence, float target, float rise, float fade) {
        const double seconds = target > presence ? rise : fade;
        presence += (target - presence) * static_cast<float>(1.0 - std::exp(-dt / seconds));
    };
    const float in_range = v.proximity ? 1.0F : 0.0F;
    const float moving = in_range * ramp(0.05F, 0.25F, s.motion);
    // A worn habit builds them to under half.
    const float looks = 0.4F + 0.6F * s.novelty;
    build(s.smear, looks * in_range * ramp(0.15F, 0.6F, glm::length(v.tilt_play)), 3.0F, 10.0F);
    build(s.slit, looks * moving * ramp(0.85F, 0.97F, v.straight), 3.0F, 10.0F);
    build(s.mosaic, looks * moving * ramp(4.0F, 8.0F, v.roam), 4.0F, 12.0F);
    build(s.spiral, looks * in_range * ramp(0.8F, 3.0F, std::abs(v.turn)), 2.5F, 8.0F);
    s.spin += v.turn * 0.3F * s.spiral * static_cast<float>(dt);
    if (s.tone.x < -0.12F)
        build(s.swap, 1.0F, 6.0F, 6.0F);
    else if (s.tone.x > 0.12F)
        build(s.swap, 0.0F, 6.0F, 6.0F);

    // The sound follows the picture: backwards while retracing, quiet where it cannot go further.
    // Speeds and levels glide over 0.2 s; set straight from each frame's pace they jumped.
    const double glide = 1.0 - std::exp(-dt / 0.2);
    s.heard_flow += (flow - s.heard_flow) * glide;
    s.heard_gate += ((s.pen_time ? std::clamp((std::abs(flow) - 0.02) / 0.3, 0.0, 1.0) : 1.0) - s.heard_gate) * glide;
    const double heard = s.heard_flow;
    // A worn habit plays the walk voices at 0.45 (about 7 dB down); the rush voices don't habituate.
    const double gate = s.volume * s.heard_gate * (0.45 + 0.55 * static_cast<double>(s.novelty));
    const double main_a = 0.5 - 0.2 * s.swap;
    const double main_b = 0.3 + 0.2 * s.swap;
    // Rushing brings in the rush voices; they fade with agitation once the hand settles.
    const double rush = s.volume * 0.3 * ramp(0.15F, 0.85F, s.agitation);
    if (s.taps_a.tap_count() == TAP_A_RUSH + RUSH_A.size()) {
        s.taps_a.speed(TAP_A_NOW, heard);
        s.taps_a.speed(TAP_A_REWIND, -heard);
        s.taps_a.speed(TAP_A_TILT, tilt_speed_a * heard);
        s.taps_a.level(TAP_A_NOW, main_a * gate);
        s.taps_a.level(TAP_A_REWIND, 0.4 * touch * gate);
        s.taps_a.level(TAP_A_TILT, 0.35 * std::abs(v.tilt_play.x) * gate);
        for (size_t i = 0; i < RUSH_A.size(); ++i)
            s.taps_a.level(TAP_A_RUSH + i, rush);
    }
    if (s.taps_b.tap_count() == TAP_B_RUSH + RUSH_B.size()) {
        s.taps_b.speed(TAP_B_NOW, heard);
        s.taps_b.speed(TAP_B_TILT, tilt_speed_b * heard);
        s.taps_b.level(TAP_B_NOW, main_b * gate);
        s.taps_b.level(TAP_B_TILT, 0.3 * std::abs(v.tilt_play.y) * gate);
        for (size_t i = 0; i < RUSH_B.size(); ++i)
            s.taps_b.level(TAP_B_RUSH + i, rush);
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
    p.mode = s.mode | ready | (s.overlay ? 1U << 10U : 0U) | (s.overlay && s.meters ? 1U << 12U : 0U);
    p.pen = { v.pos.x, v.pos.y, touch, v.hover };
    p.tilt = { v.tilt.x, v.tilt.y, v.tilt_play.x, v.tilt_play.y };
    p.motion = { v.velocity.x, v.velocity.y, s.speed, s.curvature };
    p.clock = { static_cast<float>(s.time), v.contact ? 1.0F : 0.0F, static_cast<float>(s.shown), s.held };
    p.symbol = { static_cast<float>(v.cell.x), static_cast<float>(v.cell.y), s.scribble,
        s.pen_time ? s.motion * v.direction : s.motion };
    if (s.map_buffer && s.map_buffer->get_mapped_ptr() && s.map_buffer->get_device_address() != 0) {
        auto* bytes = static_cast<uint8_t*>(s.map_buffer->get_mapped_ptr());
        std::memcpy(bytes, s.map.data(), sizeof(s.map));
        std::memcpy(bytes + sizeof(s.map), s.ink.data(), sizeof(s.ink));
        p.map = s.map_buffer->get_device_address();
        p.mode |= 1U << 11U;
    }
    p.colour = { s.attention, s.tone.x, s.tone.y, s.agitation };
    const float others = s.smear + s.slit + s.mosaic;
    const float share = others > 1.0F ? 1.0F / others : 1.0F;
    p.blend = { std::max(1.0F - others, 0.0F), s.smear * share, s.slit * share, s.mosaic * share };
    p.twist = { s.spiral, s.spin, std::tanh(v.turn / 3.0F), s.swap };
    p.extra = {
        static_cast<float>(s.back / (RING_SECONDS - 1.6)),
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
    walk.held.assign(walk.ring->get_spec().ring_layers, 0);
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
    // The IMU arrives as OSC from tools/witmotion_bridge, read on our own UDP endpoint
    // (network.udp in mayaflux.json) rather than MayaFlux's OSC input: the InputManager
    // queue takes a single producer, and the tablet's thread already is one. For now the
    // angles are only read for the debug readout.
    static auto& imu_source = *new std::shared_ptr<Vruta::NetworkSource>(std::make_shared<Vruta::NetworkSource>(
        Core::EndpointInfo { .transport = Core::NetworkTransport::UDP, .role = Core::EndpointRole::RECEIVE, .label = "imu", .local_port = 8000 }));
    on_message_received(imu_source, [](const Core::NetworkMessage& message) {
        const auto osc = Portal::Network::as_osc(message);
        if (!osc || osc->address != "/imu/angle")
            return;
        for (size_t i = 0; i < 3; ++i)
            if (const auto value = osc->get_float(i))
                state->imu_angle[i].store(*value);
        state->imu_messages.fetch_add(1);
    }, "imu");
    state->meters = std::getenv("TUNNEL_DEBUG") != nullptr;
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
        .layer().from(a.ring, a.fps).lag(follow(state->now_a)).every_n_frames(2)
        .layer().from(a.ring, a.fps).lag(follow(state->press_lag)).every_n_frames(2)
        .layer().from(a.ring, a.fps).lag(follow(state->wander_a)).every_n_frames(2)
        .layer().from(a.ring, a.fps).speed(0.0).every_n_frames(2)
        .layer().from(a.ring, a.fps).speed(0.0).every_n_frames(2)
        .layer().from(a.ring, a.fps).lag(follow(state->deep_a)).every_n_frames(4)
        .layer().from(b.ring, b.fps).lag(follow(state->now_b)).enters_after(1.5).every_n_frames(2)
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
        auto taps = create_tap_set_from_stream(stream);
        taps.tap().on_channels({ 0, 1 }).level(0.0)
            .tap().on_channels({ 0, 1 }).speed(-1.0).level(0.0)
            .tap().on_channels({ 0, 1 }).level(0.0);
        for (const auto& voice : RUSH_A)
            taps.tap().on_channels(voice.channels).speed(voice.speed).level(0.0);
        state->taps_a = taps.start();
    }
    if (auto stream = to_stream(sound_b)) {
        auto taps = create_tap_set_from_stream(stream);
        taps.tap().on_channels({ 0, 1 }).level(0.0)
            .tap().on_channels({ 0, 1 }).level(0.0);
        for (const auto& voice : RUSH_B)
            taps.tap().on_channels(voice.channels).speed(voice.speed).level(0.0);
        state->taps_b = taps.start();
    }
    // MayaFlux averages each output channel over its sources, which halves both walks.
    // Sum them instead; the output's soft limit still catches peaks.
    for (const uint32_t channel : { 0U, 1U })
        get_root_audio_buffer(channel).set_mix_normalization(false);
    if (const char* volume = std::getenv("TUNNEL_VOLUME"))
        state->volume = std::max(std::atof(volume), 0.0);
    MF_PRINT("sound: walk A {} taps, walk B {} taps, volume {} (TUNNEL_VOLUME)", state->taps_a.tap_count(),
        state->taps_b.tap_count(), state->volume);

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
    MF_PRINT("Tablet ready. S records 60 s.");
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
