// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// A JPEG made a PNG: a cover some thumbnail repositories keep as a JPEG (named .png or .jpg), kept as the PNG the
// launcher's tiles and the games' Side art read (SDL reads PNGs alone)
#pragma once

#include <filesystem>
#include <string>

namespace launcher {

// The JPEG `from` written as the PNG `to`; false, with `error` saying why, when it could not be read or written
bool jpeg_to_png(const std::filesystem::path& from, const std::filesystem::path& to, std::string& error);

}  // namespace launcher
