#pragma once

#include <memory>

#include "Frust/SteamBridge.h"

namespace ce::steam
{
// The FRust bridge over the process's steam::Runtime. Cheap and stateless; install one on each script host that may use Steam.
std::shared_ptr<frust::SteamBridge> MakeSteamBridge();
} // namespace ce::steam
