#pragma once

#include <core/dto/download_dto.h>
#include <filesystem>

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
#include <webkit/webkit.h>
#endif

namespace orion {

// Run on the disk thread. An empty identity prevents moving the file to Trash.
std::string download_file_identity(const std::filesystem::path& path, int64_t size);
bool trash_download_file(const DownloadDto& row);

#if defined(ENABLE_WEBKIT) && ENABLE_WEBKIT
inline constexpr const char* main_resource_request_key = "orion-main-resource-request";

void on_download_started(WebKitNetworkSession* session, WebKitDownload* download, ProfileId* profile_id);
void end_private_downloads(WebKitNetworkSession* session);
void stop_download(WebKitDownload* download, ProfileId profile_id);
void restart_download(WebKitNetworkSession* session, ProfileId profile_id, DownloadId id);
#endif

} // namespace orion