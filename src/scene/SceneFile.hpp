#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#include <glm/vec4.hpp>

#include <string>
#include <vector>

/**
 * What the game keeps of a scene beside MayaFlux's own saved state. Scene::save() writes it as
 * the state's user_state, and Scene::load_saved() reads only that part back. The game's build
 * generates the descriptions (SceneFile.describe.hpp) with mayaflux_reflect before compiling.
 */
namespace game {

/**
 * @brief One asset of a saved scene: its file, relative to the game's folder, and where it
 *        stands, as the four columns of its placement matrix. (MayaFlux's JSONSerializer
 *        handles glm vectors but does not compile for a glm::mat4.)
 */
struct SavedAsset {
    std::string file;
    std::vector<glm::vec4> placement;
};

MF_DESCRIBE(SavedAsset)

/** @brief The assets of a saved scene, in the order they were loaded. */
struct SavedScene {
    std::vector<SavedAsset> assets;
};

MF_DESCRIBE(SavedScene)

/** @brief The part of a saved state's tapestry.json the game reads. */
struct SavedState {
    SavedScene user_state;
};

MF_DESCRIBE(SavedState)

}
#include "SceneFile.describe.hpp"
