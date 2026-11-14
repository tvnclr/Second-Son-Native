// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

#include "base/types.h"

// Puts pictures in the window through Vulkan. In this first version the picture is a test screen:
// a colour that turns with the game's flip counter, so a glance at the window tells whether the
// game's frame loop is alive. The game's own frames arrive with the command reader.
namespace Host::Presenter {

// Opens the window (Config: display), sets up Vulkan on the best graphics card and starts the
// thread that presents. False with a reason when any of it is not possible.
bool Start(std::string* error);

} // namespace Host::Presenter
