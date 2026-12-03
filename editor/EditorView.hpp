#pragma once

#include "MazeView.hpp"

namespace game {

/**
 * @brief The editor's own view of the world: a window with a camera of its own, showing the
 *        maze and the scene that the game view shows.
 *
 * The game view stays what the player sees. This one is for editing: choosing and dragging
 * assets, and the selected asset's name, happen here. The buffers are drawn once into each
 * window, each from its own camera, with no copy between them. The camera moves as the game
 * view's does (WASD and QE, right-drag, scroll, B), starting higher and to one side, and may
 * go further out.
 */
class EditorView {
public:
    /**
     * @brief Open the view in a new window. Call from a FRAME_ACCURATE task.
     * @return The view, kept in MayaFlux's persistent store until End() as "editor_view", or
     *         null if the window can't be made.
     */
    static EditorView* open(const MazeView& maze)
    {
        MayaFlux::Core::WindowCreateInfo info {};
        info.title = "editor view";
        info.width = 960;
        info.height = 720;
        auto window = MayaFlux::create_window(info);
        if (!window) {
            MF_ERROR(MayaFlux::Journal::Component::USER, MayaFlux::Journal::Context::Init, "editor view: could not create the window");
            return nullptr;
        }
        window->show();
        return MayaFlux::store("editor_view", std::shared_ptr<EditorView>(new EditorView(window, maze.span()))).get();
    }

    /** @brief The window, seen from the editor's camera. */
    [[nodiscard]] Viewer viewer() const { return m_camera->viewer(); }

private:
    EditorView(const std::shared_ptr<MayaFlux::Core::Window>& window, float span)
    {
        const MayaFlux::Kinesis::NavigationConfig camera {
            .initial_eye = { -span * 0.45F, span * 0.8F, span * 0.8F },
            .initial_target = { 0.0F, 0.0F, 0.0F },
            .near_plane = 0.1F,
            .move_speed = 10.0F,
        };
        // A maze beyond each side and higher than the game view's, so the whole level can be
        // seen from outside it. The floor is closed as in the game view.
        const MayaFlux::Kinesis::AABB3D bounds { .min = { -span * 1.5F, -span / 2, -span * 1.5F }, .max = { span * 1.5F, span * 1.5F, span * 1.5F } };
        m_camera = std::make_shared<Camera>(window, camera, bounds, 0.25F);
    }

    std::shared_ptr<Camera> m_camera;
};

}
