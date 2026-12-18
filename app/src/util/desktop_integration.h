#pragma once

#include <glib.h>
#include <optional>
#include <string>

namespace orion::desktop {

// Resolve paths in the launching process, before forwarding to another instance.
std::optional<std::string> launch_uri(const char* argument);

enum class BrowserStatus { unavailable, other, current };

BrowserStatus browser_status();
bool set_default_browser(GError** error);

} // namespace orion::desktop
