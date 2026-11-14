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

// Size of the pictures ShowPicture takes: the window's drawable area.
inline constexpr u32 kPictureWidth = 1280;
inline constexpr u32 kPictureHeight = 720;

// Replaces the test screen with a picture made on the CPU: kPictureWidth x kPictureHeight pixels,
// rows from the top, each pixel 0xAARRGGBB. The pixels are copied; the next presented frame shows
// them. Does nothing when there is no window.
void ShowPicture(const u32* pixels);

} // namespace Host::Presenter
