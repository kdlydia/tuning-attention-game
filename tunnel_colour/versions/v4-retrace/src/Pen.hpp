#pragma once

#include "MayaFlux/MayaFlux.hpp"

#include "MayaFlux/Kinesis/MotionChannel.hpp"
#include "MayaFlux/Kinesis/Spatial/Lattice.hpp"
#include "MayaFlux/Nodes/Input/TabletNode.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <optional>

namespace tunnel {

/// Stroke samples the shader can see, newest first from the head.
constexpr size_t TRAIL = 128;

/// The path is measured on screen (16:9), in screen heights, so retracing matches what is seen.
inline const glm::vec2 SCREEN { 16.0F / 9.0F, 1.0F };
/// Spacing of the remembered path.
constexpr float RETRACE_STEP = 0.012F;
/// How far from the line a hand can stray and still be going back over it.
constexpr float RETRACE_WIDTH = 0.03F;
/// Points of path remembered, about seven screen heights of travel.
constexpr size_t RETRACE_POINTS = 600;

/// The lattice the pen's path is read through: four columns, three rows over the tablet.
inline const MayaFlux::Kinesis::Lattice2D LATTICE {
    .resolution = { 4U, 3U },
    .bounds = { .min = glm::vec2(0.0F), .max = glm::vec2(1.0F) },
};

/// Wall-clock seconds since the program started.
inline double now_seconds()
{
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

/// What the frame clock reads each frame. Copied whole under the lock.
struct PenView {
    glm::vec2 pos { 0.5F };
    float pressure {};
    float hover {};
    glm::vec2 tilt {};
    float rotation {};
    float slider {};
    glm::vec2 velocity {};
    float speed {};
    float curvature {};
    float pressure_rate {};
    float jerk {};
    float tilt_rate {};
    float motion {};
    float sensed {};
    float steadiness { 1.0F };
    glm::vec2 tilt_play {};
    float press_play {};
    /// +1 going forwards, -1 going back over the path; eases between the two.
    float direction { 1.0F };
    bool retracing {};
    uint32_t path_points {};
    double last_frame {};
    bool proximity {};
    bool contact {};
    uint32_t buttons {};
    uint64_t touches {};
    uint64_t flicks {};
    uint64_t taps {};
    glm::uvec2 cell {};
    size_t crossings {};
    bool scribble {};
    std::array<glm::vec4, TRAIL> trail {};
    uint32_t trail_head {};
    uint32_t trail_count {};
};

/// Tablet frames in, motion out. on_frame runs on the input thread and owns the
/// motion channels; view() hands the frame clock a copy.
class Pen {
public:
    /// Scene time written by the frame clock; trail samples are stamped with it.
    std::shared_ptr<std::atomic<double>> clock { std::make_shared<std::atomic<double>>(0.0) };

    void on_frame(const MayaFlux::Nodes::Input::TabletContext& ctx)
    {
        using MayaFlux::Core::TabletFrame;

        const double t = now_seconds();
        const double dt = std::clamp(m_last > 0.0 ? t - m_last : 1.0 / 200.0, 1e-4, 0.1);
        m_last = t;

        const auto& f = ctx.frame;
        const bool proximity = ctx.in_proximity();
        const bool contact = ctx.in_contact();
        const glm::vec2 pos { f[TabletFrame::X], f[TabletFrame::Y] };
        const glm::vec2 tilt { f[TabletFrame::TILT_X] / 90.0, f[TabletFrame::TILT_Y] / 90.0 };
        const auto pressure = static_cast<float>(f[TabletFrame::PRESSURE]);
        const auto distance = f[TabletFrame::DISTANCE];

        if (proximity && !m_was_near) {
            restart();
            // Coming back into range away from where the path ends starts a new path.
            if (!m_path.empty() && glm::distance(pos * SCREEN, m_path.back()) > RETRACE_WIDTH) {
                m_path.clear();
                m_retracing = false;
            }
        }
        m_was_near = proximity;

        glm::vec2 velocity {};
        float curvature {};
        float pressure_rate {};
        float tilt_rate {};
        float distance_rate {};
        float jerk {};
        size_t crossings = m_crossings;
        bool scribble {};
        glm::uvec2 cell = m_cell;

        if (proximity && m_position) {
            m_position->update(pos, dt);
            m_pressure->update(pressure, dt);
            m_tilt->update(tilt, dt);
            m_distance->update(distance, dt);
            if (++m_samples > 4) {
                velocity = m_position->derivative<1>();
                curvature = MayaFlux::Kinesis::channel_curvature(*m_position);
                pressure_rate = static_cast<float>(m_pressure->derivative<1>());
                tilt_rate = glm::length(m_tilt->derivative<1>());
                distance_rate = static_cast<float>(std::abs(m_distance->derivative<1>()));
                jerk = glm::length(m_position->derivative<3>());
            }
            if (const auto* path = m_position->trajectory_2d()) {
                cell = path->current_cell();
                if (path->crossing_count() != m_path_crossings) {
                    m_path_crossings = path->crossing_count();
                    ++crossings;
                    m_impulse += 0.4F;
                }
                scribble = path->crossings_in_window(12) >= 5 && path->unique_cells_in_window(12) <= 2;
            }
        }
        m_impulse *= static_cast<float>(std::exp(-6.0 * dt));

        const float speed = glm::length(velocity);
        const auto follow = [dt](double seconds) { return static_cast<float>(1.0 - std::exp(-dt / seconds)); };

        // Subtle movement counts. Speed is measured against the position channel's own
        // noise floor and compressed, so a movement just above the noise already moves
        // time and doubling it only adds a step. The channel's acceleration, against
        // the speed, says how erratic the movement is: smooth movement keeps its effect,
        // twitchy movement is damped, so a frantic hand gains nothing.
        float sensed {};
        float steadiness = 1.0F;
        glm::vec2 tilt_play {};
        float press_play {};
        float tilt_drive {};
        float press_drive {};
        if (proximity && m_position && m_samples > 4) {
            const glm::vec2 floor_pos {
                static_cast<float>(m_position->estimate_for_component(0).floor()),
                static_cast<float>(m_position->estimate_for_component(1).floor()),
            };
            const float speed_floor = std::max(glm::length(floor_pos) / static_cast<float>(dt), 0.005F);
            const float erratic = glm::length(m_position->derivative<2>()) * 0.15F / std::max(speed, speed_floor);
            steadiness = 1.0F / (1.0F + (erratic * 0.5F) * (erratic * 0.5F));
            sensed = std::min(std::log1p(speed / speed_floor * 0.5F) / std::log1p(25.0F), 1.5F);

            // Tilt and pressure play as changes from where they have been held: a
            // baseline follows each over about 5 s, and the deviation goes through a
            // steep curve, so a few degrees or a slight change of pressure do most of
            // the work. Holding still lets the baseline catch up.
            m_tilt_smooth += (tilt - m_tilt_smooth) * follow(0.12);
            m_tilt_base += (m_tilt_smooth - m_tilt_base) * follow(5.0);
            const glm::vec2 tilt_floor {
                static_cast<float>(m_tilt->estimate_for_component(0).floor()),
                static_cast<float>(m_tilt->estimate_for_component(1).floor()),
            };
            const float tilt_scale = std::max(0.033F, 3.0F * glm::length(tilt_floor));
            tilt_play = glm::tanh((m_tilt_smooth - m_tilt_base) / tilt_scale);
            tilt_drive = 1.0F - std::exp(-glm::length(tilt_play - m_tilt_play_prev) / static_cast<float>(dt) / 1.5F);
            m_tilt_play_prev = tilt_play;

            if (contact) {
                m_press_smooth += (pressure - m_press_smooth) * follow(0.08);
                m_press_base += (m_press_smooth - m_press_base) * follow(4.0);
                press_play = std::tanh((m_press_smooth - m_press_base) / 0.04F);
            } else {
                m_press_smooth = 0.0F;
                m_press_base = 0.0F;
            }
            press_drive = 1.0F - std::exp(-std::abs(press_play - m_press_play_prev) / static_cast<float>(dt) / 1.5F);
            m_press_play_prev = press_play;

            retrace(pos, velocity, speed > 2.0F * speed_floor);
        }
        m_direction += ((m_retracing ? -1.0F : 1.0F) - m_direction) * follow(0.15);
        m_drive += (sensed * steadiness - m_drive) * follow(0.25);
        const float motion = proximity
            ? std::min(2.2F * m_drive + 0.8F * tilt_drive + 0.5F * press_drive + m_impulse, 3.0F)
            : 0.0F;

        std::scoped_lock lock(m_lock);
        auto& v = m_view;

        if (contact && !v.contact)
            ++v.touches;
        if (pressure_rate > 25.0F && t - m_last_tap > 0.25) {
            ++v.taps;
            m_last_tap = t;
        }
        if (speed > 3.0F && t - m_last_flick > 0.35) {
            ++v.flicks;
            m_last_flick = t;
        }

        v.pos = proximity ? pos : v.pos;
        v.pressure = contact ? pressure : 0.0F;
        v.hover = proximity ? 1.0F - static_cast<float>(distance) : 0.0F;
        v.tilt = tilt;
        v.rotation = static_cast<float>(f[TabletFrame::ROTATION] / 180.0);
        v.slider = static_cast<float>(f[TabletFrame::SLIDER]);
        v.velocity = velocity;
        v.speed = speed;
        v.curvature = std::isfinite(curvature) ? std::abs(curvature) : 0.0F;
        v.pressure_rate = pressure_rate;
        v.jerk = std::isfinite(jerk) ? jerk : 0.0F;
        v.tilt_rate = std::isfinite(tilt_rate) ? tilt_rate : 0.0F;
        v.motion = motion;
        v.sensed = sensed;
        v.steadiness = steadiness;
        v.tilt_play = tilt_play;
        v.press_play = press_play;
        v.direction = m_direction;
        v.retracing = m_retracing;
        v.path_points = static_cast<uint32_t>(m_path.size());
        v.last_frame = t;
        v.proximity = proximity;
        v.contact = contact;
        v.buttons = static_cast<uint32_t>(f[TabletFrame::BUTTONS]);
        v.cell = cell;
        v.crossings = crossings;
        v.scribble = scribble;
        m_cell = cell;
        m_crossings = crossings;

        if (contact && (glm::distance(pos, m_last_point) > 0.004F || t - m_last_point_time > 0.03)) {
            v.trail[v.trail_head] = { pos.x, pos.y, pressure, static_cast<float>(clock->load()) };
            v.trail_head = static_cast<uint32_t>((v.trail_head + 1) % TRAIL);
            v.trail_count = std::min<uint32_t>(v.trail_count + 1, TRAIL);
            m_last_point = pos;
            m_last_point_time = t;
        }
    }

    [[nodiscard]] PenView view() const
    {
        std::scoped_lock lock(m_lock);
        return m_view;
    }

private:
    /// Retracing. The path the pen has taken in range (hovering or touching) is kept
    /// as a stack of points RETRACE_STEP apart. Moving back along its newest end,
    /// within RETRACE_WIDTH of the line, takes points off and reads as going back;
    /// moving onto new ground adds points and reads as going forwards. Anything in
    /// between keeps the last reading, so a wobble or a corner does not flip it.
    void retrace(glm::vec2 pos, glm::vec2 velocity, bool moving)
    {
        const glm::vec2 p = pos * SCREEN;
        const glm::vec2 vel = velocity * SCREEN;
        bool back = false;
        bool ahead = false;

        // Past the point before the newest, going back: that stretch has been retraced.
        while (m_path.size() >= 2) {
            const glm::vec2 a = m_path[m_path.size() - 2];
            const glm::vec2 b = m_path.back();
            if (glm::distance(p, a) > RETRACE_WIDTH || glm::dot(p - a, b - a) > 0.0F)
                break;
            m_path.pop_back();
            back = true;
        }

        bool inside = false;
        if (m_path.size() >= 2) {
            const glm::vec2 a = m_path[m_path.size() - 2];
            const glm::vec2 b = m_path.back();
            const float length = glm::length(b - a);
            if (length > 1e-6F) {
                const glm::vec2 along_line = (b - a) / length;
                const float t = glm::dot(p - a, along_line) / length;
                const float off = glm::distance(p, a + (b - a) * std::clamp(t, 0.0F, 1.0F));
                const bool on_line = off <= RETRACE_WIDTH && t <= 1.0F + RETRACE_WIDTH / length;
                inside = off <= RETRACE_WIDTH && t < 1.0F;
                const float along = glm::dot(vel, along_line);
                const float pace = glm::length(vel);
                if (on_line && moving && along < -0.4F * pace)
                    back = true;
                else if (on_line && moving && along > 0.4F * pace)
                    ahead = true;
            }
        }

        if (!back && !inside && (m_path.empty() || glm::distance(p, m_path.back()) >= RETRACE_STEP)) {
            ahead = ahead || !m_path.empty();
            m_path.push_back(p);
            if (m_path.size() > RETRACE_POINTS)
                m_path.pop_front();
        }

        if (back)
            m_retracing = true;
        else if (ahead)
            m_retracing = false;
    }

    /// Fresh channels each time the pen comes into range, so the jump from where
    /// it left does not read as motion.
    void restart()
    {
        using MayaFlux::Kinesis::Stochastic::EstimateModel;
        m_position.emplace(EstimateModel::MEDIAN_ABSOLUTE_DEVIATION, 5);
        m_position->filter_order(2, 8, 3.5);
        m_position->filter_order(3, 8, 3.5);
        m_position->enable_trajectory_2d(LATTICE, 16);
        m_pressure.emplace(EstimateModel::MEDIAN_ABSOLUTE_DEVIATION, 5);
        m_pressure->filter_order(1, 8, 3.5);
        m_tilt.emplace(EstimateModel::MEDIAN_ABSOLUTE_DEVIATION, 5);
        m_distance.emplace(EstimateModel::MEDIAN_ABSOLUTE_DEVIATION, 5);
        m_samples = 0;
        m_path_crossings = 0;
    }

    mutable std::mutex m_lock;
    PenView m_view;

    std::optional<MayaFlux::Kinesis::MotionChannel<glm::vec2>> m_position;
    std::optional<MayaFlux::Kinesis::MotionChannel<double>> m_pressure;
    std::optional<MayaFlux::Kinesis::MotionChannel<glm::vec2>> m_tilt;
    std::optional<MayaFlux::Kinesis::MotionChannel<double>> m_distance;
    uint32_t m_samples {};
    size_t m_path_crossings {};
    size_t m_crossings {};
    glm::uvec2 m_cell {};
    float m_drive {};
    glm::vec2 m_tilt_smooth {};
    glm::vec2 m_tilt_base {};
    glm::vec2 m_tilt_play_prev {};
    float m_press_smooth {};
    float m_press_base {};
    float m_press_play_prev {};
    float m_impulse {};
    std::deque<glm::vec2> m_path;
    bool m_retracing {};
    float m_direction { 1.0F };
    bool m_was_near {};
    double m_last {};
    double m_last_tap {};
    double m_last_flick {};
    glm::vec2 m_last_point { -1.0F };
    double m_last_point_time {};
};

} // namespace tunnel
