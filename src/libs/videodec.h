// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// libSceVideodec: the game's films (cut-scenes played as videos), decoded on the PC.
namespace Libs::Videodec {

// True while a film plays: a picture was handed to the game in the last quarter of a second.
bool PlayingRecently();

} // namespace Libs::Videodec
