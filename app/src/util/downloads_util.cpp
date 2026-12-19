#include "downloads_util.h"

#include <common/src/log.h>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <gio/gio.h>
#include <glib.h>
#include <string>
#include <sys/stat.h>

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <common/src/time_util.h>
#include <common/src/uri.h>
#include <core/settings.h>
#include <libsoup/soup.h>

#include "app.h"
#include "ref_util.h"
#endif

namespace orion {

std::string
download_file_identity(const std::filesystem::path& path, int64_t size)
{
    // A rename preserves these attributes. Reject links, replacements and edits.
    struct stat info{};
    if (lstat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size != size)
        return {};
    return std::format("{}:{}:{}:{}", info.st_dev, info.st_ino, info.st_mtim.tv_sec, info.st_mtim.tv_nsec);
}

bool
trash_download_file(const DownloadDto& row)
{
    if (row.operation_state != DownloadOperationState::finished || row.file_identity.empty())
        return false;
    const std::filesystem::path folder = row.path;
    const std::filesystem::path name = row.name;
    if (!folder.is_absolute() || !name.has_filename() || name.has_parent_path() || name == "." || name == "..")
        return false;

    const auto path = folder / name;
    // The user may have edited or replaced the file while confirming.
    if (download_file_identity(path, row.current_size) != row.file_identity) return false;
    g_autoptr(GFile) file = g_file_new_for_path(path.c_str());
    g_autoptr(GError) error = nullptr;
    if (g_file_trash(file, nullptr, &error)) return true;
    log_error("Could not move download to Trash: %s", error->message);
    return false;
}

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT

namespace {

struct DownloadContext {
    DownloadId id{0};
    ProfileId profile_id{0};
    bool is_private = false;
    std::filesystem::path folder;
    std::string filename;
    int64_t expected_size = 0;
    guint progress_timer = 0;
    DownloadOperationState result = DownloadOperationState::finished;
    GCancellable* cancellable = g_cancellable_new();

    ~DownloadContext()
    {
        g_clear_handle_id(&progress_timer, g_source_remove);
        g_object_unref(cancellable);
    }
};

static DownloadContext*
context_for(WebKitDownload* download)
{
    return static_cast<DownloadContext*>(g_object_get_data(G_OBJECT(download), "orion-download"));
}

static OrionApp*
running_app()
{
    auto* app = ORION_APP(g_application_get_default());
    return app && orion_app_is_running(app) && !orion_app_is_quitting(app) ? app : nullptr;
}

static void
update_download(const UpdateDownloadQuery& query)
{
    global_core_api->update_downloads({query}, [](Error err) { VERIFY_LOG(err); });
}

static void
complete_download(const UpdateDownloadQuery& query)
{
    // Keep the ID busy through publication and the final database write.
    global_core_api->update_downloads({query}, [id = query.id](Error err) {
        if (auto* app = running_app())
            orion_app_set_download(app, id, nullptr);
        VERIFY_LOG(err);
    });
}

static void
on_received_data(WebKitDownload* download, guint64, DownloadContext* context)
{
    if (context->progress_timer) return;
    context->progress_timer = g_timeout_add_once(400, [](gpointer data) {
        auto* download = WEBKIT_DOWNLOAD(data);
        auto* context = context_for(download);
        context->progress_timer = 0;
        if (!running_app()) return;

        UpdateDownloadQuery query{};
        query.id = context->id;
        query.update_current_size = true;
        query.current_size = webkit_download_get_received_data_length(download);
        update_download(query);
    }, download);
}

static CreateDownloadQuery
download_query(WebKitDownload* download, const DownloadContext& context)
{
    CreateDownloadQuery query{};
    query.profile_id = context.profile_id;
    query.is_private = context.is_private;
    query.timestamp = tm::unix_time_utc64_now();
    if (auto* request = webkit_download_get_request(download)) {
        if (const char* uri = webkit_uri_request_get_uri(request)) query.origin_uri = uri;
        query.is_get = g_strcmp0(webkit_uri_request_get_http_method(request), "GET") == 0;
    }
    return query;
}

static void
on_failed(WebKitDownload* download, GError* error, DownloadContext* context)
{
    if (g_error_matches(error, WEBKIT_DOWNLOAD_ERROR, WEBKIT_DOWNLOAD_ERROR_DESTINATION))
        context->folder.clear();
    // A rejected HTTP response or invalid folder also cancels the WebKit transfer.
    if (context->result == DownloadOperationState::failed) return;
    context->result = g_error_matches(error, WEBKIT_DOWNLOAD_ERROR, WEBKIT_DOWNLOAD_ERROR_CANCELLED_BY_USER)
        ? DownloadOperationState::cancelled : DownloadOperationState::failed;

    // Download Link to Disk can fail before WebKit asks for a destination.
    // A retry already has an ID, and a response means row creation has begun.
    if (context->result != DownloadOperationState::failed || context->id.value ||
        webkit_download_get_response(download) || g_cancellable_is_cancelled(context->cancellable) ||
        !running_app())
        return;

    auto query = download_query(download, *context);
    query.name = std::filesystem::path(Uri::parse_strict(query.origin_uri.c_str()).path()).filename();
    if (query.name.empty() || query.name == "." || query.name == "..") query.name = "download";
    query.icon_string = "application-x-generic";
    query.operation_state = DownloadOperationState::failed;
    global_core_api->create_download(query, [](CreateDownloadReply reply) { VERIFY_LOG(reply.err); });
}

static int64_t
expected_size(WebKitURIResponse* response)
{
    // WebKit counts decoded bytes, whereas Content-Length counts encoded bytes.
    if (auto* headers = webkit_uri_response_get_http_headers(response)) {
        auto* encoding = soup_message_headers_get_one(headers, "Content-Encoding");
        if (encoding && g_ascii_strcasecmp(encoding, "identity") != 0)
            return 0;
    }
    return webkit_uri_response_get_content_length(response);
}

// The WebKit destination and its .wkdownload sidecar are private to the
// transfer. Claim the visible name only once the bytes are complete, even
// when another application creates that file during the download.
static std::string
publish_download(const std::filesystem::path& source, const std::string& filename)
{
    // Insert suffixes before compound extensions, ignoring a leading dot.
    auto dot = filename.find('.', 1);
    auto suffix_pos = dot == std::string::npos ? filename.size() : dot;
    for (unsigned attempt = 0; attempt < 99; ++attempt) {
        auto name = filename;
        if (attempt)
            name.insert(suffix_pos, std::format("({})", attempt));
        auto target = source.parent_path() / name;
        if (renameat2(AT_FDCWD, source.c_str(), AT_FDCWD, target.c_str(), RENAME_NOREPLACE) == 0)
            return name;
        if (errno != EEXIST) break;
    }
    // Exhausted suffixes or an invalid suggested name must not cost the
    // user a completed, potentially single-use download.
    g_autofree char* uuid = g_uuid_string_random();
    auto fallback = source.parent_path() / std::format("download-{}", uuid);
    fallback += std::filesystem::path(filename).extension();
    if (renameat2(AT_FDCWD, source.c_str(), AT_FDCWD, fallback.c_str(), RENAME_NOREPLACE) == 0)
        return fallback.filename();

    // If the directory no longer permits renames, expose the actual file
    // in Downloads so it can still be opened or recovered.
    log_error("Could not rename completed download: %s", g_strerror(errno));
    return source.filename();
}

static void
finish_file(const std::filesystem::path& source, const std::string& name, UpdateDownloadQuery query)
{
    // WebKit can signal success when a server closes a response early.
    auto identity = download_file_identity(source, query.current_size);
    if (identity.empty() || (query.total_size && query.current_size != query.total_size)) {
        std::error_code error;
        std::filesystem::remove(source, error);
        query.operation_state = DownloadOperationState::failed;
    } else {
        query.name = publish_download(source, name);
        query.update_name = true;
        query.file_identity = std::move(identity);
        query.update_total_size = true;
        query.total_size = query.current_size;
    }
    global_core_api->async([query] { complete_download(query); });
}

static void
on_finished(WebKitDownload* download, DownloadContext* context)
{
    // WebKit emits finished after failed, too. Commit the final state and byte
    // counts together, with no delayed progress update left to hit a reused ID.
    g_clear_handle_id(&context->progress_timer, g_source_remove);
    g_cancellable_cancel(context->cancellable);
    if (!running_app() || !context->id.value) return;

    UpdateDownloadQuery query{};
    query.id = context->id;
    query.update_operation_state = true;
    query.operation_state = context->result;
    query.update_current_size = true;
    query.current_size = webkit_download_get_received_data_length(download);
    const char* destination = webkit_download_get_destination(download);
    if (context->result == DownloadOperationState::finished && destination) {
        query.total_size = context->expected_size;
        global_core_api->async_disk([source = std::filesystem::path(destination), name = context->filename, query] {
            finish_file(source, name, query);
        });
    } else {
        // A retry after a destination failure should use the corrected settings.
        query.update_path = context->folder.empty();
        if (query.operation_state == DownloadOperationState::finished)
            query.operation_state = DownloadOperationState::failed;
        complete_download(query);
    }
}

static DownloadContext*
track_download(WebKitDownload* download)
{
    auto* context = context_for(download);
    if (context) return context;

    context = new DownloadContext;
    g_object_set_data_full(G_OBJECT(download), "orion-download", context,
        [](gpointer data) { delete static_cast<DownloadContext*>(data); });
    g_signal_connect(download, "received-data", G_CALLBACK(on_received_data), context);
    g_signal_connect(download, "failed", G_CALLBACK(on_failed), context);
    g_signal_connect(download, "finished", G_CALLBACK(on_finished), context);
    return context;
}

static void
fail_download(WebKitDownload* download)
{
    context_for(download)->result = DownloadOperationState::failed;
    webkit_download_cancel(download);
}

static void
begin_transfer(WebKitDownload* download)
{
    auto* context = context_for(download);
    if (!context->folder.is_absolute()) {
        context->folder.clear();
        fail_download(download);
        return;
    }

    UpdateDownloadQuery query{};
    query.id = context->id;
    query.update_path = true;
    query.path = context->folder;
    update_download(query);

    g_autofree char* uuid = g_uuid_string_random();
    auto staging_path = context->folder / std::format(".orion-{}.part", uuid);
    webkit_download_set_allow_overwrite(download, FALSE);
    webkit_download_set_destination(download, staging_path.c_str());
}

static void
on_folder_selected(GObject* dialog, GAsyncResult* result, gpointer user_data)
{
    g_autoptr(WebKitDownload) download = WEBKIT_DOWNLOAD(user_data);
    auto* context = context_for(download);
    g_autoptr(GError) error = nullptr;
    g_autoptr(GFile) folder = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(dialog), result, &error);
    if (!running_app() || g_cancellable_is_cancelled(context->cancellable)) return;
    if (g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED)) {
        webkit_download_cancel(download);
        return;
    }
    g_autofree char* path = folder ? g_file_get_path(folder) : nullptr;
    if (!path) {
        fail_download(download);
        return;
    }
    context->folder = path;
    begin_transfer(download);
}

static void
choose_folder(WebKitDownload* download, ProfileId profile_id)
{
    using Location = settings::FileDownloadLocation;
    gtk::WeakRefWrapper weak(download);
    global_core_api->get_setting(profile_id, settings::general::file_download_location,
    [weak, profile_id](GetSettingReply<Location> reply) {
        auto ref = weak.lock();
        if (!ref || !running_app()) return;
        auto* download = WEBKIT_DOWNLOAD(ref.get());
        auto* context = context_for(download);
        if (g_cancellable_is_cancelled(context->cancellable)) return;
        if (reply.err) {
            fail_download(download);
            return;
        }
        auto location = reply.value == Location::not_set ? reply.default_value : reply.value;
        if (location == Location::downloads) {
            const char* path = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
            if (path) context->folder = path;
            begin_transfer(download);
            return;
        }

        global_core_api->get_setting(profile_id, settings::general::file_download_custom_path,
        [weak, location](GetSettingReply<std::string> reply) {
            auto ref = weak.lock();
            auto* app = running_app();
            if (!ref || !app) return;
            auto* download = WEBKIT_DOWNLOAD(ref.get());
            auto* context = context_for(download);
            if (g_cancellable_is_cancelled(context->cancellable)) return;
            if (reply.err) {
                fail_download(download);
                return;
            }
            if (location == Location::custom_path) {
                context->folder = reply.value;
                begin_transfer(download);
                return;
            }
            g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
            if (g_path_is_absolute(reply.value.c_str())) {
                g_autoptr(GFile) initial = g_file_new_for_path(reply.value.c_str());
                gtk_file_dialog_set_initial_folder(dialog, initial);
            }
            gtk_file_dialog_select_folder(dialog, gtk_application_get_active_window(GTK_APPLICATION(app)),
                context->cancellable, on_folder_selected, g_object_ref(download));
        });
    });
}

static void
select_destination(WebKitDownload* download, ProfileId profile_id)
{
    auto* context = context_for(download);
    auto* response = webkit_download_get_response(download);
    if (!response || webkit_uri_response_get_status_code(response) >= 400) {
        fail_download(download);
        return;
    }
    if (context->folder.empty())
        choose_folder(download, profile_id);
    else
        begin_transfer(download);
}

static gboolean
on_decide_destination(WebKitDownload* download, const gchar* suggested, DownloadContext* context)
{
    if (g_cancellable_is_cancelled(context->cancellable)) return TRUE;
    auto* response = webkit_download_get_response(download);
    if (!running_app() || !response) {
        fail_download(download);
        return TRUE;
    }

    if (context->filename.empty() && suggested)
        context->filename = std::filesystem::path(suggested).filename();
    if (context->filename.empty() || context->filename == "." || context->filename == "..")
        context->filename = "download";

    context->expected_size = expected_size(response);
    if (context->id.value) {
        // Restarting keeps the existing row, even if the server suggests a new name.
        UpdateDownloadQuery query{};
        query.id = context->id;
        query.update_total_size = true;
        query.total_size = context->expected_size;
        update_download(query);
        select_destination(download, context->profile_id);
        return TRUE;
    }

    auto query = download_query(download, *context);
    query.name = context->filename;
    query.total_size = context->expected_size;
    query.operation_state = DownloadOperationState::downloading;
    // A redirected download may have a short-lived response URL. Direct
    // downloads retain the original request. Converted navigations need
    // the request from the matching, uncommitted main resource.
    auto* view = webkit_download_get_web_view(download);
    auto* resource = view ? webkit_web_view_get_main_resource(view) : nullptr;
    if (resource && query.origin_uri == webkit_web_resource_get_uri(resource) &&
        query.origin_uri == webkit_uri_response_get_uri(response)) {
        g_autoptr(WebKitURIRequest) original = static_cast<WebKitURIRequest*>(
            g_object_steal_data(G_OBJECT(resource), main_resource_request_key));
        if (original) {
            query.origin_uri = webkit_uri_request_get_uri(original);
            query.is_get = query.is_get && g_strcmp0(webkit_uri_request_get_http_method(original), "GET") == 0;
        }
    }
    if (const char* mime = webkit_uri_response_get_mime_type(response)) {
        g_autoptr(GIcon) icon = g_content_type_get_icon(mime);
        g_autofree char* name = g_icon_to_string(icon);
        if (name) query.icon_string = name;
    }

    gtk::WeakRefWrapper weak(download);
    global_core_api->create_download(query, [weak, profile_id = query.profile_id](CreateDownloadReply reply) {
        auto ref = weak.lock();
        auto* app = running_app();
        if (!app) return;
        if (reply.err) {
            if (ref) webkit_download_cancel(WEBKIT_DOWNLOAD(ref.get()));
            LOG_ERROR(reply.err);
            return;
        }
        auto* download = ref ? WEBKIT_DOWNLOAD(ref.get()) : nullptr;
        if (!download || g_cancellable_is_cancelled(context_for(download)->cancellable)) {
            UpdateDownloadQuery failed{};
            failed.id = reply.id;
            failed.update_operation_state = true;
            failed.operation_state = DownloadOperationState::failed;
            update_download(failed);
            return;
        }

        context_for(download)->id = reply.id;
        orion_app_set_download(app, reply.id, download);
        select_destination(download, profile_id);
    });
    return TRUE;
}

// The session may outlive its last window. Keep its cancellation signal
// available even to a late download-started notification.
static GCancellable*
private_session_end(WebKitNetworkSession* session)
{
    auto* end = static_cast<GCancellable*>(g_object_get_data(G_OBJECT(session), "orion-private-downloads"));
    if (!end) {
        end = g_cancellable_new();
        g_object_set_data_full(G_OBJECT(session), "orion-private-downloads", end, g_object_unref);
    }
    return end;
}

static void
cancel_private_download(GCancellable*, WebKitDownload* download)
{
    // Prevent a pending destination callback from creating a new row after
    // the old session's rows are gone. WebKit may acknowledge Stop later.
    auto* context = context_for(download);
    if (g_cancellable_is_cancelled(context->cancellable)) return;
    g_cancellable_cancel(context->cancellable);
    webkit_download_cancel(download);
}

} // namespace

void
end_private_downloads(WebKitNetworkSession* session)
{
    if (session && webkit_network_session_is_ephemeral(session))
        g_cancellable_cancel(private_session_end(session));
}

void
on_download_started(WebKitNetworkSession* session, WebKitDownload* download, ProfileId* profile_id)
{
    // Keep the original response, including for one-use links and form submissions.
    auto* context = track_download(download);
    context->profile_id = *profile_id;
    context->is_private = webkit_network_session_is_ephemeral(session);
    if (context->is_private) {
        auto* end = private_session_end(session);
        if (g_cancellable_is_cancelled(end)) {
            cancel_private_download(end, download);
            return;
        }
        g_signal_connect_object(end, "cancelled", G_CALLBACK(cancel_private_download), download, G_CONNECT_DEFAULT);
    }
    g_signal_connect(download, "decide-destination", G_CALLBACK(on_decide_destination), context);
}

void
stop_download(WebKitDownload* download, ProfileId profile_id)
{
    if (context_for(download)->profile_id == profile_id)
        webkit_download_cancel(download);
}

void
restart_download(WebKitNetworkSession* session, ProfileId profile_id, DownloadId id)
{
    auto* app = running_app();
    if (!app || orion_app_get_download(app, id)) return;
    if (is_private_download(id) != bool(webkit_network_session_is_ephemeral(session))) return;

    gtk::WeakRefWrapper weak(session);
    global_core_api->begin_download_restart(profile_id, id, [weak](GetDownloadsReply reply) {
        VERIFY_LOG(reply.err);
        auto* app = running_app();
        if (!app || reply.downloads.empty()) return;

        const auto& row = reply.downloads.front();
        auto ref = weak.lock();
        if (ref && is_private_download(row.id) &&
            g_cancellable_is_cancelled(private_session_end(WEBKIT_NETWORK_SESSION(ref.get()))))
            return; // The session's rows are being discarded.
        g_autoptr(WebKitDownload) download = ref
            ? webkit_network_session_download_uri(WEBKIT_NETWORK_SESSION(ref.get()), row.origin_uri.c_str())
            : nullptr;
        if (!download) {
            UpdateDownloadQuery failed{};
            failed.id = row.id;
            failed.update_operation_state = true;
            failed.operation_state = DownloadOperationState::failed;
            complete_download(failed);
            return;
        }
        auto* context = track_download(download);
        context->id = row.id;
        context->profile_id = row.profile_id;
        // Before a destination was chosen the row may only have a URL label.
        if (!row.path.empty())
            context->filename = std::filesystem::path(row.name).filename();
        context->folder = row.path;
        orion_app_set_download(app, row.id, download);
    });
}

#endif

} // namespace orion