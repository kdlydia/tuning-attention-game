// Starts MayaFlux and hands the graphics thread to the Rust editor: editor_start() once,
// then editor_frame() every frame. First it opens the game's own 3D view of the maze, which
// reloads when the editor saves, and the scene drawn in it, which the editor loads assets
// into, lit by the scene's sun and sky. The game view is what the player sees. The editor view
// shows the same maze and scene from a camera of its own: a left click there chooses an asset
// for the player window, dragging moves it, and new assets stand where it looks. The scene
// saved in the game's data/scene is loaded first, then any model or Alembic files given as
// arguments.
// With --test it runs the binding's press test instead, and with --check-player FILE it loads
// FILE into the scene, drives its player through play, pause, a crossfade, seek and stop, then
// removes it. --check-scene FILE loads FILE, moves it, saves the scene into a temporary folder,
// removes the asset and loads the saved scene back. --check-view FILE opens the editor view,
// loads FILE where it looks, and checks that both windows draw it and that a click on it in
// the editor view chooses it.
// All exit 0 on pass, 1 on fail, 2 if the check never ran.

#include "MayaFlux/MayaFlux.hpp"

#include "MayaFlux/Kriya/Tasks.hpp"
#include "MayaFlux/Nexus/Pheme/InfluenceList.hpp"
#include "MayaFlux/Portal/Text/Text.hpp"

#include "EditorView.hpp"
#include "MazeView.hpp"
#include "forma/src/lib.rs.h"
#include "scene/Scene.hpp"
#include "scene/Selection.hpp"
#include "scene_shim.h"

#include <atomic>
#include <string_view>

extern "C" void editor_start();
extern "C" void editor_frame();

namespace {

bool g_checks_passed = true;

void expect(bool pass, std::string_view what)
{
    MF_PRINT("check: {} {}", pass ? "ok  " : "FAIL", what);
    g_checks_passed = g_checks_passed && pass;
}

}

int main(int argc, char* argv[])
{
    const bool test = argc > 1 && std::string_view(argv[1]) == "--test";
    const bool check = argc > 2 && std::string_view(argv[1]) == "--check-player";
    const bool scene_check = argc > 2 && std::string_view(argv[1]) == "--check-scene";
    const bool view_check = argc > 2 && std::string_view(argv[1]) == "--check-view";

#ifdef MAYAFLUX_PROJECT_ROOT
    MayaFlux::Config::set_project_root(MAYAFLUX_PROJECT_ROOT);
#endif

    MayaFlux::Init();
    MayaFlux::Start();

    // Read after End(), which empties MayaFlux's persistent store, so it stays out of it.
    std::atomic<int> result { test || check || scene_check || view_check ? 2 : 0 };
    constexpr auto frame = MayaFlux::Vruta::ProcessingToken::FRAME_ACCURATE;

    std::vector<std::pair<double, std::function<void()>>> steps;
    if (test) {
        steps.emplace_back(0.1, [] { mf_rs::selftest_start(); });
        steps.emplace_back(1.0, [] { mf_rs::selftest_poke(); });
        steps.emplace_back(0.5, [&result] {
            result = mf_rs::selftest_check() ? 0 : 1;
            MayaFlux::Unblock();
        });
    } else if (check) {
        struct Check {
            std::string file;
            game::Scene* scene {};
            size_t index {};
            game::Player* player {};
            double held {};
        };
        auto& run = MayaFlux::make_persistent<Check>();
        run.file = argv[2];
        const auto finish = [&result] {
            result = g_checks_passed ? 0 : 1;
            MayaFlux::Unblock();
        };
        steps.emplace_back(0.1, [&run, finish] {
            auto lights = std::make_shared<MayaFlux::Nexus::InfluenceList>();
            auto* view = game::MazeView::open(GAME_MAZE_FILE, lights);
            run.scene = view ? game::Scene::open(view->window(), view->view(), lights, GAME_SHADER_DIR) : nullptr;
            const auto loaded = run.scene ? run.scene->load(run.file) : std::nullopt;
            run.index = loaded.value_or(0);
            run.player = loaded ? run.scene->asset(run.index)->player.get() : nullptr;
            expect(run.player && !run.player->motions().empty(), "the file loads with a motion");
            if (!run.player || run.player->motions().empty()) {
                run.player = nullptr;
                finish();
                return;
            }
            run.player->play(0);
        });
        steps.emplace_back(1.0, [&run] {
            if (!run.player) {
                return;
            }
            expect(run.player->current() == 0 && !run.player->paused() && run.player->time() > 0.0, "motion 0 plays");
            run.player->pause();
        });
        steps.emplace_back(0.3, [&run] { run.held = run.player ? run.player->time() : 0.0; });
        steps.emplace_back(0.5, [&run] {
            if (!run.player) {
                return;
            }
            expect(run.player->paused() && run.player->time() == run.held, "pause holds the time");
            run.player->play(run.player->motions().size() > 1 ? 1 : 0);
        });
        steps.emplace_back(0.6, [&run] {
            if (!run.player) {
                return;
            }
            const size_t wanted = run.player->motions().size() > 1 ? 1 : 0;
            expect(run.player->current() == wanted && !run.player->paused(), "playing another motion switches to it");
            run.player->seek(0.25);
        });
        steps.emplace_back(0.1, [&run] {
            if (!run.player) {
                return;
            }
            expect(run.player->time() >= 0.25 && run.player->time() < 0.6, "seek moves the time");
            run.player->stop();
        });
        steps.emplace_back(0.5, [&run] {
            if (!run.player) {
                return;
            }
            expect(!run.player->current(), "stop returns to rest");
            run.player = nullptr;
            expect(run.scene->remove(run.index) && !run.scene->asset(run.index) && run.scene->slots() == run.index + 1,
                "remove takes it out and keeps the slot");
        });
        steps.emplace_back(0.5, [&run, finish] {
            if (!run.scene || !g_checks_passed) {
                return;
            }
            expect(!run.scene->remove(run.index), "it can't be removed twice");
            finish();
        });
    } else if (scene_check) {
        struct SceneCheck {
            std::string file;
            std::filesystem::path folder;
        };
        auto& run = MayaFlux::make_persistent<SceneCheck>();
        run.file = argv[2];
        run.folder = std::filesystem::temp_directory_path() / "tuning_attention_scene_check";
        steps.emplace_back(0.1, [&run, &result] {
            auto lights = std::make_shared<MayaFlux::Nexus::InfluenceList>();
            auto* view = game::MazeView::open(GAME_MAZE_FILE, lights);
            auto* scene = view ? game::Scene::open(view->window(), view->view(), lights, GAME_SHADER_DIR) : nullptr;
            const auto loaded = scene ? scene->load(run.file) : std::nullopt;
            expect(loaded.has_value(), "the file loads");
            if (loaded) {
                auto& player = *scene->asset(*loaded)->player;
                const glm::mat4 moved = glm::translate(glm::mat4(1.0F), glm::vec3(1.5F, 0.0F, -2.0F)) * player.placement();
                player.set_placement(moved);
                expect(scene->save(run.folder, GAME_ROOT_DIR) == 1U, "saving writes the one asset");
                expect(scene->remove(*loaded), "the asset can be removed");
                expect(scene->load_saved(run.folder, GAME_ROOT_DIR) == 1U, "loading the saved scene brings one asset back");
                const auto* back = scene->asset(scene->slots() - 1);
                float off = back ? 0.0F : 1.0F;
                for (int column = 0; back && column < 4; ++column) {
                    off = std::max(off, glm::length(back->player->placement()[column] - moved[column]));
                }
                expect(off < 1e-5F, "it stands where it was saved");
            }
            result = g_checks_passed ? 0 : 1;
            MayaFlux::Unblock();
        });
    } else if (view_check) {
        struct ViewCheck {
            std::string file;
            game::Scene* scene {};
            game::Selection* selection {};
            game::Viewer game_view;
            std::optional<size_t> loaded;
        };
        auto& run = MayaFlux::make_persistent<ViewCheck>();
        run.file = argv[2];
        steps.emplace_back(0.1, [&run, &result] {
            auto lights = std::make_shared<MayaFlux::Nexus::InfluenceList>();
            auto* view = game::MazeView::open(GAME_MAZE_FILE, lights);
            auto* editor = view ? game::EditorView::open(*view) : nullptr;
            expect(editor != nullptr, "the editor view opens");
            if (!editor) {
                result = 1;
                MayaFlux::Unblock();
                return;
            }
            run.scene = game::Scene::open(view->window(), view->view(), lights, GAME_SHADER_DIR);
            run.game_view = { .window = view->window(), .view = view->view() };
            view->also_show_in(editor->viewer());
            run.scene->also_show_in(editor->viewer());
            run.selection = game::Selection::open(*run.scene, *view, editor->viewer());
            run.loaded = run.scene->load(run.file, run.scene->looked_at(editor->viewer().view));
            expect(run.loaded.has_value(), "the file loads where the editor view looks");
        });
        // A second later, once both windows have drawn.
        steps.emplace_back(1.0, [&run, &result] {
            const auto* asset = run.loaded ? run.scene->asset(*run.loaded) : nullptr;
            if (asset) {
                const auto& viewer = run.selection->viewer();
                bool both = !asset->realization->parts().empty();
                for (const auto& part : asset->realization->parts()) {
                    for (const auto& renderer : { part.network_buffer ? part.network_buffer->get_render_processor() : nullptr,
                             part.instance_buffer ? part.instance_buffer->get_render_processor() : nullptr }) {
                        if (renderer) {
                            both = both && renderer->get_target_window() != viewer.window && renderer->targets_window(viewer.window)
                                && renderer->has_destination_view({ .window = viewer.window });
                        }
                    }
                }
                expect(both, "every part draws into the game view and the editor view, with the editor's camera there");

                // A click where the middle of the asset shows in the editor view, half way up it.
                const auto& state = viewer.window->get_state();
                const auto top = run.scene->top_of(*run.loaded);
                const auto vt = viewer.transform();
                const glm::vec4 clip = vt.projection * vt.view * glm::vec4(top.value_or(glm::vec3(0.0F)) - glm::vec3(0.0F, asset->size.y / 2, 0.0F), 1.0F);
                const glm::vec2 ndc = glm::vec2(clip) / clip.w;
                const auto hit = top && clip.w > 0.0F
                    ? run.scene->pick(viewer.ray_at((ndc.x + 1.0) / 2.0 * state.current_width, (1.0 - ndc.y) / 2.0 * state.current_height))
                    : std::nullopt;
                expect(hit && hit->asset == *run.loaded, "a click on the asset in the editor view chooses it");
                expect(glm::length(glm::vec3(viewer.eye()[3]) - glm::vec3(run.game_view.eye()[3])) > 1.0F,
                    "the editor view's eye is not the game view's");
            }
            result = g_checks_passed ? 0 : 1;
            MayaFlux::Unblock();
        });
    } else {
        steps.emplace_back(0.1, [first_assets = std::vector<std::string>(argv + 1, argv + argc)] {
            // Inter, rasterized near the size the tool rows draw it, so glyphs are not rescaled.
            // MayaFlux's own default (sans-serif at 24 px) stays if Inter isn't installed.
            if (!MayaFlux::Portal::Text::set_default_font("Inter", "Regular", 16, 1024)) {
                MF_PRINT("editor: Inter not found, keeping the default font");
            }
            auto lights = std::make_shared<MayaFlux::Nexus::InfluenceList>();
            auto* view = game::MazeView::open(GAME_MAZE_FILE, lights);
            if (view) {
                MayaFlux::schedule_metro(0.25, [view] { view->reload_if_changed(); }, "game_view_reload", frame);
                auto* scene = game::Scene::open(view->window(), view->view(), lights, GAME_SHADER_DIR);
                // Editing happens in the editor view. Without one it happens in the game view.
                auto* editor = game::EditorView::open(*view);
                game::Viewer editing { .window = view->window(), .view = view->view() };
                if (editor) {
                    editing = editor->viewer();
                    view->also_show_in(editing);
                    scene->also_show_in(editing);
                }
                mf_scene::attach(scene, game::Selection::open(*scene, *view, editing));
                scene->load_saved(GAME_SCENE_DIR, GAME_ROOT_DIR);
                // In two rows across where the editor looks: pieces up to 2.5 m wide in front, and
                // wider ones 4 m behind them, each row centred and spaced by the pieces' widths.
                const glm::vec3 middle = scene->looked_at(editing.view);
                std::vector<size_t> front;
                std::vector<size_t> back;
                for (const auto& file : first_assets) {
                    if (const auto index = scene->load(file, middle)) {
                        const auto& size = scene->asset(*index)->size;
                        (std::max(size.x, size.z) > 2.5F ? back : front).push_back(*index);
                    }
                }
                const auto lay_out = [scene, middle](const std::vector<size_t>& row, float behind) {
                    constexpr float gap = 0.8F;
                    float width = 0.0F;
                    for (const size_t i : row) {
                        width += std::max(scene->asset(i)->size.x, 1.0F) + gap;
                    }
                    float x = -width / 2;
                    for (const size_t i : row) {
                        const float w = std::max(scene->asset(i)->size.x, 1.0F) + gap;
                        const auto& player = scene->asset(i)->player;
                        player->set_placement(glm::translate(glm::mat4(1.0F), glm::vec3(x + w / 2, 0.0F, -behind)) * player->placement());
                        x += w;
                    }
                };
                lay_out(front, 0.0F);
                lay_out(back, 4.0F);
            }
            editor_start();
        });
        MayaFlux::get_scheduler()->add_task(MayaFlux::Kriya::each_cycle([] { editor_frame(); }, frame), "editor_frame");
    }
    MayaFlux::schedule_sequence(std::move(steps), "editor", frame);

    MayaFlux::Await();
    MayaFlux::End();
    return result.load();
}
