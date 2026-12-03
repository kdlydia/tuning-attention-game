#pragma once

#include "MayaFlux/Transitive/Reflect/Describe.hpp"

#ifndef MAYAFLUX_REFLECT_SCAN

namespace MayaFlux::Reflect::Generated {

template <>
struct Description<::game::SavedAsset> {
    static constexpr std::string_view name = "game::SavedAsset";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::game::SavedAsset::file> { "file" },
            Member<&::game::SavedAsset::placement> { "placement" },
        };
    }
};

template <>
struct Description<::game::SavedScene> {
    static constexpr std::string_view name = "game::SavedScene";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::game::SavedScene::assets> { "assets" },
        };
    }
};

template <>
struct Description<::game::SavedState> {
    static constexpr std::string_view name = "game::SavedState";

    static constexpr auto members()
    {
        return std::tuple {
            Member<&::game::SavedState::user_state> { "user_state" },
        };
    }
};

}

#endif
