#include "addon/adapters/creation/fallout4.hpp"
#include "addon/adapters/host_logic.hpp"

namespace fw::adapters {

bool fallout4_matches(const GameInfo& game) { return exe_name(game.exe_path) == L"fallout4.exe"; }
std::unique_ptr<GameAdapter> fallout4_create() { return std::make_unique<CreationAdapter>(kFallout4Render); }

}  // namespace fw::adapters
