#pragma once

#include <core/db/db.h>
#include <core/dto/tab_dto.h>

namespace orion {

// Keep tab IDs, hierarchy and selection usable by the existing window queries.
// Never bind page content to a persistent write, even within a transaction:
// SQLite can spill pages to the WAL before commit. Also used by live checkpoints.
inline Error
store_private_tab_content(Db& db, TabId id, auto& tab)
{
    VERIFY(db.exec(R"(
        INSERT OR REPLACE INTO temp.private_tab_content
            (tab_id, name, icon_name, uri, session_state, snapshot_image, back_forward_list_index,
             webkit_back_forward_list_index, merged_back_forward_list_length)
        VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?);
    )", {id.value, tab.name, tab.icon_name, tab.uri, tab.session_state, tab.snapshot_image,
         tab.back_forward_list_index, tab.webkit_back_forward_list_index, tab.merged_back_forward_list_length}));

    tab.name.clear();
    tab.icon_name.clear();
    tab.uri = "orion://newtab/";
    tab.session_state.clear();
    tab.snapshot_image.clear();
    tab.back_forward_list_index = 0;
    tab.webkit_back_forward_list_index = 0;
    tab.merged_back_forward_list_length = 0;
    SUCCEED();
}

} // namespace orion
