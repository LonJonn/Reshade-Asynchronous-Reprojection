#include "addon/adapters/stalker2.hpp"

namespace fw::adapters {

bool stalker2_matches(const GameInfo& game) { return stalker2_exe(game); }

std::unique_ptr<GameAdapter> stalker2_create() { return std::make_unique<Stalker2Adapter>(); }

}  // namespace fw::adapters
