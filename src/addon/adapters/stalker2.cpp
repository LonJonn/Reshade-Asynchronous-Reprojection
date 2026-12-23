#include "addon/adapters/stalker2.hpp"
#include "addon/adapters/host_logic.hpp"

namespace fw::adapters {

bool stalker2_matches(const GameInfo& game) { return exe_name(game.exe_path) == L"stalker2-win64-shipping.exe"; }

// (the hands and weapon outline goes in here: std::make_unique<Stalker2Adapter>(<the classifier of stalker2_first_person.hpp>))
std::unique_ptr<GameAdapter> stalker2_create() { return std::make_unique<Stalker2Adapter>(); }

}  // namespace fw::adapters
