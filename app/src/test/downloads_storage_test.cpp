#include "util/downloads_util.h"

#include <core/profiles_db/profiles_db.h>
#include <glib.h>
#include <fstream>

using namespace orion;
namespace fs = std::filesystem;

static void
check(Error err)
{
    if (err) g_error("%s", err.to_string().c_str());
}

static void
test_download_storage()
{
    const auto path = fs::path(g_get_home_dir()) / "profiles.db";
    auto profiles = ProfilesDb::create("download-test", nullptr);
    check(profiles->open(path));
    check(profiles->migrate());
    ProfileId profile;
    check(profiles->get_default_profile_id(&profile));

    CreateDownloadQuery transfer{
        .profile_id = profile,
        .operation_state = DownloadOperationState::downloading,
        .timestamp = UnixTimeUtc64(1),
        .origin_uri = "https://example.org/download",
        .is_get = true,
    };
    DownloadId active, stopping, finished, hidden;
    check(profiles->create_download(transfer, &active, nullptr));
    transfer.operation_state = DownloadOperationState::cancelling;
    check(profiles->create_download(transfer, &stopping, nullptr));
    transfer.operation_state = DownloadOperationState::finished;
    check(profiles->create_download(transfer, &finished, nullptr));
    transfer.is_private = true;
    transfer.origin_uri = "https://example.org/private";
    check(profiles->create_download(transfer, &hidden, nullptr));
    g_assert_true(is_private_download(hidden));

    DownloadsChange change;
    check(profiles->delete_downloads({.profile_id = profile, .older_than_timestamp = UnixTimeUtc64(2)},
                                     TxMode::use_tx, &change));
    g_assert_true(change.deleted == std::vector{finished});
    std::vector<DownloadId> regular, private_ids;
    check(profiles->get_download_ids({.profile_id = profile}, &regular));
    check(profiles->get_download_ids({.profile_id = profile, .is_private = true}, &private_ids));
    g_assert_cmpuint(regular.size(), ==, 2);
    g_assert_true(private_ids == std::vector{hidden});

    // A new private session must reject delayed operations from the last one.
    check(profiles->delete_downloads({.profile_id = profile, .is_private = true, .include_active = true},
                                     TxMode::use_tx, nullptr));
    DownloadId fresh;
    check(profiles->create_download(transfer, &fresh, nullptr));
    g_assert_true(hidden != fresh);
    profiles.reset();

    profiles = ProfilesDb::create("download-test", nullptr);
    check(profiles->open(path));
    check(profiles->migrate());
    check(profiles->reset_downloads_state());
    std::vector<DownloadDto> rows;
    check(profiles->get_downloads({active, stopping, finished, hidden, fresh}, &rows));
    g_assert_cmpuint(rows.size(), ==, 2);
    for (const auto& row : rows) {
        g_assert_true(row.id == active || row.id == stopping);
        g_assert_true(row.operation_state == (row.id == active ? DownloadOperationState::failed
                                                               : DownloadOperationState::cancelled));
        g_assert_true(row.can_restart());
    }
}

static void
test_private_tab_storage()
{
    const auto path = fs::path(g_get_home_dir()) / "profiles.db";
    auto profiles = ProfilesDb::create("download-test", nullptr);
    check(profiles->open(path));
    check(profiles->migrate());
    ProfileId profile;
    check(profiles->get_default_profile_id(&profile));
    WindowId window;
    check(profiles->create_window({.profile_id = profile, .is_tab_group = true, .is_private = true},
                                  &window, nullptr));
    const std::string marker = "private-page-marker";
    const std::string uri = "https://example.org/" + marker;
    const std::vector<uint8_t> data(marker.begin(), marker.end());
    TabId id;
    check(profiles->create_tab({.window_id = window, .uri = uri, .session_state = data,
                                .back_forward_list_index = 2, .webkit_back_forward_list_index = 1,
                                .merged_back_forward_list_length = 3, .snapshot_image = data},
                               &id, TxMode::use_tx, nullptr, nullptr));
    check(profiles->update_tab({.id = id, .name = marker, .update_name = true},
                               TxMode::use_tx, nullptr, nullptr));
    check(profiles->create_tab_back_forward_list_entry({.tab_id = id, .webkit_index = 1, .uri = uri},
                                                       nullptr, nullptr));
    std::vector<TabDto> rows;
    check(profiles->get_tabs({id}, &rows));
    g_assert_cmpuint(rows.size(), ==, 1);
    g_assert_true(rows.front().is_private && rows.front().uri == uri && rows.front().name == marker);
    g_assert_true(rows.front().session_state == data && rows.front().snapshot_image == data);

    WindowId regular;
    check(profiles->create_window({.profile_id = profile, .is_tab_group = true}, &regular, nullptr));
    bool allowed = true;
    check(profiles->can_move_tab({.tab_id = id, .target_window_id = regular}, &allowed));
    g_assert_false(allowed);
    ProfileId second;
    check(profiles->create_profile({.name = "Second"}, &second, nullptr, nullptr, nullptr, nullptr, nullptr));
    WindowId other;
    check(profiles->create_window({.profile_id = second, .is_tab_group = true, .is_private = true},
                                  &other, nullptr));
    check(profiles->can_move_tab({.tab_id = id, .target_window_id = other}, &allowed));
    g_assert_false(allowed);
    WindowId detached;
    check(profiles->create_window({.profile_id = profile, .is_tab_group = true, .is_private = true},
                                  &detached, nullptr));
    check(profiles->can_move_tab({.tab_id = id, .target_window_id = detached, .target_position = 0}, &allowed));
    g_assert_true(allowed);
    check(profiles->can_move_tab({.tab_id = id, .target_window_id = detached, .target_position = 0,
                                  .group_with_existing = true}, &allowed));
    g_assert_false(allowed);
    UnixTimeUtc64 created_at;
    check(profiles->create_snapshot(profile, TxMode::use_tx, &created_at));

    // The live model has a second write path, independent of update_tab.
    WindowsChange windows;
    TabsChange tabs;
    ProfilesChange changes;
    rows.front().uri += "/download";
    check(profiles->apply_window_tab_checkpoint(
        {.profile_id = profile, .tabs = {{.record = rows.front(), .properties = true}}},
        &windows, &tabs, &changes));
    g_assert_cmpuint(tabs.updated.size(), ==, 1);
    g_assert_true(tabs.updated.front().uri == rows.front().uri);

    // Undo Close Tab can recover private state until its window closes.
    check(profiles->create_undo_redo_tab_step({.window_id = window, .tab_ids = {id}},
                                               TxMode::use_tx, nullptr, &windows));
    int64_t persisted = 0;
    check(profiles->db()->query_integer(R"(
        SELECT undo_redo_tab_step_seq_num + (SELECT COUNT(*) FROM undo_redo_tab_steps WHERE window_id = ?1)
        FROM windows WHERE id = ?1;
    )", {window.value}, &persisted));
    g_assert_cmpint(persisted, ==, 0);
    check(profiles->delete_tabs({id}, TxMode::use_tx, nullptr, nullptr));
    TabBackForwardListEntriesChange history;
    check(profiles->change_undo_redo_tab_step({.window_id = window, .is_undo = true},
                                               TxMode::use_tx, &windows, &tabs, &history));
    g_assert_cmpuint(tabs.created.size(), ==, 1);
    g_assert_true(tabs.created.front().uri == rows.front().uri && tabs.created.front().session_state == data);
    g_assert_cmpint(tabs.created.front().back_forward_list_index, ==, 2);
    g_assert_cmpint(tabs.created.front().webkit_back_forward_list_index, ==, 1);
    g_assert_cmpint(tabs.created.front().merged_back_forward_list_length, ==, 3);
    g_assert_cmpuint(history.created.size(), ==, 1);
    g_assert_true(history.created.front().uri == uri);
    check(profiles->change_undo_redo_tab_step({.window_id = window, .is_undo = false},
                                               TxMode::use_tx, &windows, &tabs, &history));
    check(profiles->change_undo_redo_tab_step({.window_id = window, .is_undo = true},
                                               TxMode::use_tx, &windows, &tabs, &history));
    g_assert_cmpuint(tabs.created.size(), ==, 2);
    g_assert_true(tabs.created.back().uri == rows.front().uri);
    check(profiles->delete_windows({window}, TxMode::use_tx, &windows, &tabs, &changes));
    int64_t retained = 0;
    check(profiles->db()->query_integer(R"(
        SELECT (SELECT COUNT(*) FROM temp.private_tab_content)
             + (SELECT COUNT(*) FROM temp.private_tab_back_forward_list_entries)
             + (SELECT COUNT(*) FROM temp.private_undo_positions)
             + (SELECT COUNT(*) FROM temp.private_undo_redo_tab_steps)
             + (SELECT COUNT(*) FROM temp.private_undo_redo_tabs)
             + (SELECT COUNT(*) FROM temp.private_undo_redo_tab_back_forward_list_entries);
    )", {}, &retained));
    g_assert_cmpint(retained, ==, 0);
    for (const auto& file : fs::directory_iterator(path.parent_path())) {
        if (!file.path().filename().string().starts_with("profiles.db")) continue;
        std::ifstream stream(file.path(), std::ios::binary);
        g_assert_true(stream.good());
        const std::string bytes(std::istreambuf_iterator<char>{stream}, {});
        g_assert_true(bytes.find(marker) == std::string::npos);
    }
}

static void
test_private_window_restore()
{
    auto profiles = ProfilesDb::create("download-test", nullptr);
    const auto path = fs::path(g_get_home_dir()) / "profiles.db";
    check(profiles->open(path));
    check(profiles->migrate());
    ProfileId profile;
    check(profiles->get_default_profile_id(&profile));
    WindowId window;
    check(profiles->create_window({.profile_id = profile, .is_tab_group = true, .is_private = true},
                                  &window, nullptr));
    for (bool relaunch : {false, true}) {
        TabId id;
        check(profiles->create_tab({.window_id = window, .uri = "https://example.org/private"},
                                   &id, TxMode::use_tx, nullptr, nullptr));
        if (relaunch) {
            // Simulate an older browser that wrote private pages into its session.
            check(profiles->db()->exec("UPDATE tabs SET uri='https://example.org/legacy' WHERE id=?;", {id.value}));
            profiles.reset();
            profiles = ProfilesDb::create("download-test", nullptr);
            check(profiles->open(path));
            check(profiles->migrate());
            check(profiles->reset_private_windows(ProfileId(0)));
        } else {
            TabsChange change;
            check(profiles->reset_private_windows(profile, &change));
            g_assert_cmpuint(change.deleted.size(), ==, 1);
            g_assert_true(change.deleted.front() == id);
        }
        std::vector<TabId> ids;
        check(profiles->get_tab_ids({.window_id = window}, &ids));
        g_assert_cmpuint(ids.size(), ==, 1);
        g_assert_true(ids.front() != id);
        std::vector<TabDto> rows;
        check(profiles->get_tabs(ids, &rows));
        g_assert_cmpuint(rows.size(), ==, 1);
        g_assert_true(rows.front().is_private && rows.front().uri == "orion://newtab/");
        g_assert_true(rows.front().session_state.empty() && rows.front().snapshot_image.empty());
    }
}

static void
test_move_to_trash()
{
    const auto folder = fs::path(g_get_home_dir());
    fs::create_directories(folder);
    const auto saved = folder / "notes.txt";
    std::ofstream(saved) << "saved";
    DownloadDto row{
        .name = saved.filename(),
        .path = folder,
        .operation_state = DownloadOperationState::finished,
        .current_size = 5,
    };
    g_assert_false(trash_download_file(row)); // No file identity before the migration.
    row.file_identity = download_file_identity(saved, row.current_size);
    g_assert_false(row.file_identity.empty());
    for (auto state : {DownloadOperationState::downloading, DownloadOperationState::paused,
                       DownloadOperationState::failed, DownloadOperationState::cancelling,
                       DownloadOperationState::cancelled}) {
        row.operation_state = state;
        g_assert_false(trash_download_file(row));
    }
    row.operation_state = DownloadOperationState::finished;
    const auto original = folder / "original.txt";
    fs::rename(saved, original);
    g_assert_false(trash_download_file(row));
    fs::create_symlink(original, saved);
    g_assert_false(trash_download_file(row));
    fs::remove(saved);
    std::ofstream(saved) << "other";
    fs::last_write_time(saved, fs::last_write_time(original));
    g_assert_false(trash_download_file(row));
    fs::rename(saved, folder / "other.txt");
    fs::rename(original, saved);
    g_assert_true(trash_download_file(row));
    g_assert_false(fs::exists(saved));
    g_assert_true(fs::exists(folder / "other.txt"));
    g_assert_true(fs::exists(fs::path(g_get_user_data_dir()) / "Trash/files/notes.txt"));
}

int
main(int argc, char** argv)
{
    g_test_init(&argc, &argv, G_TEST_OPTION_ISOLATE_DIRS, nullptr);
    g_test_add_func("/downloads/storage", test_download_storage);
    g_test_add_func("/downloads/private-tabs", test_private_tab_storage);
    g_test_add_func("/downloads/private-window-restore", test_private_window_restore);
    g_test_add_func("/downloads/trash", test_move_to_trash);
    return g_test_run();
}
