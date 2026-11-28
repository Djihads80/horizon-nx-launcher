//! Photographs the app's own window, for looking at the UI on a desktop build: HORIZON_SHOT=/x.bmp.
#pragma once

#include <string>

namespace launcher
{

void startSelfCapture(const std::string& path);

} // namespace launcher
