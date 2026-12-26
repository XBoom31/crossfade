#pragma once

#include <string>

namespace align
{
// Shared lightweight provider logging/state used by the ONNX backend and its
// info-only helpers. Keeping these out of align_onnx.cpp lets the main app
// query build status without importing onnxruntime.dll.
void set_last_provider(const std::string &p);
std::string get_last_provider();
void log_line(const std::string &msg);
} // namespace align
