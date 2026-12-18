#include "desktop_integration.h"

#include <gio/gio.h>
#include <gio/gdesktopappinfo.h>
#include <glib/gi18n.h>
#include <cstring>
#include <string_view>

namespace orion::desktop {

static std::optional<std::string>
local_file_uri(const char* path)
{
    if (!path || !g_file_test(path, G_FILE_TEST_IS_REGULAR)) return std::nullopt;
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autofree char* uri = g_file_get_uri(file);
    return std::string(uri);
}

std::optional<std::string>
launch_uri(const char* argument)
{
    if (!argument || !*argument) return std::nullopt;
    if (!g_uri_peek_scheme(argument)) return local_file_uri(argument);

    // Desktop launches are not address-bar input. Only accept web links and
    // local files, and keep escaped path, query and fragment bytes intact.
    if (!g_utf8_validate(argument, -1, nullptr)) return std::nullopt;
    g_autoptr(GUri) uri = g_uri_parse(argument, G_URI_FLAGS_ENCODED, nullptr);
    if (!uri) return std::nullopt;

    std::string_view scheme = g_uri_get_scheme(uri);
    const char* host = g_uri_get_host(uri);
    if (scheme == "http" || scheme == "https") {
        if (!host || !*host || std::strpbrk(host, " \t\r\n\\/?#@")) return std::nullopt;
        // Orion compares schemes case-sensitively.
        return std::string(scheme) + (argument + scheme.size());
    }

    if (scheme != "file" || (host && *host && g_ascii_strcasecmp(host, "localhost") != 0) ||
        g_uri_get_userinfo(uri) || g_uri_get_port(uri) != -1 || !g_path_is_absolute(g_uri_get_path(uri))) {
        return std::nullopt;
    }

    // Only the path names a file. Keep the page's query and fragment for WebKit.
    g_autofree char* path = g_uri_unescape_string(g_uri_get_path(uri), "/");
    auto local_uri = local_file_uri(path);
    if (!local_uri) return std::nullopt;
    if (const char* suffix = std::strpbrk(argument, "?#")) *local_uri += suffix;
    return local_uri;
}

static constexpr const char* browser_types[] = {
    "x-scheme-handler/http", "x-scheme-handler/https", "text/html", "application/xhtml+xml"
};

static GAppInfo*
installed_browser()
{
#if defined(FLATPAK_BUILD) && FLATPAK_BUILD
    // Host associations are managed outside the Flatpak sandbox.
    return nullptr;
#else
    g_autoptr(GDesktopAppInfo) info = g_desktop_app_info_new(APPLICATION_ID ".desktop");
    if (!info || !g_app_info_supports_uris(G_APP_INFO(info))) return nullptr;
    return G_APP_INFO(g_steal_pointer(&info));
#endif
}

BrowserStatus
browser_status()
{
    g_autoptr(GAppInfo) browser = installed_browser();
    if (!browser) return BrowserStatus::unavailable;
    for (const auto* type : browser_types) {
        g_autoptr(GAppInfo) handler = g_app_info_get_default_for_type(type, FALSE);
        if (!handler || !g_app_info_equal(browser, handler)) return BrowserStatus::other;
    }
    return BrowserStatus::current;
}

bool
set_default_browser(GError** error)
{
    g_autoptr(GAppInfo) browser = installed_browser();
    if (!browser) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, _("Orion’s desktop launcher is unavailable."));
        return false;
    }
    for (const auto* type : browser_types) {
        if (!g_app_info_set_as_default_for_type(browser, type, error)) return false;
    }
    return true;
}

} // namespace orion::desktop
