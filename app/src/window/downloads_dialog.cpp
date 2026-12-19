#include <gtk/gtk.h>
#include <map>
#include <memory>

#include <common/src/defer.h>

#include "app.h"
#include "downloads_dialog.h"
#include "move_downloads_to_trash_dialog.h"
#include "main_window/main_window.h"
#include "data_item/downloads_item.h"
#include "util/downloads_util.h"
#include "columnview/downloads_item_widget.h"
//#include "scaled_container/popover_listview_container.h"

namespace {
    using TrashSelection = std::map<orion::DownloadId, std::string>;

    struct CppWrapper {
        orion::ObserverId downloads_observer;
        std::shared_ptr<TrashSelection> selected_for_trash;
    };
}

struct _DownloadsDialog
{
	AdwDialog parent;

    GtkListView* downloads_listview;
    AdwDialog* move_to_trash_dialog;
    GtkExpressionWatch* profile_id_watch;

    GtkWidget* clear_button;
    GtkWidget* move_to_trash_button;

    CppWrapper cpp_data;
};

G_DEFINE_TYPE(DownloadsDialog, downloads_dialog, ADW_TYPE_DIALOG)

enum {
    PROP_0,
    PROP_SHOW_LISTVIEW,
    N_PROPS,
};

static GParamSpec* obj_properties[N_PROPS];

AdwDialog*
downloads_dialog_new()
{
	return ADW_DIALOG(g_object_new(DOWNLOADS_DIALOG_TYPE, NULL));
}

static void
on_move_to_trash_button_clicked(GtkButton*, DownloadsDialog* self)
{
    // Exclude any transfer that finishes while the confirmation is open.
    auto selected = std::make_shared<TrashSelection>();
    auto* model = G_LIST_MODEL(gtk_list_view_get_model(self->downloads_listview));
    if (!model) return;
    const guint count = g_list_model_get_n_items(model);
    for (guint i = 0; i < count; ++i) {
        g_autoptr(DownloadsItem) item = APP_DOWNLOADS_ITEM(g_list_model_get_item(model, i));
        const auto& identity = downloads_item_get_file_identity(item);
        if (downloads_item_get_operation_state(item) == orion::DownloadOperationState::finished && !identity.empty())
            selected->emplace(downloads_item_get_id(item), identity);
    }
    if (selected->empty()) return;
    self->cpp_data.selected_for_trash = std::move(selected);
    adw_dialog_present(self->move_to_trash_dialog, GTK_WIDGET(self));
}

static void
on_context_menu_closed(GtkWidget* downloads_item_widget, gpointer user_data)
{
    // orion::log_verbose("context menu closed");
    // AdwDialog* self = ADW_DIALOG(gtk_widget_get_ancestor(downloads_item_widget, GTK_TYPE_DIALOG));
    // //gtk_popover_set_autohide(self, false);
    // //gtk_popover_popup(self);

    // auto* widget_weak = new orion::gtk::WeakRefWrapper(downloads_item_widget);
    // g_idle_add_once([](gpointer user_data)->void{
    //     auto* widget_weak = static_cast<orion::gtk::WeakRefWrapper*>(user_data);
    //     defer([widget_weak]{ delete widget_weak; });
    //     auto widget_strong = widget_weak->lock();
    //     if(widget_strong)
    //     {
    //         gtk_widget_grab_focus(GTK_WIDGET(widget_strong.get()));
    //     }
    // }, widget_weak);
    // gtk_widget_grab_focus(downloads_item_widget);
    // gtk_popover_set_autohide(self, true);
}


static bool
can_clear(orion::DownloadOperationState state)
{
    return state != orion::DownloadOperationState::downloading &&
           state != orion::DownloadOperationState::cancelling;
}

static void
update_download_actions(DownloadsDialog* self, GListModel* model)
{
    bool clear = false;
    bool trash = false;
    const guint count = g_list_model_get_n_items(model);
    for (guint i = 0; i < count && !trash; ++i) {
        g_autoptr(DownloadsItem) item = APP_DOWNLOADS_ITEM(g_list_model_get_item(model, i));
        const auto state = downloads_item_get_operation_state(item);
        clear |= can_clear(state);
        trash = state == orion::DownloadOperationState::finished && !downloads_item_get_file_identity(item).empty();
    }
    gtk_widget_set_sensitive(self->clear_button, clear);
    gtk_widget_set_sensitive(self->move_to_trash_button, trash);
    g_object_notify_by_pspec(G_OBJECT(self), obj_properties[PROP_SHOW_LISTVIEW]);
}

static void
on_clear_button_clicked(GtkButton*, DownloadsDialog* self)
{
    auto* model = G_LIST_MODEL(gtk_list_view_get_model(self->downloads_listview));
    if (!model) return;

    orion::DeleteDownloadsQuery query{};
    const guint count = g_list_model_get_n_items(model);
    for (guint i = 0; i < count; ++i) {
        g_autoptr(DownloadsItem) item = APP_DOWNLOADS_ITEM(g_list_model_get_item(model, i));
        if (can_clear(downloads_item_get_operation_state(item)))
            query.ids.push_back(downloads_item_get_id(item));
    }
    if (query.ids.empty()) return;
    query.is_private = orion::is_private_download(query.ids.front());
    global_core_api->delete_downloads(query, [](orion::DeleteDownloadsReply reply) { VERIFY_LOG(reply.err); });
}

static void
trash_download(const orion::DownloadDto& row)
{
    if (!orion::trash_download_file(row)) return;
    global_core_api->async([id = row.id, profile_id = row.profile_id, identity = row.file_identity] {
        orion::DeleteDownloadsQuery query{
            .ids = {id},
            .profile_id = profile_id,
            .is_private = orion::is_private_download(id),
            .file_identity = identity,
        };
        global_core_api->delete_downloads(query, [](orion::DeleteDownloadsReply reply) { VERIFY_LOG(reply.err); });
    });
}

static void
on_move_to_trash_dialog_finished(MoveDownloadsToTrashDialog*, MoveDownloadsToTrashDialogResult result, DownloadsDialog* self)
{
    auto selected = std::move(self->cpp_data.selected_for_trash);
    if (result != MoveDownloadsToTrashDialogResult::confirm || !selected) return;

    std::vector<orion::DownloadId> ids;
    for (const auto& [id, identity] : *selected) ids.push_back(id);
    global_core_api->get_downloads(ids, [selected](orion::GetDownloadsReply reply) {
        VERIFY_LOG(reply.err);
        // The list can be cleared in a different window while confirming.
        for (const auto& row : reply.downloads) {
            auto it = selected->find(row.id);
            if (it != selected->end() && it->second == row.file_identity)
                global_core_api->async_disk([row] { trash_download(row); });
        }
    });
}

static void
insert_download(GListStore* store, const orion::DownloadDto& row)
{
    g_autoptr(DownloadsItem) item = downloads_item_new_from_dto(row);
    g_list_store_insert_sorted(store, item, downloads_item_compare, nullptr);
}

static guint
find_download(GListStore* store, orion::DownloadId id)
{
    auto* model = G_LIST_MODEL(store);
    const guint count = g_list_model_get_n_items(model);
    for (guint i = 0; i < count; ++i) {
        g_autoptr(DownloadsItem) item = APP_DOWNLOADS_ITEM(g_list_model_get_item(model, i));
        if (downloads_item_get_id(item) == id) return i;
    }
    return GTK_INVALID_LIST_POSITION;
}

static void
downloads_dialog_bind_to_profile_id(DownloadsDialog* self, orion::ProfileId profile_id)
{
    orion::gtk::WeakRefWrapper self_weak(self);
    auto* window = MAIN_WINDOW(gtk_widget_get_root(GTK_WIDGET(self)));
    orion::GetDownloadIdsQuery query{
        .profile_id = profile_id,
        .is_private = main_window_get_private_mode(window) == orion::PrivateMode::yes,
    };
    global_core_api->get_downloads_by_query(query, [self_weak, query](orion::GetDownloadsReply reply) {
        VERIFY_LOG(reply.err);
        auto self_ref = self_weak.lock();
        if (!self_ref) return;
        auto* self = DOWNLOADS_DIALOG(self_ref.get());
        global_core_api->downloads_change().clear_observer(&self->cpp_data.downloads_observer);

        auto* store = g_list_store_new(downloads_item_get_type());
        for (const auto& row : reply.downloads)
            insert_download(store, row);

        g_autoptr(GtkNoSelection) selection = gtk_no_selection_new(G_LIST_MODEL(store));
        gtk_list_view_set_model(self->downloads_listview, GTK_SELECTION_MODEL(selection));
        update_download_actions(self, G_LIST_MODEL(store));

        orion::gtk::WeakRefWrapper store_weak(store);
        self->cpp_data.downloads_observer = global_core_api->downloads_change().add_observer(
        [self_weak, store_weak, query](const orion::DownloadsChange& change) {
            auto self_ref = self_weak.lock();
            auto store_ref = store_weak.lock();
            if (!self_ref || !store_ref) return;

            auto* store = G_LIST_STORE(store_ref.get());
            for (const auto& row : change.created) {
                if (query.matches(row)) insert_download(store, row);
            }
            for (const auto& row : change.updated) {
                if (!query.matches(row)) continue;
                const auto pos = find_download(store, row.id);
                if (pos == GTK_INVALID_LIST_POSITION) {
                    insert_download(store, row);
                    continue;
                }
                g_autoptr(DownloadsItem) item = APP_DOWNLOADS_ITEM(g_list_model_get_item(G_LIST_MODEL(store), pos));
                if (downloads_item_get_timestamp(item) != row.timestamp) {
                    // Restarting an older download moves it back to the top.
                    g_list_store_remove(store, pos);
                    insert_download(store, row);
                } else {
                    downloads_item_update_from_dto(item, row);
                }
            }
            for (const auto id : change.deleted) {
                const auto pos = find_download(store, id);
                if (pos != GTK_INVALID_LIST_POSITION) g_list_store_remove(store, pos);
            }
            update_download_actions(DOWNLOADS_DIALOG(self_ref.get()), G_LIST_MODEL(store));
        });
    });
}

static void
downloads_dialog_root(GtkWidget* widget)
{
    //DownloadsDialog* self = DOWNLOADS_DIALOG(widget);
    GTK_WIDGET_CLASS(downloads_dialog_parent_class)->root(widget);
}


static void
downloads_dialog_set_property(GObject* object, guint prop_id, const GValue* val, GParamSpec* pspec)
{ 
    //DownloadsDialog* self = DOWNLOADS_DIALOG(object);

    switch(prop_id)
    {
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static gboolean
invert_bool(DownloadsDialog* self, gboolean value)
{
    return !value;
}

static void
downloads_dialog_get_property(GObject* object, guint prop_id, GValue* val, GParamSpec* pspec)
{
    DownloadsDialog* self = DOWNLOADS_DIALOG(object);

    switch(prop_id)
    {
        case PROP_SHOW_LISTVIEW:
            {
                bool result = false;

                if(self->downloads_listview)
                {
                    GListModel* model = G_LIST_MODEL(gtk_list_view_get_model(self->downloads_listview));
                    if(model)
                    {
                        result = g_list_model_get_n_items(model);
                    }
                }

                g_value_set_boolean(val, result);
            }
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}


static void
downloads_dialog_dispose(GObject* object)
{
    DownloadsDialog* self = DOWNLOADS_DIALOG(object);
    if(self->cpp_data.downloads_observer != orion::ObserverId(0))
    {
        global_core_api->downloads_change().remove_observer(self->cpp_data.downloads_observer);
        self->cpp_data.downloads_observer = orion::ObserverId(0);
    }
    if(self->move_to_trash_dialog)
    {
        adw_dialog_force_close(ADW_DIALOG(self->move_to_trash_dialog));
    }
    g_clear_object(&self->move_to_trash_dialog);
    if(self->profile_id_watch)
    {
        gtk_expression_watch_unwatch(self->profile_id_watch);
        self->profile_id_watch = NULL;
    }
    G_OBJECT_CLASS(downloads_dialog_parent_class)->dispose(object);
}

static void
downloads_dialog_finalize(GObject* object)
{
    DownloadsDialog* self = DOWNLOADS_DIALOG(object);
    std::destroy_at(&self->cpp_data);
    G_OBJECT_CLASS(downloads_dialog_parent_class)->finalize(object);
}

static void
on_root_profile_id_changed(gpointer user_data)
{
    DownloadsDialog* dialog = DOWNLOADS_DIALOG(user_data);
    GValue val = G_VALUE_INIT;
    if(gtk_expression_watch_evaluate(dialog->profile_id_watch, &val))
    {
        downloads_dialog_bind_to_profile_id(dialog, orion::ProfileId(g_value_get_int64(&val)));
    }
    g_value_unset(&val);
}

static void
downloads_dialog_init(DownloadsDialog* self)
{
    std::construct_at(&self->cpp_data);
    g_type_ensure(downloads_item_widget_get_type());
    //g_type_ensure(APP_TYPE_DIALOG_LISTVIEW_CONTAINER);
	gtk_widget_init_template(GTK_WIDGET(self));
    self->move_to_trash_dialog = g_object_ref_sink(move_downloads_to_trash_dialog_new());
    g_signal_connect(self->move_to_trash_dialog, "finished", G_CALLBACK(on_move_to_trash_dialog_finished), self);

    //when the source expression for property is set to null, it will automatically take the 'this' argument passed in gtk_expression_watch
    GtkExpression* root_expression = gtk_property_expression_new(GTK_TYPE_WIDGET, NULL, "root");
    GtkExpression* profile_id_expression = gtk_property_expression_new(MAIN_WINDOW_TYPE, root_expression, "profile-id");
    defer([profile_id_expression]{ gtk_expression_unref(profile_id_expression); });
    self->profile_id_watch = gtk_expression_watch(profile_id_expression, self, on_root_profile_id_changed, self, NULL);
}

static void
downloads_dialog_on_dialog_clicked(GtkWidget* box, gint n_press, gdouble x, gdouble y, GtkEventController* gesture)
{
    orion::log_verbose("clicked dialog");
    GtkWidget* dialog = gtk_event_controller_get_widget(gesture);
    graphene_point_t dialog_point{.x = (float)x, .y = (float)y}, box_point{};

    if(!gtk_widget_compute_point(dialog, box,  &dialog_point, &box_point))
    {
        orion::log_error("downloads_dialog_on_dialog_clicked: failed to compute point");
        return;
    }
    if(!gtk_widget_contains(box, box_point.x, box_point.y))
    {
        adw_dialog_close(ADW_DIALOG(dialog));
        gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
    }
}

static void
on_downloads_listview_activate(GtkListView* listview, uint pos, DownloadsDialog* self)
{
    GListModel* model = G_LIST_MODEL(gtk_list_view_get_model(listview));
    DownloadsItem* item = APP_DOWNLOADS_ITEM(g_list_model_get_item(model, pos));
    defer([item]{ g_object_unref(item); });
    gtk_widget_activate_action(GTK_WIDGET(self), "win.open-download", "x",
        downloads_item_get_id(item).value);
}

static void
downloads_dialog_class_init(DownloadsDialogClass* klass)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);
    object_class->set_property = downloads_dialog_set_property;
    object_class->get_property = downloads_dialog_get_property;
    object_class->dispose = downloads_dialog_dispose;
    object_class->finalize = downloads_dialog_finalize;
    
    obj_properties[PROP_SHOW_LISTVIEW] = g_param_spec_boolean("show-listview", NULL, NULL,
        false, GParamFlags(G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS));
    g_object_class_install_properties(object_class, N_PROPS, obj_properties);

    GtkWidgetClass* widget_class = GTK_WIDGET_CLASS(klass);
    widget_class->root = downloads_dialog_root;

    gtk_widget_class_set_template_from_resource(widget_class, GRESOURCE_PREFIX "/src/window/downloads_dialog.ui");
    gtk_widget_class_bind_template_child(widget_class, DownloadsDialog, downloads_listview);
    gtk_widget_class_bind_template_child(widget_class, DownloadsDialog, clear_button);
    gtk_widget_class_bind_template_child(widget_class, DownloadsDialog, move_to_trash_button);
    gtk_widget_class_bind_template_callback(widget_class, on_move_to_trash_button_clicked);
    gtk_widget_class_bind_template_callback(widget_class, on_clear_button_clicked);
    gtk_widget_class_bind_template_callback(widget_class, on_context_menu_closed);
    gtk_widget_class_bind_template_callback(widget_class, on_downloads_listview_activate);
    gtk_widget_class_bind_template_callback(widget_class, invert_bool);
    gtk_widget_class_bind_template_callback(widget_class, downloads_dialog_on_dialog_clicked);
}
