#pragma once

#include "MayaFlux/MayaFlux.hpp"

#include "MayaFlux/Kriya/InputEvents.hpp"
#include "MayaFlux/Vruta/EventManager.hpp"

#include "MazeView.hpp"
#include "Scene.hpp"

#include <optional>

namespace game {

/**
 * @brief Which asset is chosen in a window that shows the scene, and its name floating above it.
 *
 * A left click in the window chooses the asset under the pointer: the first one the ray from
 * that window's eye meets before any wall. A click on nothing leaves the choice as it was.
 * Dragging after the click moves the asset across the level it stands on, keeping where it
 * was grabbed. The name is a Forma Surface placed in the scene, shown only in that window,
 * turned to face its eye, and takes no input, so the camera keeps every press.
 */
class Selection {
public:
    /**
     * @brief Start choosing in @p viewer's window, which shows @p scene and @p maze. Call from a
     *        FRAME_ACCURATE task.
     * @return The selection, kept in MayaFlux's persistent store until End() as "selection", like the scene.
     */
    static Selection* open(Scene& scene, const MazeView& maze, Viewer viewer)
    {
        return MayaFlux::store("selection", std::shared_ptr<Selection>(new Selection(scene, maze, std::move(viewer)))).get();
    }

    /** @brief The window choosing happens in, and the eye it is seen from. */
    [[nodiscard]] const Viewer& viewer() const { return m_viewer; }

    [[nodiscard]] std::optional<size_t> selected() const { return m_selected; }

    /** @brief Choose @p asset, or nothing. A removed asset counts as nothing. */
    void select(std::optional<size_t> asset)
    {
        const auto* found = asset ? m_scene.asset(*asset) : nullptr;
        m_selected = found ? asset : std::nullopt;
        if (found) {
            m_label->set_text(found->name, label_params());
        }
        m_surface.layer().set_visible(m_label_id, found != nullptr);
    }

private:
    Selection(Scene& scene, const MazeView& maze, Viewer viewer)
        : m_scene(scene)
        , m_maze(maze)
        , m_viewer(std::move(viewer))
        , m_surface(MayaFlux::Portal::Forma::create_surface({ .window = m_viewer.window, .name = "selection" }))
    {
        namespace Forma = MayaFlux::Portal::Forma;

        auto target = Forma::slice(m_surface, MayaFlux::Portal::Graphics::PrimitiveTopology::TRIANGLE_LIST);
        m_label = std::make_shared<Forma::Element>();
        m_label->with_name("selected_name").with_bounds(label_bounds).with_buffer(target).with_text("", label_params(), label_bounds);
        m_label->interactive = false;
        m_label_id = m_surface.add(*m_label);
        m_surface.layer().set_visible(m_label_id, false);
        m_surface.set_placement([this] { return m_viewer.transform(); }, [this] { return label_placement(); });

        const auto& window = m_viewer.window;
        const auto events = MayaFlux::get_event_manager();
        const auto left = MayaFlux::IO::MouseButtons::Left;
        events->add_event(std::make_shared<MayaFlux::Vruta::Event>(
                              MayaFlux::Kriya::mouse_pressed(window, left, [this](double x, double y) { press(x, y); })),
            "editor_view_select");
        events->add_event(std::make_shared<MayaFlux::Vruta::Event>(
                              MayaFlux::Kriya::mouse_dragged(window, left, [this](double x, double y) { drag(x, y); })),
            "editor_view_drag");
        events->add_event(std::make_shared<MayaFlux::Vruta::Event>(
                              MayaFlux::Kriya::mouse_released(window, left, [this](double, double) { m_drag.reset(); })),
            "editor_view_drop");
    }

    /** The label in its plane, in NDC units: 5 to 1, as its 480 by 96 pixels are. */
    static constexpr MayaFlux::Kinesis::AABB2D label_bounds { .min = { -1.0F, -0.2F }, .max = { 1.0F, 0.2F } };
    /** Metres per NDC unit of the label, so it is 1.2 m wide in the scene. */
    static constexpr float label_scale = 0.6F;

    /** An asset being dragged: the level it moves on, and its origin's offset from the pointer there. */
    struct Drag {
        size_t asset;
        float level;
        glm::vec3 offset;
    };

    Scene& m_scene;
    const MazeView& m_maze;
    Viewer m_viewer;
    MayaFlux::Portal::Forma::Surface m_surface;
    std::shared_ptr<MayaFlux::Portal::Forma::Element> m_label;
    uint32_t m_label_id {};
    std::optional<size_t> m_selected;
    std::optional<Drag> m_drag;

    static MayaFlux::Portal::Text::PressParams label_params()
    {
        return {
            .color = { 0.807F, 0.807F, 0.776F, 1.0F },
            .background = { 0.010F, 0.011F, 0.014F, 0.75F },
            .render_bounds = { 480, 96 },
            .budget_h = 96,
        };
    }

    /** Half a metre over the chosen asset's rest pose, turned the way the eye is. */
    [[nodiscard]] glm::mat4 label_placement() const
    {
        const auto top = m_selected ? m_scene.top_of(*m_selected) : std::nullopt;
        if (!top) {
            return glm::scale(glm::mat4(1.0F), glm::vec3(0.0F));
        }
        const glm::mat4 eye = m_viewer.eye();
        glm::mat4 turn(1.0F);
        for (int axis = 0; axis < 3; ++axis) {
            turn[axis] = glm::vec4(glm::normalize(glm::vec3(eye[axis])), 0.0F);
        }
        return glm::translate(glm::mat4(1.0F), *top + glm::vec3(0.0F, 0.5F, 0.0F)) * turn * glm::scale(glm::mat4(1.0F), glm::vec3(label_scale));
    }

    /** Where @p ray meets the level plane at height @p level, if it does. */
    [[nodiscard]] static std::optional<glm::vec3> on_level(const MayaFlux::Kinesis::Ray& ray, float level)
    {
        const auto t = MayaFlux::Kinesis::ray_plane_parameter(ray, glm::vec3(0.0F, level, 0.0F), glm::vec3(0.0F, 1.0F, 0.0F));
        return t ? std::optional<glm::vec3>(ray.origin + *t * ray.direction) : std::nullopt;
    }

    void press(double x, double y)
    {
        m_drag.reset();
        if (m_viewer.window->get_event_source().pointer_claimed(0)) {
            return;
        }
        const auto ray = m_viewer.ray_at(x, y);
        const auto hit = m_scene.pick(ray, m_maze.nearest_wall(ray).value_or(std::numeric_limits<float>::max()));
        if (!hit) {
            return;
        }
        select(hit->asset);
        MF_PRINT("selection: {}", m_scene.asset(hit->asset)->name);

        const glm::vec3 origin(m_scene.asset(hit->asset)->player->placement()[3]);
        if (const auto grabbed = on_level(ray, origin.y)) {
            m_drag = Drag { .asset = hit->asset, .level = origin.y, .offset = origin - *grabbed };
        }
    }

    /** Move the dragged asset so the point grabbed stays under the pointer, on its level. */
    void drag(double x, double y)
    {
        auto* asset = m_drag ? m_scene.asset(m_drag->asset) : nullptr;
        if (!asset) {
            m_drag.reset();
            return;
        }
        const auto point = on_level(m_viewer.ray_at(x, y), m_drag->level);
        if (!point) {
            return;
        }
        glm::mat4 placement = asset->player->placement();
        placement[3] = glm::vec4(*point + m_drag->offset, 1.0F);
        asset->player->set_placement(placement);
    }
};

}
