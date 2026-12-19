#include <core/profiles_db/profiles_db.h>
#include <core/profiles_db/migrations.h>
#include <common/src/strong_types.h>
#include <filesystem>
#include <common/src/file_system.h>
#include <common/src/run_loop.h>
#include <format>
#include <set>
#include <unordered_set>

namespace orion {

ProfilesDb::ProfilesDb(const char* app_id, PasswordStorage* password_storage)
    : m_db(Db::create())
    , m_extension_session_storage_db(Db::create())
    , m_password_storage(password_storage)
{
    m_app_id = app_id;
}

std::shared_ptr<ProfilesDb>
ProfilesDb::create(const char* app_id, PasswordStorage* password_storage)
{
    return std::shared_ptr<ProfilesDb>(new ProfilesDb(app_id, password_storage)); // the new operator is used to call the private constructor
}

void
ProfilesDb::set_password_storage(PasswordStorage* password_storage)
{
    m_password_storage = password_storage;
}

Error
ProfilesDb::open(const std::string& path)
{
    VERIFY(ensure_parent_directories(path));
    VERIFY(m_db->open(path));
    VERIFY(m_extension_session_storage_db->open(":memory:"));
    VERIFY(m_extension_session_storage_db->exec(R"(
        CREATE TABLE extension_storage_areas (
            extension_id TEXT NOT NULL,
            storage_id TEXT NOT NULL,
            key TEXT NOT NULL,
            value TEXT NOT NULL DEFAULT ''
        );
        CREATE UNIQUE INDEX idx_extension_storage_areas_extension_id_storage_id_key
            ON extension_storage_areas(extension_id, storage_id, key);
    )"));
    SUCCEED();
}

Error
ProfilesDb::migrate()
{
    DbMigrator migrator(m_db, profiles_db_migrations(), [this]{
        return fix_old_migrations(m_db);
    });
    VERIFY(fix_old_migrations(m_db));
    VERIFY(migrator.migrate_to_latest());

    // Db::open sets temp_store=MEMORY. Use the migrated schema without storing
    // private URLs and paths in the profile database or its write-ahead log.
    VERIFY(m_db->exec(R"(
        CREATE TEMP TABLE IF NOT EXISTS private_downloads AS SELECT * FROM downloads WHERE 0;
        CREATE UNIQUE INDEX IF NOT EXISTS temp.private_downloads_id ON private_downloads(id);

        CREATE TEMP TABLE IF NOT EXISTS private_tab_content (
            tab_id INTEGER PRIMARY KEY, name TEXT, icon_name TEXT, uri TEXT,
            session_state BLOB, snapshot_image BLOB, back_forward_list_index INTEGER,
            webkit_back_forward_list_index INTEGER, merged_back_forward_list_length INTEGER
        );
        CREATE TEMP TABLE IF NOT EXISTS private_tab_back_forward_list_entries (
            id INTEGER PRIMARY KEY, tab_id INTEGER, webkit_index INTEGER, uri TEXT,
            UNIQUE(tab_id, webkit_index)
        );
        CREATE TEMP TRIGGER IF NOT EXISTS discard_private_tab AFTER DELETE ON main.tabs
        BEGIN
            DELETE FROM private_tab_content WHERE tab_id = OLD.id;
            DELETE FROM private_tab_back_forward_list_entries WHERE tab_id = OLD.id;
        END;

        CREATE TEMP TABLE IF NOT EXISTS private_undo_positions (
            window_id INTEGER PRIMARY KEY, seq_num INTEGER NOT NULL
        );
        CREATE TEMP TABLE IF NOT EXISTS private_undo_redo_tab_steps (
            id INTEGER PRIMARY KEY, window_id INTEGER, seq_num INTEGER, UNIQUE(window_id, seq_num)
        );
        CREATE TEMP VIEW IF NOT EXISTS all_undo_redo_tab_steps AS
            SELECT * FROM main.undo_redo_tab_steps UNION ALL SELECT * FROM private_undo_redo_tab_steps;
        CREATE TEMP TRIGGER IF NOT EXISTS discard_private_steps AFTER DELETE ON main.windows
        BEGIN
            DELETE FROM private_undo_positions WHERE window_id = OLD.id;
            DELETE FROM private_undo_redo_tab_steps WHERE window_id = OLD.id;
        END;
        CREATE TEMP TABLE IF NOT EXISTS private_undo_redo_tabs AS SELECT * FROM undo_redo_tabs WHERE 0;
        CREATE UNIQUE INDEX IF NOT EXISTS temp.private_undo_id ON private_undo_redo_tabs(id);
        CREATE TEMP TABLE IF NOT EXISTS private_undo_redo_tab_back_forward_list_entries (
            id INTEGER PRIMARY KEY, undo_redo_tab_id INTEGER REFERENCES private_undo_redo_tabs(id) ON DELETE CASCADE,
            webkit_index INTEGER, uri TEXT
        );
        CREATE TEMP TRIGGER IF NOT EXISTS discard_private_undo AFTER DELETE ON private_undo_redo_tab_steps
        BEGIN
            DELETE FROM private_undo_redo_tabs WHERE undo_redo_step_id = OLD.id;
        END;
    )"));

    int64_t max_window_id = 0;
    int64_t max_tab_id = 0;
    VERIFY(m_db->query_integer(
        "SELECT COALESCE(MAX(id), 0) FROM windows;", {}, &max_window_id));
    VERIFY(m_db->query_integer(
        "SELECT COALESCE(MAX(id), 0) FROM tabs;", {}, &max_tab_id));
    m_max_window_id.store(max_window_id, std::memory_order_relaxed);
    m_max_tab_id.store(max_tab_id, std::memory_order_relaxed);

    SUCCEED();
}

Error
ProfilesDb::reset_private_windows(ProfileId profile_id, TabsChange* change)
{
    // Restore a single Start Page per private window. Allocate fresh IDs so
    // callbacks from a closed view cannot update a new session's tab.
    DbTx tx;
    VERIFY(tx.begin(m_db));
    std::vector<int64_t> window_ids;
    DbStmt windows;
    VERIFY(m_db->query("SELECT id FROM windows WHERE is_private AND (?1 = 0 OR profile_id = ?1);",
                       {profile_id.value}, &windows));
    while (windows.next()) window_ids.push_back(windows.integer("id"));
    VERIFY(windows.error());

    for (const auto window : window_ids) {
        const auto start_page = allocate_tab_id();
        VERIFY(m_db->exec("DELETE FROM undo_redo_tab_steps WHERE window_id = ?;", {window}));
        VERIFY(m_db->exec("DELETE FROM temp.private_undo_redo_tab_steps WHERE window_id = ?;", {window}));
        VERIFY(m_db->exec("DELETE FROM temp.private_undo_positions WHERE window_id = ?;", {window}));
        DbStmt removed;
        VERIFY(m_db->query("DELETE FROM tabs WHERE window_id = ? RETURNING id;", {window}, &removed));
        while (removed.next()) {
            if (change) change->deleted.emplace_back(removed.integer("id"));
        }
        VERIFY(removed.error());
        VERIFY(m_db->exec("INSERT INTO tabs (id, window_id, uri) VALUES (?, ?, 'orion://newtab/');",
                          {start_page.value, window}));
        VERIFY(m_db->exec(R"(
            UPDATE windows SET selected_tab_id = ?, prev_selected_tab_id = 0,
                num_tabs = 1, undo_redo_tab_step_seq_num = 0 WHERE id = ?;
        )", {start_page.value, window}));
    }
    VERIFY(tx.commit());
    SUCCEED();
}

WindowId
ProfilesDb::allocate_window_id()
{
    return WindowId(m_max_window_id.fetch_add(1, std::memory_order_relaxed) + 1);
}

TabId
ProfilesDb::allocate_tab_id()
{
    return TabId(m_max_tab_id.fetch_add(1, std::memory_order_relaxed) + 1);
}

void
ProfilesDb::track_window_id(WindowId window_id)
{
    int64_t current = m_max_window_id.load(std::memory_order_relaxed);
    while (current < window_id.value
        && !m_max_window_id.compare_exchange_weak(
            current, window_id.value, std::memory_order_relaxed)) {}
}

void
ProfilesDb::track_tab_id(TabId tab_id)
{
    int64_t current = m_max_tab_id.load(std::memory_order_relaxed);
    while (current < tab_id.value
        && !m_max_tab_id.compare_exchange_weak(
            current, tab_id.value, std::memory_order_relaxed)) {}
}

Error
ProfilesDb::fix_old_migrations(std::shared_ptr<Db> db)
{
    bool exists;
    VERIFY(db->table_exists("migrations", &exists));
    
    if (!exists) {
        SUCCEED();
    }
    
    // fix duplicate migration UUID
    VERIFY(db->exec(R"(
        UPDATE migrations
            SET id = '0005.6af1a126-a3b2-44bb-8f2c-e2122efabb54'
            WHERE id = '0005.cc844aa7-3e18-4447-be31-791587873bc6';
    )"));

    // Favicon migration was renumbered from 0066 to 0070 when develop was
    // merged (migrations 0066-0069 were inserted before it).
    VERIFY(db->exec(R"(
        UPDATE migrations
            SET id = '0070.d7f8a9b0-1c2d-3e4f-5a6b-7c8d9e0f1a2b'
            WHERE id = '0066.d7f8a9b0-1c2d-3e4f-5a6b-7c8d9e0f1a2b';
    )"));

    SUCCEED();
}

//-------------------------------------------------------------------------
// Database
//-------------------------------------------------------------------------

Error
ProfilesDb::begin(DbTx* tx, int* result_code)
{
    return m_db->begin(tx, result_code);
}

bool
ProfilesDb::in_transaction() const
{
    return m_db->in_transaction();
}

} // namespace orion
