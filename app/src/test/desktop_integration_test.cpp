#include "util/desktop_integration.h"

#include <gio/gdesktopappinfo.h>
#include <glib/gstdio.h>

using namespace orion::desktop;

static void
test_launch_uris()
{
    g_assert_true(launch_uri("HTTPS://example.org/a%2Fb?q=a+b#x") == "https://example.org/a%2Fb?q=a+b#x");
    g_assert_true(launch_uri("http://[::1]:8000/") == "http://[::1]:8000/");
    g_assert_false(launch_uri(nullptr).has_value());
    for (const auto* invalid : {"", "https://", "https:example.org", "https://example.org/%ZZ",
                                "https://ex ample.org", "https://%20example.org", "https://host\\example.org",
                                "file://remote/doc.html", "file:relative", "javascript:alert(1)",
                                "data:text/html,example", "orion://newtab/", "missing.html", ".", "file:///"}) {
        g_assert_false(launch_uri(invalid).has_value());
    }
}

static void
test_local_files()
{
    g_autofree char* cwd = g_get_current_dir();
    g_assert_cmpint(g_mkdir_with_parents(g_get_home_dir(), 0700), ==, 0);
    g_assert_cmpint(g_chdir(g_get_home_dir()), ==, 0);
    g_assert_true(g_file_set_contents("a #b.html", "test", -1, nullptr));
    auto uri = launch_uri("a #b.html");
    g_assert_cmpint(g_chdir(cwd), ==, 0);
    g_assert_true(uri.has_value());
    g_assert_true(uri->starts_with("file:///"));
    g_assert_true(uri->ends_with("/a%20%23b.html"));
    g_autofree char* absolute = g_build_filename(g_get_home_dir(), "a #b.html", nullptr);
    g_assert_true(launch_uri(absolute) == uri);
    auto page = *uri + "?search=x%2Fy#toc";
    g_assert_true(launch_uri(page.c_str()) == page);
    auto localhost = "file://localhost" + page.substr(7);
    g_assert_true(launch_uri(localhost.c_str()) == page);
    g_assert_cmpint(g_remove(absolute), ==, 0);
    g_assert_false(launch_uri(page.c_str()).has_value());
}

static void
test_default_browser()
{
    // Exercise the shipped field codes and handler list in an isolated XDG tree.
    g_autofree char* contents = nullptr;
    g_assert_true(g_file_get_contents("cmake/app.desktop.in", &contents, nullptr, nullptr));
    g_autoptr(GString) entry = g_string_new(contents);
    g_string_replace(entry, "${APPLICATION_COMMAND}", "true", 0);
    g_string_replace(entry, "${APPLICATION_ID}", APPLICATION_ID, 0);
    g_string_replace(entry, "${APPLICATION_NAME}", "Orion Test", 0);
    g_string_replace(entry, "${APPLICATION_SUMMARY}", "Test browser", 0);
    g_autofree char* dir = g_build_filename(g_get_user_data_dir(), "applications", nullptr);
    g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);
    g_autofree char* path = g_build_filename(dir, APPLICATION_ID ".desktop", nullptr);
    g_assert_true(g_file_set_contents(path, entry->str, -1, nullptr));
    g_autoptr(GDesktopAppInfo) browser = g_desktop_app_info_new(APPLICATION_ID ".desktop");
    g_assert_nonnull(browser);
    g_assert_cmpstr(g_app_info_get_commandline(G_APP_INFO(browser)), ==, "true %U");
    g_autoptr(GError) error = nullptr;
#if defined(FLATPAK_BUILD) && FLATPAK_BUILD
    // An exported launcher does not give a sandbox permission to set host defaults.
    g_assert_true(browser_status() == BrowserStatus::unavailable);
    g_assert_false(set_default_browser(&error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
#else
    g_assert_true(browser_status() == BrowserStatus::other);
    g_assert_true(set_default_browser(&error));
    g_assert_no_error(error);
    g_assert_true(browser_status() == BrowserStatus::current);
    for (const auto* type : {"x-scheme-handler/http", "x-scheme-handler/https", "text/html", "application/xhtml+xml"}) {
        g_assert_true(g_strv_contains(g_app_info_get_supported_types(G_APP_INFO(browser)), type));
        g_autoptr(GAppInfo) handler = g_app_info_get_default_for_type(type, FALSE);
        g_assert_nonnull(handler);
        g_assert_true(g_app_info_equal(handler, G_APP_INFO(browser)));
    }
#endif
}

int
main(int argc, char** argv)
{
    g_test_init(&argc, &argv, G_TEST_OPTION_ISOLATE_DIRS, nullptr);
    g_test_add_func("/desktop/launch-uris", test_launch_uris);
    g_test_add_func("/desktop/local-files", test_local_files);
    g_test_add_func("/desktop/default-browser", test_default_browser);
    return g_test_run();
}
