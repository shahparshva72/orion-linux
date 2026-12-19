#include <core/profiles_db/profiles_db.h>
#include <format>

namespace orion {
    
//-------------------------------------------------------------------------
// Tab back-forward list entries
//-------------------------------------------------------------------------

static Error
history_table(Db& db, TabId tab_id, const char** table)
{
    bool is_private = false;
    VERIFY(db.query_bool(R"(
        SELECT w.is_private FROM tabs t JOIN windows w ON w.id = t.window_id WHERE t.id = ?;
    )", {tab_id.value}, &is_private));
    *table = is_private ? "temp.private_tab_back_forward_list_entries" : "tab_back_forward_list_entries";
    SUCCEED();
}

Error
ProfilesDb::get_tab_back_forward_list_entries(TabId tab_id, std::vector<TabBackForwardListEntryDto>* entries)
{
    if (tab_id == TabId(0)) {
        RAISE(ErrorCode::argument, "tab_id is not set");
    }

    const char* table;
    VERIFY(history_table(*m_db, tab_id, &table));
    std::string sql = std::format(R"(
        SELECT id, tab_id, webkit_index, uri
        FROM {}
        WHERE tab_id = ?1
        ORDER BY webkit_index;
    )", table);

    DbStmt stmt;
    VERIFY(m_db->query(sql, {tab_id.value}, &stmt));

    while (stmt.next()) {
        TabBackForwardListEntryDto entry{};
        entry.id = TabBackForwardListEntryId(stmt.integer("id"));
        entry.tab_id = TabId(stmt.integer("tab_id"));
        entry.webkit_index = stmt.integer("webkit_index");
        entry.uri = stmt.text("uri");
        entries->emplace_back(entry);
    }
    VERIFY(stmt.error());

    SUCCEED();
}

Error
ProfilesDb::create_tab_back_forward_list_entry(
    CreateTabBackForwardListEntryQuery query, TabBackForwardListEntryDto* entry,
    TabBackForwardListEntriesChange* change)
{
    if (query.tab_id == TabId(0)) {
        RAISE(ErrorCode::argument, "tab_id is not set");
    }

    const char* table;
    VERIFY(history_table(*m_db, query.tab_id, &table));
    {
        // Check if an entry with the same tab_id and webkit_index already exists
        std::string sql = std::format(R"(
            SELECT COUNT(*) as count
            FROM {}
            WHERE tab_id = ?1 AND webkit_index = ?2;
        )", table);

        int64_t count = 0;
        VERIFY(m_db->query_integer(sql, {
            query.tab_id.value,
            query.webkit_index,
        }, &count));

        if (count > 0) {
            log_verbose("create_tab_back_forward_list_entry: entry already exists for tab_id=%ld webkit_index=%d"
                ", nothing to do", query.tab_id.value, query.webkit_index);
            SUCCEED();    
        }
    }

    std::string sql = std::format(R"(
        INSERT INTO {} (
            tab_id, webkit_index, uri
        ) VALUES ({})
        RETURNING id;
    )", table, Db::make_placeholders(3));

    DbStmt stmt;
    VERIFY(m_db->query(sql, {
        query.tab_id.value,
        query.webkit_index,
        query.uri,
    }, &stmt));

    bool has_row = stmt.next();
    VERIFY(stmt.error());
    RAISE_CHECK(has_row);

    TabBackForwardListEntryDto new_entry{};
    new_entry.id = TabBackForwardListEntryId(stmt.integer("id"));
    new_entry.tab_id = query.tab_id;
    new_entry.webkit_index = query.webkit_index;
    new_entry.uri = query.uri;
    if (change) {
        change->created.push_back(new_entry);
    }

    if (entry) {
        *entry = new_entry;
    }
    SUCCEED();
}

Error
ProfilesDb::delete_tab_back_forward_list_entries(
    DeleteTabBackForwardListEntriesQuery query, TabBackForwardListEntriesChange* change)
{
    if (query.tab_id == TabId(0)) {
        RAISE(ErrorCode::argument, "tab_id is not set");
    }

    const char* table;
    VERIFY(history_table(*m_db, query.tab_id, &table));
    std::string sql = std::format(R"(
        DELETE FROM {}
        WHERE tab_id = ?1 AND webkit_index >= ?2
        RETURNING id, tab_id, webkit_index, uri;
    )", table);

    std::vector<DbVariant> args = {
        query.tab_id.value,
        query.start_webkit_index,
    };

    DbStmt stmt;
    VERIFY(m_db->query(sql, args, &stmt));

    while (stmt.next()) {
        TabBackForwardListEntryDto entry{};
        entry.id = TabBackForwardListEntryId(stmt.integer("id"));
        entry.tab_id = TabId(stmt.integer("tab_id"));
        entry.webkit_index = stmt.integer("webkit_index");
        entry.uri = stmt.text("uri");

        if (change) {
            change->deleted.push_back(entry);
        }
    }
    VERIFY(stmt.error());
    SUCCEED();
}

} // namespace orion