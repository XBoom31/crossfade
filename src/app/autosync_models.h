#pragma once

#include <string>

// Provisions the pinned Auto-Sync ONNX models (CTA aligner, vocab.json and
// Beat This) when they are missing. The installers already do this for fresh
// installs; this covers in-app updates and older installs that skipped the
// installer's model step.
namespace autosync_models
{

bool required_models_present(const std::string &models_dir);
std::string script_path();
bool script_available();
bool is_provisioning();
std::string status_text();

// Starts a background provisioning pass when required models are missing (or
// unconditionally when force is true). Safe to call from the main thread.
void provision_if_needed(bool force = false);

} // namespace autosync_models
