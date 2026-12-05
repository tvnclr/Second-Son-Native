// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace Modules {
struct Module;
}

namespace CameraTiming {

// Install the requested 1.07 camera and blur patches before guest text is sealed.
void Install(const Modules::Module& module);

} // namespace CameraTiming
