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
#include "MayaFlux/Kinesis/Discrete/Resample.hpp"
#include "MayaFlux/Kinesis/Tendency/TimeMap.hpp"
#include "MayaFlux/Kriya/Chimera.hpp"
#include "MayaFlux/Kriya/TapSet.hpp"
#include "MayaFlux/Portal/Network/MessageUtils.hpp"
#include "MayaFlux/Registry/BackendRegistry.hpp"
#include "MayaFlux/Registry/Service/BufferService.hpp"
#include "MayaFlux/Vruta/NetworkSource.hpp"
#include "MayaFlux/Yantra/Analyzers/PitchAnalyzer.hpp"

#include "Pen.hpp"
#include "Recorder.hpp"

#include <filesystem>
#include <fstream>
#include <future>
#include <sstream>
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

/// Push block of tunnel_colour.frag. mode bit 8 says the weights address is valid,
/// bit 9 the trail address, bit 10 draws the pen, bit 11 the attention map address.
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

/// One LatentFT Timescale EQ analysis (the web page's Analyze, saved): 27 renders of one clip,
/// each keeping a set of the rate axis's 8 bands, named after them (eq_A1-2-3 keeps bands 1 to
/// 3, 1 the slowest). All come from one seed and length, so they line up; they play as one
/// stream, a tap per render, so every head starts together.
struct EqSet {
    MayaFlux::Kriya::TapSet taps;
    /// Render for each set of bands, bit b - 1 for band b; -1 where the analysis has none.
    std::array<int, 256> by_bands { [] {
        std::array<int, 256> none {};
        none.fill(-1);
        return none;
    }() };
};

/// The pitch network's rate and frame step (SwiftF0: one frame per 256 samples at 16 kHz).
constexpr uint32_t PITCH_RATE = MayaFlux::Yantra::SwiftF0Model::sample_rate;
constexpr uint32_t PITCH_HOP = MayaFlux::Yantra::SwiftF0Model::hop;

/// A walk's sound as one channel at the pitch network's rate, with silence added so
/// every real frame completes, and the level of each frame in dBFS.
struct HumSignal {
    std::vector<double> samples;
    std::vector<float> level_db;
    size_t frames {};
};

inline HumSignal hum_signal(const std::shared_ptr<MayaFlux::Kakshya::SoundFileContainer>& sound)
{
    using namespace MayaFlux;
    HumSignal out;
    if (!sound)
        return out;
    const uint32_t channels = std::max(sound->get_num_channels(), 1U);
    std::vector<double> mono;
    const auto& data = sound->get_data();
    if (data.size() == channels && std::ranges::all_of(data, [](const auto& v) { return std::holds_alternative<std::vector<double>>(v); })) {
        for (const auto& variant : data) {
            const auto& lane = std::get<std::vector<double>>(variant);
            mono.resize(std::max(mono.size(), lane.size()), 0.0);
            for (size_t i = 0; i < lane.size(); ++i)
                mono[i] += lane[i] / channels;
        }
    } else {
        const auto interleaved = sound->get_data_as_double();
        mono.assign(interleaved.size() / channels, 0.0);
        for (size_t i = 0; i < mono.size() * channels; ++i)
            mono[i / channels] += interleaved[i] / channels;
    }
    if (mono.empty())
        return out;

    out.samples = Kinesis::Discrete::resample(mono, static_cast<uint32_t>(sound->get_sample_rate()), PITCH_RATE);
    out.frames = out.samples.size() / PITCH_HOP;
    out.level_db.resize(out.frames);
    for (size_t f = 0; f < out.frames; ++f) {
        double sum = 0.0;
        for (size_t n = 0; n < PITCH_HOP; ++n)
            sum += out.samples[f * PITCH_HOP + n] * out.samples[f * PITCH_HOP + n];
        out.level_db[f] = static_cast<float>(10.0 * std::log10(sum / PITCH_HOP + 1e-12));
    }
    out.samples.resize(out.samples.size() + Yantra::SwiftF0Model::lookahead_samples + PITCH_HOP, 0.0);
    return out;
}

/// Where a walk's recording hums, measured once: the pitch of each 16 ms of it and how
/// sure the network is that something pitched is sounding there, held back where the
/// recording is too quiet for the network (below about -35 dBFS).
struct HumMap {
    std::vector<float> pitch;
    std::vector<float> sure;
    double source_rate { 48000.0 };

    [[nodiscard]] bool ready() const { return !pitch.empty(); }

    /// Pitch and sureness at a frame of the walk's sound stream.
    [[nodiscard]] std::pair<float, float> at(uint64_t source_frame) const
    {
        if (pitch.empty())
            return { 0.0F, 0.0F };
        const auto index = static_cast<size_t>(static_cast<double>(source_frame) * PITCH_RATE / source_rate / PITCH_HOP);
        const size_t i = std::min(index, pitch.size() - 1);
        return { pitch[i], sure[i] };
    }
};

/// The hum of both walks, measured on the frame clock a chunk at a time, and how in
/// tune the tape heads sound with each other.
struct Hum {
    std::unique_ptr<MayaFlux::Yantra::StandardPitchAnalyzer> analyzer;
    std::array<std::future<HumSignal>, 2> prepared;
    std::array<HumSignal, 2> signal;
    std::array<HumMap, 2> maps;
    size_t walk {};
    size_t sent {};
    bool waiting {};
    int refusals {};
    double started { -1.0 };
    size_t chunks {};
    double chunk_started {};
    double waited {};

    /// In tune now, smoothed: tape heads sounding unisons, octaves, fifths or fourths
    /// of the tunnel's hum with each other, weighed by how loud and how pitched they are.
    float tuned {};
    /// tuned, less what has become familiar: the same pitch heard in tune again counts
    /// for less, and recovers over about a minute and a half of not hearing it.
    float effective {};
    std::array<float, 12> familiar {};
    int pitch_class { -1 };
    /// Hue of the pitch class heard in tune, on the colour circle, 0 to 1.
    float hue {};
    /// How much each tape head takes part in what is in tune: A now, rewind, tilt, B now, tilt.
    std::array<float, 5> lift {};
    float heard {};
    float recorded {};
    float sure {};
};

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
    /// LatentFT Timescale EQ sets, one per walk: walk A's goes with the Walkthrough, walk B's with the tour.
    std::array<EqSet, 2> eq;
    float lft_kept { 1.0F };
    float lft_lean {};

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

    Hum hum;

    std::mt19937 rng { 261114 };
};

/// Load an EQ analysis folder (its renders/ holds eq_A*.flac) into one stream and a tap per render.
inline bool load_eq_set(EqSet& set, const std::filesystem::path& dir)
{
    using namespace MayaFlux;
    std::vector<std::pair<uint32_t, std::filesystem::path>> files;
    for (const auto& entry : std::filesystem::directory_iterator(dir / "renders")) {
        const std::string name = entry.path().stem().string();
        if (!name.starts_with("eq_A"))
            continue;
        uint32_t bands = 0;
        std::istringstream list(name.substr(4));
        for (std::string band; std::getline(list, band, '-');)
            if (band.size() == 1 && band[0] >= '1' && band[0] <= '8')
                bands |= 1U << (band[0] - '1');
        if (bands != 0)
            files.emplace_back(bands, entry.path());
    }
    std::ranges::sort(files);
    std::vector<std::vector<double>> lanes;
    uint32_t rate = 0;
    for (const auto& [bands, path] : files) {
        const auto sound = get_io_manager()->load_audio(path.string());
        if (!sound) {
            MF_PRINT("latentft: could not read {}", path.string());
            return false;
        }
        const uint32_t channels = std::max(sound->get_num_channels(), 1U);
        const auto interleaved = sound->get_data_as_double();
        std::vector<double> lane(interleaved.size() / channels);
        for (size_t f = 0; f < lane.size(); ++f)
            for (uint32_t c = 0; c < channels; ++c)
                lane[f] += interleaved[f * channels + c] / channels;
        lanes.push_back(std::move(lane));
        rate = sound->get_sample_rate();
        set.by_bands[bands] = static_cast<int>(lanes.size() - 1);
    }
    if (lanes.empty())
        return false;
    size_t frames = lanes.front().size();
    for (const auto& lane : lanes)
        frames = std::min(frames, lane.size());
    std::vector<std::span<const double>> spans;
    for (const auto& lane : lanes)
        spans.emplace_back(lane.data(), frames);
    auto stream = std::make_shared<Kakshya::DynamicSoundStream>(rate, static_cast<uint32_t>(lanes.size()));
    stream->write_frames(spans, 0);
    auto builder = create_tap_set_from_stream(stream);
    for (uint32_t r = 0; r < lanes.size(); ++r)
        builder.tap().from_channel(r).on_channels({ 0, 1 }).level(0.0);
    set.taps = builder.start();
    return set.taps.tap_count() == lanes.size();
}

/// An EQ analysis folder: the environment variable, or found by name under latentft/ash (R261114)
/// or assets/LatentFT (the game repo) above this source file.
inline std::filesystem::path eq_set_dir(const char* variable, std::string_view folder)
{
    if (const char* dir = std::getenv(variable))
        return dir;
    for (auto at = std::filesystem::path(__FILE__).parent_path(); at.has_relative_path(); at = at.parent_path())
        if (std::filesystem::exists(at / "latentft/ash" / folder / "renders"))
            return at / "latentft/ash" / folder;
        else if (std::filesystem::exists(at / "assets/LatentFT" / folder / "renders"))
            return at / "assets/LatentFT" / folder;
    return {};
}

/// The renders to sound for kept bands (1 to 8) leaning toward the fast end (0 slow, 1 fast),
/// with equal-power gains. Between whole counts of bands, the two neighbouring counts crossfade.
/// With several bands, the slowest ones (low-pass) crossfade with the fastest (high-pass); with
/// one band, the lean sweeps it across the axis, band by band.
template <typename Add>
void eq_mix(float kept, float fast, Add&& add)
{
    kept = std::clamp(kept, 1.0F, 8.0F);
    fast = std::clamp(fast, 0.0F, 1.0F);
    const int lower = std::min(static_cast<int>(kept), 7);
    const double across = (kept - static_cast<float>(lower)) * std::numbers::pi / 2.0;
    for (int i = 0; i < 2; ++i) {
        const int n = lower + i;
        const double g = i == 0 ? std::cos(across) : std::sin(across);
        if (n == 8) {
            add(0xFFU, g);
        } else if (n == 1) {
            const float band = fast * 7.0F;
            const int b0 = std::min(static_cast<int>(band), 6);
            const double along = (band - static_cast<float>(b0)) * std::numbers::pi / 2.0;
            add(1U << b0, g * std::cos(along));
            add(1U << (b0 + 1), g * std::sin(along));
        } else {
            const double side = fast * std::numbers::pi / 2.0;
            add((1U << n) - 1U, g * std::cos(side));
            add(0xFFU & ~((1U << (8 - n)) - 1U), g * std::sin(side));
        }
    }
}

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

/// Measure the walks' hum, one chunk of up to 512 pitch frames (8 s of sound) per call,
/// without waiting: collect what the last chunk gave, then send the next.
inline void analyse_hum(Hum& h)
{
    using namespace MayaFlux;
    if (!h.analyzer || h.walk >= h.prepared.size())
        return;
    auto& signal = h.signal[h.walk];
    auto& map = h.maps[h.walk];

    if (signal.samples.empty()) {
        auto& job = h.prepared[h.walk];
        if (!job.valid()) {
            ++h.walk;
            return;
        }
        if (job.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;
        signal = job.get();
        if (signal.frames == 0) {
            ++h.walk;
            return;
        }
        map.pitch.assign(signal.frames, 0.0F);
        map.sure.assign(signal.frames, 0.0F);
        h.analyzer->reset();
        h.sent = 0;
        if (h.started < 0.0)
            h.started = now_seconds();
    }

    if (h.waiting) {
        if (!h.analyzer->ready())
            return;
        h.waiting = false;
        h.waited += now_seconds() - h.chunk_started;
        if (const auto got = h.analyzer->collect()) {
            for (size_t i = 0; i < got->positions.size(); ++i) {
                const size_t index = got->positions[i] / PITCH_HOP;
                if (index >= signal.frames)
                    continue;
                map.pitch[index] = got->frequencies[i];
                map.sure[index] = got->confidence[i] * ramp(-50.0F, -35.0F, signal.level_db[index]);
            }
        }
    }

    if (h.sent >= signal.samples.size()) {
        const auto pitched = std::ranges::count_if(map.sure, [](float v) { return v > 0.5F; });
        std::vector<float> heard;
        for (size_t i = 0; i < map.pitch.size(); ++i)
            if (map.sure[i] > 0.5F)
                heard.push_back(map.pitch[i]);
        if (!heard.empty())
            std::ranges::nth_element(heard, heard.begin() + static_cast<std::ptrdiff_t>(heard.size() / 2));
        MF_PRINT("hum of walk {}: {} frames, {:.0f}% pitched, middle pitch {:.1f} Hz ({:.1f} s so far, {} chunks, {:.2f} s each on the device)",
            h.walk == 0 ? 'A' : 'B', map.pitch.size(), 100.0 * static_cast<double>(pitched) / static_cast<double>(map.pitch.size()),
            heard.empty() ? 0.0F : heard[heard.size() / 2], now_seconds() - h.started, h.chunks,
            h.chunks > 0 ? h.waited / static_cast<double>(h.chunks) : 0.0);
        h.chunks = 0;
        h.waited = 0.0;
        signal = {};
        ++h.walk;
        return;
    }

    // Each chunk goes with a stream that holds it, which is where the analyzer reads its
    // structure (one channel at 16 kHz) instead of guessing it from bare samples.
    constexpr size_t chunk = 512 * PITCH_HOP;
    const size_t count = std::min(chunk, signal.samples.size() - h.sent);
    const auto first = signal.samples.begin() + static_cast<std::ptrdiff_t>(h.sent);
    std::vector<double> part(first, first + static_cast<std::ptrdiff_t>(count));
    auto stream = std::make_shared<Kakshya::DynamicSoundStream>(PITCH_RATE, 1);
    stream->write_frames(std::vector<std::span<const double>> { part }, 0);
    const Yantra::Datum<std::vector<Kakshya::DataVariant>> input { std::vector<Kakshya::DataVariant> { std::move(part) }, stream };
    if (h.analyzer->submit(input)) {
        h.sent += count;
        h.waiting = true;
        h.refusals = 0;
        ++h.chunks;
        h.chunk_started = now_seconds();
    } else if (++h.refusals > 30) {
        MF_PRINT("hum: the pitch network refused the walk's sound; going on without it");
        h.analyzer.reset();
    }
}

/// How close two pitches are to sounding in tune: 1 at a unison, octave, fifth or
/// fourth (in any octave), falling to nothing about 30 cents away.
inline float consonance(float a, float b)
{
    if (!(a > 0.0F) || !(b > 0.0F))
        return 0.0F;
    const float cents = std::fmod(std::abs(1200.0F * std::log2(a / b)), 1200.0F);
    float off = std::min(cents, 1200.0F - cents);
    off = std::min({ off, std::abs(cents - 702.0F), std::abs(cents - 498.0F) });
    return std::exp(-(off / 15.0F) * (off / 15.0F));
}

/// One tape head as heard: the tunnel's hum where it reads, at its speed.
struct Voice {
    float hz {};
    float weight {};
};

/// How in tune the tape heads sound with each other.
///
/// Each head reads the measured hum where it is in its walk and hears it at its own
/// speed. Every pair of heads that both carry the hum counts by how close they are to
/// a unison, octave, fifth or fourth, weighed by both heads' level and sureness. Walk
/// A's head running backwards plays at the forward head's speed, so that pair alone
/// would always agree and is left out. The result builds over about a second and
/// fades over three. What is heard in tune grows familiar and counts for less.
inline void listen_for_tuning(Hum& h, const std::array<Voice, 5>& voices, float dt)
{
    float in_tune = 0.0F;
    float total = 0.0F;
    std::array<float, 5> part {};
    std::array<float, 5> part_total {};
    for (size_t i = 0; i < voices.size(); ++i) {
        for (size_t j = i + 1; j < voices.size(); ++j) {
            if (i == 0 && j == 1)
                continue;
            const float w = voices[i].weight * voices[j].weight;
            if (w <= 0.0F)
                continue;
            const float c = consonance(voices[i].hz, voices[j].hz);
            in_tune += w * c;
            total += w;
            part[i] += w * c;
            part[j] += w * c;
            part_total[i] += w;
            part_total[j] += w;
        }
    }
    const float now = total > 0.0F ? in_tune / total * ramp(0.002F, 0.015F, total) : 0.0F;
    const float seconds = now > h.tuned ? 1.0F : 3.0F;
    h.tuned += (now - h.tuned) * (1.0F - std::exp(-dt / seconds));

    size_t loudest = 0;
    for (size_t i = 1; i < voices.size(); ++i)
        if (voices[i].weight > voices[loudest].weight)
            loudest = i;
    h.heard = voices[loudest].hz;
    if (voices[loudest].hz > 0.0F && voices[loudest].weight > 0.0F) {
        const int pc = static_cast<int>(std::lround(12.0F * std::log2(voices[loudest].hz / 440.0F))) % 12;
        h.pitch_class = (pc + 12) % 12;
    }

    for (auto& f : h.familiar)
        f -= f * dt / 90.0F;
    if (h.pitch_class >= 0) {
        auto& f = h.familiar[static_cast<size_t>(h.pitch_class)];
        f += h.tuned * (1.0F - f) * dt / 25.0F;
        h.effective = h.tuned * (1.0F - 0.75F * f);
        if (h.effective > 0.05F)
            h.hue = static_cast<float>(h.pitch_class) / 12.0F;
    } else {
        h.effective = 0.0F;
    }

    for (size_t i = 0; i < part.size(); ++i) {
        const float target = part_total[i] > 0.0F ? h.effective * part[i] / part_total[i] : 0.0F;
        h.lift[i] += (target - h.lift[i]) * (1.0F - std::exp(-dt / 1.5F));
    }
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

    // Tape heads sounding in tune with each other count as a second way of settling,
    // beside calm movement: they build attention too, and lay down ink and attention
    // where the pen is.
    const float tuned = s.hum.effective;
    const float settle = s.calm + 0.5F * tuned * (1.0F - s.calm);

    s.attention += (s.calm * (1.0F - s.attention) / 12.0F
                       + tuned * (1.0F - s.attention) / 10.0F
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
    // Ink laid while the heads sound in tune leans toward the colour of the pitch heard,
    // its pitch class taken round the colour circle.
    float toward = s.hum.hue - hue;
    toward -= std::round(toward);
    hue += 0.6F * tuned * toward;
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
            m += near * settle * (1.0F - m) * dt / 5.0F;
            m -= near * s.agitation * m * dt / 1.5F;
            m -= m * dt / 120.0F;
            next[static_cast<size_t>(y) * MAP_W + static_cast<size_t>(x)] = std::clamp(m, 0.0F, 1.0F);

            glm::vec4 i = ink_at(x, y);
            const glm::vec4 ink_around = 0.25F * (ink_at(x - 1, y) + ink_at(x + 1, y) + ink_at(x, y - 1) + ink_at(x, y + 1));
            const float laying = near * settle;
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
        MF_PRINT("latentft: {:.1f} bands kept, toward the fast end {:.2f} (lean {:+.2f}), tour {:.2f}", s.lft_kept,
            0.5F + 0.5F * std::tanh(s.lft_lean / 0.25F), s.lft_lean, s.swap);
        MF_PRINT("imu angle {:+.1f} {:+.1f} {:+.1f} ({} messages)", s.imu_angle[0].load(), s.imu_angle[1].load(),
            s.imu_angle[2].load(), s.imu_messages.load());
        if (s.hum.analyzer && s.hum.walk < s.hum.signal.size() && !s.hum.signal[s.hum.walk].samples.empty())
            MF_PRINT("hum: measuring walk {}, {:.0f}%", s.hum.walk == 0 ? 'A' : 'B',
                100.0 * static_cast<double>(s.hum.sent) / static_cast<double>(s.hum.signal[s.hum.walk].samples.size()));
        constexpr std::array<const char*, 12> names { "A", "A#", "B", "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#" };
        MF_PRINT("hum: walk A records {:.1f} Hz here (sure {:.2f}), loudest head hears {:.1f} Hz {} | in tune {:.2f} effective {:.2f} familiar {:.2f} | lift {:.2f} {:.2f} {:.2f} {:.2f} {:.2f}",
            s.hum.recorded, s.hum.sure, s.hum.heard, s.hum.pitch_class >= 0 ? names[static_cast<size_t>(s.hum.pitch_class)] : "-",
            s.hum.tuned, s.hum.effective, s.hum.pitch_class >= 0 ? s.hum.familiar[static_cast<size_t>(s.hum.pitch_class)] : 0.0F,
            s.hum.lift[0], s.hum.lift[1], s.hum.lift[2], s.hum.lift[3], s.hum.lift[4]);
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
    const double wanted = s.pen_time ? static_cast<double>(s.motion) * v.direction : 1.0;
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

    const float depth = std::clamp(0.55F * std::sqrt(s.pressure) + (v.contact ? 0.45F * (0.5F + 0.5F * v.press_play) : 0.0F), 0.0F, 1.0F);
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
    build(s.smear, in_range * ramp(0.15F, 0.6F, glm::length(v.tilt_play)), 3.0F, 10.0F);
    build(s.slit, moving * ramp(0.85F, 0.97F, v.straight), 3.0F, 10.0F);
    build(s.mosaic, moving * ramp(4.0F, 8.0F, v.roam), 4.0F, 12.0F);
    build(s.spiral, in_range * ramp(0.8F, 3.0F, std::abs(v.turn)), 2.5F, 8.0F);
    s.spin += v.turn * 0.3F * s.spiral * static_cast<float>(dt);
    if (s.tone.x < -0.12F)
        build(s.swap, 1.0F, 6.0F, 6.0F);
    else if (s.tone.x > 0.12F)
        build(s.swap, 0.0F, 6.0F, 6.0F);

    // The sound follows the picture: backwards while retracing, quiet where it cannot go further.
    // Heads that sound in tune with the others come forward a little (lift, from the frame before).
    const double gate = s.pen_time ? std::clamp((std::abs(flow) - 0.02) / 0.3, 0.0, 1.0) : 1.0;
    const double main_a = 0.5 - 0.2 * s.swap;
    const double main_b = 0.3 + 0.2 * s.swap;
    const std::array<double, 5> speeds { flow, -flow, tilt_speed_a * flow, flow, tilt_speed_b * flow };
    const std::array<double, 5> levels {
        main_a * gate, 0.4 * s.pressure * gate, 0.35 * std::abs(v.tilt_play.x) * gate,
        main_b * gate, 0.3 * std::abs(v.tilt_play.y) * gate,
    };
    const double walk_gain = s.eq[0].taps.tap_count() + s.eq[1].taps.tap_count() > 0 ? 0.3 : 1.0;
    const auto lifted = [&](size_t i) { return walk_gain * levels[i] * (1.0 + 0.3 * s.hum.lift[i]); };
    if (s.taps_a.tap_count() == 3) {
        s.taps_a.speed(TAP_A_NOW, speeds[0]);
        s.taps_a.speed(TAP_A_REWIND, speeds[1]);
        s.taps_a.speed(TAP_A_TILT, speeds[2]);
        s.taps_a.level(TAP_A_NOW, lifted(0));
        s.taps_a.level(TAP_A_REWIND, lifted(1));
        s.taps_a.level(TAP_A_TILT, lifted(2));
    }
    if (s.taps_b.tap_count() == 2) {
        s.taps_b.speed(TAP_B_NOW, speeds[3]);
        s.taps_b.speed(TAP_B_TILT, speeds[4]);
        s.taps_b.level(TAP_B_NOW, lifted(3));
        s.taps_b.level(TAP_B_TILT, lifted(4));
    }

    // LatentFT: pressure keeps more of the timescales, from one band to all eight, following in
    // about a third of a second and settling back in under a second once released. A lean to one
    // side takes them from the slow end of the axis, the other side from the fast end, following
    // in about a second; with one band kept the lean sweeps it across the axis. The other
    // walk's tendency moves between the two recordings with the picture.
    if (s.eq[0].taps.tap_count() > 0 || s.eq[1].taps.tap_count() > 0) {
        const float reach = v.proximity ? std::sqrt(std::clamp(v.pressure, 0.0F, 1.0F)) : 0.0F;
        const float target = 1.0F + 7.0F * reach;
        s.lft_kept = ease(s.lft_kept, target, target > s.lft_kept ? 3.3F : 1.5F);
        if (v.proximity)
            s.lft_lean = ease(s.lft_lean, v.tilt.x, 1.0F);
        const float fast = 0.5F + 0.5F * std::tanh(s.lft_lean / 0.25F);
        const bool both = s.eq[0].taps.tap_count() > 0 && s.eq[1].taps.tap_count() > 0;
        const double toward_b = both ? std::clamp(static_cast<double>(s.swap), 0.0, 1.0) * std::numbers::pi / 2.0 : 0.0;
        for (size_t w = 0; w < 2; ++w) {
            EqSet& set = s.eq[w];
            if (set.taps.tap_count() == 0)
                continue;
            const double share = !both ? 1.0 : (w == 0 ? std::cos(toward_b) : std::sin(toward_b));
            std::vector<double> gains(set.taps.tap_count(), 0.0);
            eq_mix(s.lft_kept, fast, [&](uint32_t bands, double gain) {
                if (const int r = set.by_bands[bands]; r >= 0)
                    gains[static_cast<size_t>(r)] += gain;
            });
            for (size_t r = 0; r < gains.size(); ++r)
                set.taps.level(r, 0.9 * share * gains[r]);
        }
    }

    // What each head hears of the tunnel's hum: the measured pitch where it reads, at its speed.
    analyse_hum(s.hum);
    std::array<Voice, 5> voices {};
    const auto hear = [&](size_t i, const MayaFlux::Kriya::TapSet& taps, size_t tap, const HumMap& map) {
        if (!map.ready() || tap >= taps.tap_count())
            return;
        const auto position = taps.position(tap);
        if (!position)
            return;
        const auto [pitch, sure] = map.at(*position);
        voices[i] = { .hz = pitch * static_cast<float>(std::abs(speeds[i])), .weight = static_cast<float>(levels[i]) * sure };
    };
    hear(0, s.taps_a, TAP_A_NOW, s.hum.maps[0]);
    hear(1, s.taps_a, TAP_A_REWIND, s.hum.maps[0]);
    hear(2, s.taps_a, TAP_A_TILT, s.hum.maps[0]);
    hear(3, s.taps_b, TAP_B_NOW, s.hum.maps[1]);
    hear(4, s.taps_b, TAP_B_TILT, s.hum.maps[1]);
    if (s.hum.maps[0].ready()) {
        if (const auto position = s.taps_a.tap_count() > 0 ? s.taps_a.position(TAP_A_NOW) : std::nullopt) {
            std::tie(s.hum.recorded, s.hum.sure) = s.hum.maps[0].at(*position);
        }
    }
    listen_for_tuning(s.hum, voices, static_cast<float>(dt));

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
    if (const char* time = std::getenv("TUNNEL_TIME"); time && std::string_view(time) == "free")
        state->pen_time = false;

    const IO::VideoLoadConfig load {
        .video_options = IO::VideoReadOptions::EXTRACT_AUDIO,
        .target_width = WIDTH,
        .target_height = HEIGHT,
    };
    const auto io = get_io_manager();
    // In the game repo the walks sit in assets/video above this folder; elsewhere a dialog asks.
    const auto found_walk = [](std::string_view name) -> std::string {
        for (auto at = std::filesystem::path(__FILE__).parent_path(); at.has_relative_path(); at = at.parent_path())
            if (std::filesystem::exists(at / "assets/video" / name))
                return (at / "assets/video" / name).string();
        return {};
    };
    const auto pick = [&](const char* variable, std::string_view walk) {
        if (const char* path = std::getenv(variable))
            return io->load_video(path, load);
        if (const auto path = found_walk(walk); !path.empty())
            return io->load_video(path, load);
        return choose_video(load);
    };
    auto [video_a, sound_a] = pick("TUNNEL_WALK_A", "tunnel trip 2.1.mp4");
    if (!video_a) {
        MF_PRINT("No video chosen.");
        return;
    }
    auto [video_b, sound_b] = pick("TUNNEL_WALK_B", "tunnel trip 2.2.mp4");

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
    const std::array<std::pair<const char*, const char*>, 2> eq_sets { {
        { "TUNNEL_LATENTFT_A", "latentft_eq_mono_MIT_Infinite_Corridor_Walkthrough_s0" },
        { "TUNNEL_LATENTFT_B", "latentft_eq_mono_MIT_Infinite_Corridor_Relaxing_Walking_Tour_4K_s0" },
    } };
    for (size_t w = 0; w < eq_sets.size(); ++w) {
        const auto dir = eq_set_dir(eq_sets[w].first, eq_sets[w].second);
        if (!dir.empty() && load_eq_set(state->eq[w], dir))
            MF_PRINT("latentft: walk {} plays {} renders from {}", w == 0 ? 'A' : 'B', state->eq[w].taps.tap_count(), dir.filename().string());
        else
            MF_PRINT("latentft: no EQ set for walk {} (set {})", w == 0 ? 'A' : 'B', eq_sets[w].first);
    }

    // The walks' hum, measured once with the SwiftF0 pitch network (Weave fetches it into
    // data/tensors). The sound is mixed down and resampled on worker threads, then the
    // network takes it a chunk per frame while the piece already plays.
    // Refinement against the audio is left off: the network alone is within a few cents,
    // well inside the 15 cents that "in tune" allows, and refining every frame of a
    // walk would hold up the frame clock each time a chunk is collected.
    try {
        const auto path = (std::filesystem::path(Config::project_root()) / "data/tensors/swiftf0/weights.pt").string();
        const auto weights = io->load_tensors(path);
        if (!weights)
            throw std::runtime_error("no weights at " + path + "; fetch them with Weave");
        Yantra::PitchAnalyzerConfig pitch;
        pitch.refine = false;
        state->hum.analyzer = std::make_unique<Yantra::StandardPitchAnalyzer>(*weights, pitch);
        const std::array sounds { sound_a, sound_b };
        for (size_t w = 0; w < sounds.size(); ++w) {
            if (!sounds[w])
                continue;
            state->hum.maps[w].source_rate = static_cast<double>(sounds[w]->get_sample_rate());
            state->hum.prepared[w] = std::async(std::launch::async, [sound = sounds[w]] { return hum_signal(sound); });
        }
    } catch (const std::exception& e) {
        MF_PRINT("hum: no pitch network ({}); the tunnels' hum is not measured", e.what());
        state->hum.analyzer.reset();
    }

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
