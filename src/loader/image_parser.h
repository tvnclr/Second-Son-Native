// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

#include "loader/module_image.h"

// Internal entry point of the loader package (the public one is LoadModuleImage in
// loader/module_image.h). Kept separate so tests can parse bytes that never were a file on disk,
// for instance a damaged copy of a real program file.
namespace Loader {

// Parses `image->file`, which the caller has filled, and writes every other field of `image`
// except `path` and `file_name`, which are kept. Never throws. Returns false and a message in
// `error` when the bytes cannot be used; the message does not include the file name.
bool ParseModuleImage(ModuleImage* image, std::string* error);

} // namespace Loader
