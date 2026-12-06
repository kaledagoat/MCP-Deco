#pragma once

#include "Types.hpp"

#include <map>
#include <string>
#include <string_view>

namespace dm {
    // The game's own object text format ("1,ID,2,X,3,Y,..."): what the editor copies, pastes and saves.
    std::string buildObjectString(PlaceSpec const& spec);

    // key -> value of one object's save string.
    std::map<int, std::string> parseObjectString(std::string_view text);

    // Numbers as the game writes them: no trailing zeros, at most 3 decimals.
    std::string formatNumber(double value);
}
