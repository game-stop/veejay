/* director - Linux VeeJay - GVeejay GTK+-3/Glade User Interface
 * (C) 2026 Niels Elburg <nwelburg@gmail.com>
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

#include "director-cue-ui.h"
#include "director-cue.h"
#include "director-client.h"
#include "director-status.h"

#include <gdk/gdkkeysyms.h>
#include <string.h>

#define CUE_UI_REFRESH_MS      200
#define CUE_UI_STATUS_SYNC_S   1
#define CUE_UI_STATUS_STALE_US (3 * G_USEC_PER_SEC)

enum {
    CUE_COL_NUMBER = 0,
    CUE_COL_LABEL,
    CUE_COL_SUMMARY,
    CUE_COL_WEIGHT,
    CUE_COL_BACKGROUND,
    CUE_COL_BACKGROUND_SET,
    CUE_COL_COUNT
};

struct _DirectorCueUi {
    GtkWindow *parent;
    DirectorCueUiHost host;
    gpointer user_data;
    gboolean shut;
    gboolean syncing;

    DirectorCuePlayer *player;
    GHashTable *readers;          /* instance id -> DirectorStatusReader */
    gboolean readers_wanted;
    guint status_sync_source;
    guint refresh_source;

    GtkWidget *root;
    GtkWidget *list_combo;
    GtkListStore *store;
    GtkWidget *view;
    GtkWidget *state_label;
    GtkWidget *register_label;
    GtkWidget *stream_label;
    GtkWidget *edit_buttons[6];
    GtkWidget *list_buttons[2];
    GtkWidget *play_button;
    GtkWidget *play_here_button;
    GtkWidget *stop_button;
    GtkWidget *go_button;
    GtkWidget *reset_button;
};

/* ------------------------------------------------------------------------ */
/* helpers                                                                   */

static DirectorShow *cue_ui_show(DirectorCueUi *ui)
{
    return ui->host.get_show ? ui->host.get_show(ui->user_data) : NULL;
}

static GPtrArray *cue_ui_lists(DirectorCueUi *ui)
{
    DirectorShow *show = cue_ui_show(ui);
    return show ? show->cue_lists : NULL;
}

static void cue_ui_log(DirectorCueUi *ui, const gchar *message)
{
    if(ui->host.log)
        ui->host.log(message, ui->user_data);
}

static void cue_ui_dirty(DirectorCueUi *ui)
{
    if(ui->host.mark_dirty)
        ui->host.mark_dirty(ui->user_data);
}

static DirectorCueList *cue_ui_current_list(DirectorCueUi *ui)
{
    GPtrArray *lists = cue_ui_lists(ui);
    if(!lists || !ui->list_combo)
        return NULL;
    const gint active = gtk_combo_box_get_active(GTK_COMBO_BOX(ui->list_combo));
    if(active < 0 || active >= (gint)lists->len)
        return NULL;
    return g_ptr_array_index(lists, active);
}

static gboolean cue_ui_list_alive(DirectorCueUi *ui, const DirectorCueList *list)
{
    GPtrArray *lists = cue_ui_lists(ui);
    for(guint i = 0; lists && list && i < lists->len; i++)
        if(g_ptr_array_index(lists, i) == list)
            return TRUE;
    return FALSE;
}

static gint cue_ui_selected_index(DirectorCueUi *ui)
{
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(ui->view));
    GtkTreeModel *model = NULL;
    GtkTreeIter iter;
    if(!gtk_tree_selection_get_selected(selection, &model, &iter))
        return -1;
    GtkTreePath *path = gtk_tree_model_get_path(model, &iter);
    const gint index = gtk_tree_path_get_indices(path)[0];
    gtk_tree_path_free(path);
    return index;
}

static void cue_ui_select_index(DirectorCueUi *ui, gint index)
{
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(ui->view));
    const gint rows = gtk_tree_model_iter_n_children(GTK_TREE_MODEL(ui->store), NULL);
    if(index < 0 || rows == 0) {
        gtk_tree_selection_unselect_all(selection);
        return;
    }
    index = MIN(index, rows - 1);
    GtkTreePath *path = gtk_tree_path_new_from_indices(index, -1);
    gtk_tree_selection_select_path(selection, path);
    gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(ui->view), path, NULL, FALSE, 0.0, 0.0);
    gtk_tree_path_free(path);
}

static gboolean cue_ui_table_labels_exist(const DirectorCueList *list, const gchar *table)
{
    if(!table || !*table)
        return TRUE;
    gboolean ok = TRUE;
    gchar **entries = g_strsplit(table, ",", -1);
    for(gint i = 0; ok && entries && entries[i]; i++) {
        gchar *entry = g_strstrip(entries[i]);
        gchar *equals = strchr(entry, '=');
        const gchar *label = equals ? g_strstrip(equals + 1) : entry;
        if(*label && director_cue_list_find_label(list, label) < 0)
            ok = FALSE;
    }
    g_strfreev(entries);
    return ok;
}

static gchar *cue_ui_summary(DirectorCueUi *ui, const DirectorCueList *list, const DirectorCue *cue)
{
    gchar *summary = director_cue_describe(cue);
    const gchar *warning = NULL;
    DirectorShow *show = cue_ui_show(ui);
    switch(cue->type) {
        case DIRECTOR_CUE_GOTO:
            if(director_cue_list_find_label(list, cue->target) < 0)
                warning = "label not found";
            break;
        case DIRECTOR_CUE_TRIGGER:
            if(cue->duration_ms > 0 && cue->target && *cue->target &&
               director_cue_list_find_label(list, cue->target) < 0)
                warning = "timeout label not found";
            else if(director_cue_event_has_source(cue->event) && cue->instance &&
                    *cue->instance && g_strcmp0(cue->instance, DIRECTOR_CUE_TARGET_ALL) != 0 &&
                    !director_show_find_instance(show, cue->instance))
                warning = "engine not in show";
            break;
        case DIRECTOR_CUE_COMPUTED_GOTO:
            if(!cue_ui_table_labels_exist(list, cue->table))
                warning = "table label not found";
            break;
        case DIRECTOR_CUE_CALL:
            if(!director_cue_lists_find(cue_ui_lists(ui), cue->target))
                warning = "scene not found";
            break;
        case DIRECTOR_CUE_VIMS:
            if(cue->instance && *cue->instance &&
               g_strcmp0(cue->instance, DIRECTOR_CUE_TARGET_ALL) != 0 &&
               !director_show_find_instance(show, cue->instance))
                warning = "engine not in show";
            break;
        default:
            break;
    }
    if(!warning && cue->label && *cue->label) {
        const gint first = director_cue_list_find_label(list, cue->label);
        if(first >= 0 && g_ptr_array_index(list->cues, first) != cue)
            warning = "duplicate label: jumps go to the first cue with it";
    }
    if(!warning)
        return summary;
    gchar *text = g_strdup_printf("%s   ⚠ %s", summary, warning);
    g_free(summary);
    return text;
}

/* ------------------------------------------------------------------------ */
/* view refresh                                                              */

static void cue_ui_update_highlight(DirectorCueUi *ui)
{
    DirectorCueList *list = cue_ui_current_list(ui);
    const gboolean here = list && director_cue_player_list(ui->player) == list;
    const gint index = director_cue_player_index(ui->player);
    const gboolean active = director_cue_player_active(ui->player);
    GtkTreeIter iter;
    gint row = 0;
    gboolean valid = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(ui->store), &iter);
    while(valid) {
        const gboolean current = here && row == index;
        gtk_list_store_set(ui->store, &iter,
                           CUE_COL_WEIGHT, current ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL,
                           CUE_COL_BACKGROUND, current ? (active ? "#2e6b4a" : "#5a4a24") : NULL,
                           CUE_COL_BACKGROUND_SET, current,
                           -1);
        row++;
        valid = gtk_tree_model_iter_next(GTK_TREE_MODEL(ui->store), &iter);
    }
}

static void cue_ui_rebuild_store(DirectorCueUi *ui)
{
    const gint selected = cue_ui_selected_index(ui);
    gtk_list_store_clear(ui->store);
    DirectorCueList *list = cue_ui_current_list(ui);
    for(guint i = 0; list && i < list->cues->len; i++) {
        const DirectorCue *cue = g_ptr_array_index(list->cues, i);
        gchar *summary = cue_ui_summary(ui, list, cue);
        GtkTreeIter iter;
        gtk_list_store_append(ui->store, &iter);
        gtk_list_store_set(ui->store, &iter,
                           CUE_COL_NUMBER, (gint)i + 1,
                           CUE_COL_LABEL, cue->label ? cue->label : "",
                           CUE_COL_SUMMARY, summary,
                           CUE_COL_WEIGHT, PANGO_WEIGHT_NORMAL,
                           CUE_COL_BACKGROUND, NULL,
                           CUE_COL_BACKGROUND_SET, FALSE,
                           -1);
        g_free(summary);
    }
    cue_ui_update_highlight(ui);
    if(selected >= 0)
        cue_ui_select_index(ui, selected);
}

static void cue_ui_rebuild_combo(DirectorCueUi *ui, const DirectorCueList *select)
{
    GPtrArray *lists = cue_ui_lists(ui);
    const DirectorCueList *keep = select ? select : cue_ui_current_list(ui);
    ui->syncing = TRUE;
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(ui->list_combo));
    gint active = lists && lists->len > 0 ? 0 : -1;
    for(guint i = 0; lists && i < lists->len; i++) {
        DirectorCueList *list = g_ptr_array_index(lists, i);
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ui->list_combo), list->name);
        if(list == keep)
            active = (gint)i;
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(ui->list_combo), active);
    ui->syncing = FALSE;
    cue_ui_rebuild_store(ui);
}

static void cue_ui_update_sensitivity(DirectorCueUi *ui)
{
    const gboolean has_list = cue_ui_current_list(ui) != NULL;
    const gboolean has_row = has_list && cue_ui_selected_index(ui) >= 0;
    gtk_widget_set_sensitive(ui->edit_buttons[0], has_list);
    for(guint i = 1; i < G_N_ELEMENTS(ui->edit_buttons); i++)
        gtk_widget_set_sensitive(ui->edit_buttons[i], has_row);
    for(guint i = 0; i < G_N_ELEMENTS(ui->list_buttons); i++)
        gtk_widget_set_sensitive(ui->list_buttons[i], has_list);
    const gboolean active = director_cue_player_active(ui->player);
    const gboolean resumable = director_cue_player_list(ui->player) != NULL;
    gtk_widget_set_sensitive(ui->play_button, !active && (has_list || resumable));
    gtk_widget_set_sensitive(ui->play_here_button, has_row);
    gtk_widget_set_sensitive(ui->stop_button, active);
    gtk_widget_set_sensitive(ui->go_button, active || resumable || has_list);
}

static void cue_ui_update_streams(DirectorCueUi *ui)
{
    if(!ui->stream_label)
        return;
    if(!ui->readers_wanted || g_hash_table_size(ui->readers) == 0) {
        gtk_label_set_text(GTK_LABEL(ui->stream_label),
                           "Engine status streams open when the player starts.");
        return;
    }
    GString *text = g_string_new("Engine status: ");
    const gint64 now = g_get_monotonic_time();
    guint n = 0;
    GList *keys = g_hash_table_get_keys(ui->readers);
    keys = g_list_sort(keys, (GCompareFunc)g_strcmp0);
    for(GList *l = keys; l; l = l->next) {
        DirectorStatusReader *reader = g_hash_table_lookup(ui->readers, l->data);
        const gint64 last = director_status_reader_last_frame_us(reader);
        const gchar *state = !director_status_reader_connected(reader) ? "offline" :
            (last > 0 && now - last < CUE_UI_STATUS_STALE_US ? "live" : "idle");
        g_string_append_printf(text, "%s%s %s", n++ ? " · " : "", (const gchar *)l->data, state);
    }
    g_list_free(keys);
    gtk_label_set_text(GTK_LABEL(ui->stream_label), text->str);
    g_string_free(text, TRUE);
}

static void cue_ui_update_player(DirectorCueUi *ui)
{
    if(ui->shut || !ui->state_label)
        return;
    gchar *state = director_cue_player_describe(ui->player);
    gtk_label_set_text(GTK_LABEL(ui->state_label), state);
    g_free(state);
    GString *regs = g_string_new(NULL);
    for(gint i = 0; i < DIRECTOR_CUE_REGISTERS; i++)
        g_string_append_printf(regs, "$%d=%d   ", i, director_cue_player_register(ui->player, i));
    g_string_append_printf(regs, "$e=%d   depth %u",
                           director_cue_player_event_value(ui->player),
                           director_cue_player_depth(ui->player));
    gtk_label_set_text(GTK_LABEL(ui->register_label), regs->str);
    g_string_free(regs, TRUE);
    cue_ui_update_highlight(ui);
    cue_ui_update_sensitivity(ui);
    cue_ui_update_streams(ui);
}

static gboolean cue_ui_refresh_cb(gpointer data)
{
    DirectorCueUi *ui = data;
    if(ui->shut || !director_cue_player_active(ui->player)) {
        ui->refresh_source = 0;
        if(!ui->shut)
            cue_ui_update_player(ui);
        return G_SOURCE_REMOVE;
    }
    cue_ui_update_player(ui);
    return G_SOURCE_CONTINUE;
}

/* ------------------------------------------------------------------------ */
/* player host                                                               */

static guint cue_ui_send_vims(const gchar *instance_id, const gchar *message, gpointer data)
{
    DirectorCueUi *ui = data;
    DirectorShow *show = cue_ui_show(ui);
    guint sent = 0;
    for(guint i = 0; show && i < show->instances->len; i++) {
        DirectorInstance *instance = g_ptr_array_index(show->instances, i);
        if(instance_id && g_strcmp0(instance->id, instance_id) != 0)
            continue;
        if(!instance->connected || !instance->client)
            continue;
        director_client_send(instance->client, message);
        sent++;
    }
    return sent;
}

static void cue_ui_player_log(const gchar *message, gpointer data)
{
    DirectorCueUi *ui = data;
    if(!ui->shut)
        cue_ui_log(ui, message);
}

static void cue_ui_player_changed(gpointer data)
{
    DirectorCueUi *ui = data;
    if(ui->shut)
        return;
    cue_ui_update_player(ui);
    if(director_cue_player_active(ui->player) && !ui->refresh_source)
        ui->refresh_source = g_timeout_add(CUE_UI_REFRESH_MS, cue_ui_refresh_cb, ui);
}

/* ------------------------------------------------------------------------ */
/* status streams                                                            */

static void cue_ui_status_cb(const gchar *instance_id, const gint *tokens, guint n_tokens,
                             gpointer data)
{
    DirectorCueUi *ui = data;
    if(!ui->shut)
        director_cue_player_status(ui->player, instance_id, tokens, n_tokens);
}

static void cue_ui_close_readers(DirectorCueUi *ui)
{
    GHashTableIter iter;
    gpointer key, value;
    g_hash_table_iter_init(&iter, ui->readers);
    while(g_hash_table_iter_next(&iter, &key, &value))
        director_cue_player_forget_instance(ui->player, key);
    g_hash_table_remove_all(ui->readers);
}

/* Status connections stay open while their engine stays in the show at the
 * same endpoint; an engine pairs control and status links by slot, so
 * closing a status link can drop a control link of the same slot. */
static void cue_ui_sync_readers(DirectorCueUi *ui)
{
    if(ui->shut)
        return;
    DirectorShow *show = cue_ui_show(ui);
    GHashTableIter iter;
    gpointer key, value;
    g_hash_table_iter_init(&iter, ui->readers);
    while(g_hash_table_iter_next(&iter, &key, &value)) {
        DirectorInstance *instance = director_show_find_instance(show, key);
        if(!instance || !director_status_reader_matches(value, instance->host, instance->port)) {
            director_cue_player_forget_instance(ui->player, key);
            g_hash_table_iter_remove(&iter);
        }
    }
    if(!ui->readers_wanted || !show)
        return;
    for(guint i = 0; i < show->instances->len; i++) {
        DirectorInstance *instance = g_ptr_array_index(show->instances, i);
        if(!instance->id || !*instance->id)
            continue;
        DirectorStatusReader *reader = g_hash_table_lookup(ui->readers, instance->id);
        if(!reader) {
            if(!instance->connected)
                continue;
            reader = director_status_reader_new(instance->id, instance->host, instance->port,
                                                cue_ui_status_cb, ui);
            if(!reader)
                continue;
            g_hash_table_insert(ui->readers, g_strdup(instance->id), reader);
        }
        director_status_reader_set_allowed(reader, instance->connected);
    }
}

static gboolean cue_ui_status_sync_cb(gpointer data)
{
    DirectorCueUi *ui = data;
    if(ui->shut) {
        ui->status_sync_source = 0;
        return G_SOURCE_REMOVE;
    }
    cue_ui_sync_readers(ui);
    cue_ui_update_streams(ui);
    return G_SOURCE_CONTINUE;
}

static void cue_ui_want_status(DirectorCueUi *ui)
{
    ui->readers_wanted = TRUE;
    cue_ui_sync_readers(ui);
    if(!ui->status_sync_source)
        ui->status_sync_source = g_timeout_add_seconds(CUE_UI_STATUS_SYNC_S,
                                                       cue_ui_status_sync_cb, ui);
}

/* ------------------------------------------------------------------------ */
/* dialogs                                                                   */

static void cue_ui_error(DirectorCueUi *ui, GtkWidget *parent, const gchar *message)
{
    GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(parent ? parent : GTK_WIDGET(ui->parent)),
                                               GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                               GTK_MESSAGE_ERROR, GTK_BUTTONS_OK, "%s", message);
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

static gboolean cue_ui_confirm(DirectorCueUi *ui, const gchar *message)
{
    GtkWidget *dialog = gtk_message_dialog_new(ui->parent,
                                               GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                               GTK_MESSAGE_QUESTION, GTK_BUTTONS_YES_NO,
                                               "%s", message);
    const gint response = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    return response == GTK_RESPONSE_YES;
}

static gchar *cue_ui_prompt(DirectorCueUi *ui, const gchar *title, const gchar *caption,
                            const gchar *initial)
{
    GtkWidget *dialog = gtk_dialog_new_with_buttons(title, ui->parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "Cancel", GTK_RESPONSE_CANCEL, "OK", GTK_RESPONSE_ACCEPT, NULL);
    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);
    GtkWidget *label = gtk_label_new(caption);
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(entry), initial ? initial : "");
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);
    gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), entry, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(area), box);
    gtk_widget_show_all(dialog);
    gchar *result = NULL;
    if(gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        result = g_strdup(gtk_entry_get_text(GTK_ENTRY(entry)));
        g_strstrip(result);
        if(!*result) {
            g_free(result);
            result = NULL;
        }
    }
    gtk_widget_destroy(dialog);
    return result;
}

typedef struct {
    GtkWidget *dialog;
    GtkWidget *type_combo;
    GtkWidget *stack;
    GtkWidget *label_entry;
    GtkWidget *vims_instance;
    GtkWidget *vims_selector;
    GtkWidget *vims_args;
    GtkWidget *wait_ms;
    GtkWidget *trigger_event;
    GtkWidget *trigger_instance;
    GtkWidget *trigger_compare;
    GtkWidget *trigger_value;
    GtkWidget *trigger_timeout;
    GtkWidget *trigger_label;
    GtkWidget *goto_label;
    GtkWidget *computed_operand;
    GtkWidget *computed_table;
    GtkWidget *register_index;
    GtkWidget *register_operand;
    GtkWidget *call_scene;
} CueDialog;

static const gchar *cue_ui_page_for_type(DirectorCueType type)
{
    switch(type) {
        case DIRECTOR_CUE_VIMS: return "vims";
        case DIRECTOR_CUE_WAIT: return "wait";
        case DIRECTOR_CUE_TRIGGER: return "trigger";
        case DIRECTOR_CUE_GOTO: return "goto";
        case DIRECTOR_CUE_COMPUTED_GOTO: return "computed";
        case DIRECTOR_CUE_SET:
        case DIRECTOR_CUE_ADD: return "register";
        case DIRECTOR_CUE_CALL: return "call";
        default: return "none";
    }
}

static GtkWidget *cue_ui_grid(void)
{
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 4);
    return grid;
}

static void cue_ui_grid_row(GtkWidget *grid, gint row, const gchar *caption, GtkWidget *widget)
{
    GtkWidget *label = gtk_label_new(caption);
    gtk_widget_set_halign(label, GTK_ALIGN_END);
    gtk_widget_set_hexpand(widget, TRUE);
    gtk_grid_attach(GTK_GRID(grid), label, 0, row, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), widget, 1, row, 1, 1);
}

static void cue_ui_grid_hint(GtkWidget *grid, gint row, const gchar *text)
{
    GtkWidget *hint = gtk_label_new(text);
    gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(hint), 60);
    gtk_label_set_xalign(GTK_LABEL(hint), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(hint), "dim-label");
    gtk_grid_attach(GTK_GRID(grid), hint, 1, row, 1, 1);
}

static GtkWidget *cue_ui_spin(gdouble min, gdouble max, gdouble value)
{
    GtkWidget *spin = gtk_spin_button_new_with_range(min, max, 1.0);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(spin), 0);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), value);
    return spin;
}

static GtkWidget *cue_ui_combo_entry(const gchar *text)
{
    GtkWidget *combo = gtk_combo_box_text_new_with_entry();
    gtk_entry_set_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(combo))), text ? text : "");
    return combo;
}

static const gchar *cue_ui_combo_entry_text(GtkWidget *combo)
{
    return gtk_entry_get_text(GTK_ENTRY(gtk_bin_get_child(GTK_BIN(combo))));
}

static void cue_ui_fill_instances(DirectorCueUi *ui, GtkWidget *combo)
{
    DirectorShow *show = cue_ui_show(ui);
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), DIRECTOR_CUE_TARGET_ALL);
    for(guint i = 0; show && i < show->instances->len; i++) {
        DirectorInstance *instance = g_ptr_array_index(show->instances, i);
        if(instance->id && *instance->id)
            gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), instance->id);
    }
}

static void cue_ui_fill_labels(const DirectorCueList *list, GtkWidget *combo)
{
    for(guint i = 0; list && i < list->cues->len; i++) {
        const DirectorCue *cue = g_ptr_array_index(list->cues, i);
        if(cue->label && *cue->label)
            gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), cue->label);
    }
}

static void cue_ui_dialog_type_changed(GtkComboBox *combo, gpointer data)
{
    CueDialog *d = data;
    const gint type = gtk_combo_box_get_active(combo);
    gtk_stack_set_visible_child_name(GTK_STACK(d->stack),
                                     cue_ui_page_for_type((DirectorCueType)MAX(type, 0)));
}

static void cue_ui_dialog_event_changed(GtkComboBox *combo, gpointer data)
{
    CueDialog *d = data;
    const gint event = gtk_combo_box_get_active(combo);
    gtk_widget_set_sensitive(d->trigger_instance,
                             director_cue_event_has_source((DirectorCueEvent)MAX(event, 0)));
}

static gboolean cue_ui_dialog_apply(DirectorCueUi *ui, CueDialog *d, DirectorCue *cue, gchar **error)
{
    const DirectorCueType type = (DirectorCueType)MAX(0, gtk_combo_box_get_active(GTK_COMBO_BOX(d->type_combo)));
    gchar *label = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(d->label_entry))));
    if(strpbrk(label, ",=")) {
        *error = g_strdup("A label cannot contain ',' or '='.");
        g_free(label);
        return FALSE;
    }
    const gchar *operand = NULL;
    if(type == DIRECTOR_CUE_COMPUTED_GOTO)
        operand = gtk_entry_get_text(GTK_ENTRY(d->computed_operand));
    else if(type == DIRECTOR_CUE_SET || type == DIRECTOR_CUE_ADD)
        operand = gtk_entry_get_text(GTK_ENTRY(d->register_operand));
    if(operand && !director_cue_expression_valid(operand)) {
        *error = g_strdup_printf("'%s' is not a value: use a number, $0..$9 or $e.", operand);
        g_free(label);
        return FALSE;
    }
    (void)ui;
    cue->type = type;
    g_free(cue->label);
    cue->label = label;
    switch(type) {
        case DIRECTOR_CUE_VIMS:
            g_free(cue->instance);
            cue->instance = g_strstrip(g_strdup(cue_ui_combo_entry_text(d->vims_instance)));
            cue->selector = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(d->vims_selector));
            g_free(cue->args);
            cue->args = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(d->vims_args))));
            break;
        case DIRECTOR_CUE_WAIT:
            cue->duration_ms = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(d->wait_ms));
            break;
        case DIRECTOR_CUE_TRIGGER:
            cue->event = (DirectorCueEvent)MAX(0, gtk_combo_box_get_active(GTK_COMBO_BOX(d->trigger_event)));
            g_free(cue->instance);
            cue->instance = g_strstrip(g_strdup(cue_ui_combo_entry_text(d->trigger_instance)));
            cue->compare = (DirectorCueCompare)MAX(0, gtk_combo_box_get_active(GTK_COMBO_BOX(d->trigger_compare)));
            cue->value = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(d->trigger_value));
            cue->duration_ms = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(d->trigger_timeout));
            g_free(cue->target);
            cue->target = g_strstrip(g_strdup(cue_ui_combo_entry_text(d->trigger_label)));
            break;
        case DIRECTOR_CUE_GOTO:
            g_free(cue->target);
            cue->target = g_strstrip(g_strdup(cue_ui_combo_entry_text(d->goto_label)));
            break;
        case DIRECTOR_CUE_COMPUTED_GOTO:
            g_free(cue->operand);
            cue->operand = g_strstrip(g_strdup(operand));
            g_free(cue->table);
            cue->table = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(d->computed_table))));
            break;
        case DIRECTOR_CUE_SET:
        case DIRECTOR_CUE_ADD:
            cue->reg = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(d->register_index));
            g_free(cue->operand);
            cue->operand = g_strstrip(g_strdup(operand));
            break;
        case DIRECTOR_CUE_CALL:
            g_free(cue->target);
            cue->target = g_strstrip(g_strdup(cue_ui_combo_entry_text(d->call_scene)));
            break;
        default:
            break;
    }
    if(!cue->instance || !*cue->instance) {
        g_free(cue->instance);
        cue->instance = g_strdup(DIRECTOR_CUE_TARGET_ALL);
    }
    return TRUE;
}

/* Edit cue in place; returns TRUE when the operator accepted the dialog. */
static gboolean cue_ui_edit_dialog(DirectorCueUi *ui, const DirectorCueList *list,
                                   DirectorCue *cue, const gchar *title)
{
    CueDialog d = { 0 };
    d.dialog = gtk_dialog_new_with_buttons(title, ui->parent,
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "Cancel", GTK_RESPONSE_CANCEL, "OK", GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(d.dialog), GTK_RESPONSE_ACCEPT);
    GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d.dialog));
    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(outer), 12);
    gtk_container_add(GTK_CONTAINER(area), outer);

    GtkWidget *common = cue_ui_grid();
    d.type_combo = gtk_combo_box_text_new();
    for(gint i = 0; i < DIRECTOR_CUE_TYPE_COUNT; i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d.type_combo),
                                       director_cue_type_title((DirectorCueType)i));
    d.label_entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(d.label_entry), cue->label ? cue->label : "");
    gtk_entry_set_placeholder_text(GTK_ENTRY(d.label_entry), "optional jump target");
    cue_ui_grid_row(common, 0, "Cue type", d.type_combo);
    cue_ui_grid_row(common, 1, "Label", d.label_entry);
    gtk_box_pack_start(GTK_BOX(outer), common, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(outer), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);

    d.stack = gtk_stack_new();
    gtk_stack_set_homogeneous(GTK_STACK(d.stack), FALSE);
    gtk_box_pack_start(GTK_BOX(outer), d.stack, TRUE, TRUE, 0);

    /* Send VIMS */
    GtkWidget *grid = cue_ui_grid();
    d.vims_instance = cue_ui_combo_entry(cue->instance);
    cue_ui_fill_instances(ui, d.vims_instance);
    d.vims_selector = cue_ui_spin(1, 999, cue->selector);
    d.vims_args = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(d.vims_args), cue->args ? cue->args : "");
    gtk_entry_set_activates_default(GTK_ENTRY(d.vims_args), TRUE);
    cue_ui_grid_row(grid, 0, "Engine", d.vims_instance);
    cue_ui_grid_row(grid, 1, "Selector", d.vims_selector);
    cue_ui_grid_row(grid, 2, "Arguments", d.vims_args);
    cue_ui_grid_hint(grid, 3,
        "Engine * sends to every connected engine. Arguments are space separated; "
        "$0..$9 insert a register, $e the value of the last trigger event, $$ a dollar sign.");
    gtk_stack_add_named(GTK_STACK(d.stack), grid, "vims");

    /* Wait */
    grid = cue_ui_grid();
    d.wait_ms = cue_ui_spin(0, 24 * 3600 * 1000, cue->duration_ms);
    cue_ui_grid_row(grid, 0, "Milliseconds", d.wait_ms);
    gtk_stack_add_named(GTK_STACK(d.stack), grid, "wait");

    /* Wait for event */
    grid = cue_ui_grid();
    d.trigger_event = gtk_combo_box_text_new();
    for(gint i = 0; i < DIRECTOR_CUE_EVENT_COUNT; i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d.trigger_event),
                                       director_cue_event_title((DirectorCueEvent)i));
    gtk_combo_box_set_active(GTK_COMBO_BOX(d.trigger_event), cue->event);
    d.trigger_instance = cue_ui_combo_entry(cue->instance);
    cue_ui_fill_instances(ui, d.trigger_instance);
    d.trigger_compare = gtk_combo_box_text_new();
    for(gint i = 0; i < DIRECTOR_CUE_COMPARE_COUNT; i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d.trigger_compare),
                                       director_cue_compare_symbol((DirectorCueCompare)i));
    gtk_combo_box_set_active(GTK_COMBO_BOX(d.trigger_compare), cue->compare);
    d.trigger_value = cue_ui_spin(G_MININT, G_MAXINT, cue->value);
    d.trigger_timeout = cue_ui_spin(0, 24 * 3600 * 1000, cue->type == DIRECTOR_CUE_TRIGGER ? cue->duration_ms : 0);
    d.trigger_label = cue_ui_combo_entry(cue->type == DIRECTOR_CUE_TRIGGER ? cue->target : "");
    cue_ui_fill_labels(list, d.trigger_label);
    cue_ui_grid_row(grid, 0, "Event", d.trigger_event);
    cue_ui_grid_row(grid, 1, "From engine", d.trigger_instance);
    cue_ui_grid_row(grid, 2, "Condition", d.trigger_compare);
    cue_ui_grid_row(grid, 3, "Value", d.trigger_value);
    cue_ui_grid_row(grid, 4, "Timeout (ms)", d.trigger_timeout);
    cue_ui_grid_row(grid, 5, "On timeout go to", d.trigger_label);
    cue_ui_grid_hint(grid, 6,
        "Event values: GO = 0 or the digit key pressed; show clock = seconds since start; "
        "beat = bass level 0..100; sample/stream = id of the sample or stream that started; loop edge = loops since the sample started; "
        "frame = current frame; sequence = slot (-1 when the sequence stops); recorder = frames recorded. "
        "Timeout 0 waits forever; an empty timeout label continues with the next cue.");
    gtk_stack_add_named(GTK_STACK(d.stack), grid, "trigger");

    /* Go to */
    grid = cue_ui_grid();
    d.goto_label = cue_ui_combo_entry(cue->type == DIRECTOR_CUE_GOTO ? cue->target : "");
    cue_ui_fill_labels(list, d.goto_label);
    cue_ui_grid_row(grid, 0, "Label", d.goto_label);
    gtk_stack_add_named(GTK_STACK(d.stack), grid, "goto");

    /* Computed go to */
    grid = cue_ui_grid();
    d.computed_operand = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(d.computed_operand),
                       cue->type == DIRECTOR_CUE_COMPUTED_GOTO && cue->operand ? cue->operand : "$e");
    d.computed_table = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(d.computed_table), cue->table ? cue->table : "");
    gtk_entry_set_placeholder_text(GTK_ENTRY(d.computed_table), "intro, verse, 7=chorus, *=outro");
    cue_ui_grid_row(grid, 0, "Value", d.computed_operand);
    cue_ui_grid_row(grid, 1, "Label table", d.computed_table);
    cue_ui_grid_hint(grid, 2,
        "Comma separated labels. Plain labels are numbered from 0 in order; value=label maps "
        "one value; *=label is used when nothing matches. Without a match the next cue runs.");
    gtk_stack_add_named(GTK_STACK(d.stack), grid, "computed");

    /* Set / add register */
    grid = cue_ui_grid();
    d.register_index = cue_ui_spin(0, DIRECTOR_CUE_REGISTERS - 1, cue->reg);
    d.register_operand = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(d.register_operand),
                       (cue->type == DIRECTOR_CUE_SET || cue->type == DIRECTOR_CUE_ADD) &&
                       cue->operand ? cue->operand : "0");
    cue_ui_grid_row(grid, 0, "Register $", d.register_index);
    cue_ui_grid_row(grid, 1, "Value", d.register_operand);
    cue_ui_grid_hint(grid, 2, "A number, a register $0..$9 or $e.");
    gtk_stack_add_named(GTK_STACK(d.stack), grid, "register");

    /* Call scene */
    grid = cue_ui_grid();
    d.call_scene = cue_ui_combo_entry(cue->type == DIRECTOR_CUE_CALL ? cue->target : "");
    GPtrArray *lists = cue_ui_lists(ui);
    for(guint i = 0; lists && i < lists->len; i++) {
        DirectorCueList *other = g_ptr_array_index(lists, i);
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d.call_scene), other->name);
    }
    cue_ui_grid_row(grid, 0, "Cue list", d.call_scene);
    cue_ui_grid_hint(grid, 1,
        "Runs the named cue list and continues after this cue when it returns or ends.");
    gtk_stack_add_named(GTK_STACK(d.stack), grid, "call");

    grid = cue_ui_grid();
    cue_ui_grid_hint(grid, 0, "This cue has no settings.");
    gtk_stack_add_named(GTK_STACK(d.stack), grid, "none");

    g_signal_connect(d.type_combo, "changed", G_CALLBACK(cue_ui_dialog_type_changed), &d);
    g_signal_connect(d.trigger_event, "changed", G_CALLBACK(cue_ui_dialog_event_changed), &d);
    gtk_widget_show_all(d.dialog);
    gtk_combo_box_set_active(GTK_COMBO_BOX(d.type_combo), cue->type);
    cue_ui_dialog_type_changed(GTK_COMBO_BOX(d.type_combo), &d);
    cue_ui_dialog_event_changed(GTK_COMBO_BOX(d.trigger_event), &d);

    gboolean accepted = FALSE;
    while(gtk_dialog_run(GTK_DIALOG(d.dialog)) == GTK_RESPONSE_ACCEPT) {
        gchar *error = NULL;
        if(cue_ui_dialog_apply(ui, &d, cue, &error)) {
            accepted = TRUE;
            break;
        }
        cue_ui_error(ui, d.dialog, error ? error : "Invalid cue");
        g_free(error);
    }
    gtk_widget_destroy(d.dialog);
    return accepted;
}

/* ------------------------------------------------------------------------ */
/* editing actions                                                           */

static void cue_ui_edited(DirectorCueUi *ui, const DirectorCuePlayerAnchor *anchor, gint select)
{
    director_cue_player_lists_changed(ui->player, anchor);
    cue_ui_rebuild_store(ui);
    if(select >= 0)
        cue_ui_select_index(ui, select);
    cue_ui_update_player(ui);
    cue_ui_dirty(ui);
}

static gboolean cue_ui_list_name_ok(DirectorCueUi *ui, const gchar *name, const DirectorCueList *self)
{
    DirectorCueList *existing = director_cue_lists_find(cue_ui_lists(ui), name);
    if(existing && existing != self) {
        cue_ui_error(ui, NULL, "A cue list with this name already exists.");
        return FALSE;
    }
    return TRUE;
}

static void on_cue_list_new(GtkButton *button, gpointer data)
{
    (void)button;
    DirectorCueUi *ui = data;
    GPtrArray *lists = cue_ui_lists(ui);
    if(ui->shut || !lists)
        return;
    gchar *initial = g_strdup_printf("Cues %u", lists->len + 1);
    gchar *name = cue_ui_prompt(ui, "Add cue list", "Cue list name", initial);
    g_free(initial);
    if(!name)
        return;
    if(lists->len >= DIRECTOR_CUE_MAX_LISTS)
        cue_ui_error(ui, NULL, "The show has the maximum number of cue lists.");
    else if(cue_ui_list_name_ok(ui, name, NULL)) {
        DirectorCueList *list = director_cue_list_new(name);
        g_ptr_array_add(lists, list);
        cue_ui_rebuild_combo(ui, list);
        cue_ui_update_player(ui);
        cue_ui_dirty(ui);
    }
    g_free(name);
}

static void on_cue_list_rename(GtkButton *button, gpointer data)
{
    (void)button;
    DirectorCueUi *ui = data;
    DirectorCueList *list = cue_ui_current_list(ui);
    if(ui->shut || !list)
        return;
    gchar *name = cue_ui_prompt(ui, "Rename cue list", "Cue list name", list->name);
    if(!name)
        return;
    if(g_strcmp0(name, list->name) != 0 && cue_ui_list_name_ok(ui, name, list)) {
        /* Keep scene calls pointing at the renamed list. */
        GPtrArray *lists = cue_ui_lists(ui);
        for(guint l = 0; lists && l < lists->len; l++) {
            DirectorCueList *other = g_ptr_array_index(lists, l);
            for(guint c = 0; c < other->cues->len; c++) {
                DirectorCue *cue = g_ptr_array_index(other->cues, c);
                if(cue->type == DIRECTOR_CUE_CALL && g_strcmp0(cue->target, list->name) == 0) {
                    g_free(cue->target);
                    cue->target = g_strdup(name);
                }
            }
        }
        g_free(list->name);
        list->name = g_strdup(name);
        cue_ui_rebuild_combo(ui, list);
        cue_ui_update_player(ui);
        cue_ui_dirty(ui);
    }
    g_free(name);
}

static void on_cue_list_delete(GtkButton *button, gpointer data)
{
    (void)button;
    DirectorCueUi *ui = data;
    DirectorCueList *list = cue_ui_current_list(ui);
    GPtrArray *lists = cue_ui_lists(ui);
    if(ui->shut || !list || !lists)
        return;
    gchar *question = g_strdup_printf("Delete cue list '%s' and its %u cue%s?",
                                      list->name, list->cues->len,
                                      list->cues->len == 1 ? "" : "s");
    const gboolean confirmed = cue_ui_confirm(ui, question);
    g_free(question);
    if(!confirmed)
        return;
    g_ptr_array_remove(lists, list);
    director_cue_player_lists_changed(ui->player, NULL);
    cue_ui_rebuild_combo(ui, NULL);
    cue_ui_update_player(ui);
    cue_ui_dirty(ui);
}

static void on_cue_list_changed(GtkComboBox *combo, gpointer data)
{
    (void)combo;
    DirectorCueUi *ui = data;
    if(ui->shut || ui->syncing)
        return;
    cue_ui_rebuild_store(ui);
    cue_ui_update_player(ui);
}

static void on_cue_add(GtkButton *button, gpointer data)
{
    (void)button;
    DirectorCueUi *ui = data;
    DirectorCueList *list = cue_ui_current_list(ui);
    if(ui->shut || !list)
        return;
    if(list->cues->len >= DIRECTOR_CUE_MAX_CUES) {
        cue_ui_error(ui, NULL, "This cue list has the maximum number of cues.");
        return;
    }
    const gint selected = cue_ui_selected_index(ui);
    DirectorCue *cue = NULL;
    if(selected >= 0 && selected < (gint)list->cues->len) {
        const DirectorCue *previous = g_ptr_array_index(list->cues, selected);
        cue = director_cue_new(previous->type);
        if(previous->type == DIRECTOR_CUE_VIMS || previous->type == DIRECTOR_CUE_TRIGGER) {
            g_free(cue->instance);
            cue->instance = g_strdup(previous->instance);
        }
    }
    else
        cue = director_cue_new(DIRECTOR_CUE_VIMS);
    if(!cue_ui_edit_dialog(ui, list, cue, "Add cue") ||
       !cue_ui_list_alive(ui, list)) {
        director_cue_free(cue);
        return;
    }
    const gint at = selected >= 0 ? MIN(selected + 1, (gint)list->cues->len) : (gint)list->cues->len;
    DirectorCuePlayerAnchor anchor;
    director_cue_player_anchor(ui->player, &anchor);
    g_ptr_array_insert(list->cues, at, cue);
    cue_ui_edited(ui, &anchor, at);
}

static void cue_ui_edit_selected(DirectorCueUi *ui)
{
    DirectorCueList *list = cue_ui_current_list(ui);
    const gint selected = cue_ui_selected_index(ui);
    if(ui->shut || !list || selected < 0 || selected >= (gint)list->cues->len)
        return;
    DirectorCue *copy = director_cue_copy(g_ptr_array_index(list->cues, selected));
    if(!cue_ui_edit_dialog(ui, list, copy, "Edit cue") ||
       !cue_ui_list_alive(ui, list) ||
       selected >= (gint)list->cues->len) {
        director_cue_free(copy);
        return;
    }
    DirectorCuePlayerAnchor anchor;
    director_cue_player_anchor(ui->player, &anchor);
    DirectorCue *old = g_ptr_array_index(list->cues, selected);
    list->cues->pdata[selected] = copy;
    director_cue_free(old);
    cue_ui_edited(ui, &anchor, selected);
}

static void on_cue_edit(GtkButton *button, gpointer data)
{
    (void)button;
    cue_ui_edit_selected(data);
}

static void on_cue_row_activated(GtkTreeView *view, GtkTreePath *path,
                                 GtkTreeViewColumn *column, gpointer data)
{
    (void)view;
    (void)path;
    (void)column;
    cue_ui_edit_selected(data);
}

static void on_cue_duplicate(GtkButton *button, gpointer data)
{
    (void)button;
    DirectorCueUi *ui = data;
    DirectorCueList *list = cue_ui_current_list(ui);
    const gint selected = cue_ui_selected_index(ui);
    if(ui->shut || !list || selected < 0 || selected >= (gint)list->cues->len ||
       list->cues->len >= DIRECTOR_CUE_MAX_CUES)
        return;
    DirectorCue *copy = director_cue_copy(g_ptr_array_index(list->cues, selected));
    g_free(copy->label);
    copy->label = g_strdup("");
    DirectorCuePlayerAnchor anchor;
    director_cue_player_anchor(ui->player, &anchor);
    g_ptr_array_insert(list->cues, selected + 1, copy);
    cue_ui_edited(ui, &anchor, selected + 1);
}

static void on_cue_remove(GtkButton *button, gpointer data)
{
    (void)button;
    DirectorCueUi *ui = data;
    DirectorCueList *list = cue_ui_current_list(ui);
    const gint selected = cue_ui_selected_index(ui);
    if(ui->shut || !list || selected < 0 || selected >= (gint)list->cues->len)
        return;
    DirectorCuePlayerAnchor anchor;
    director_cue_player_anchor(ui->player, &anchor);
    g_ptr_array_remove_index(list->cues, (guint)selected);
    cue_ui_edited(ui, &anchor, MIN(selected, (gint)list->cues->len - 1));
}

static void cue_ui_move(DirectorCueUi *ui, gint delta)
{
    DirectorCueList *list = cue_ui_current_list(ui);
    const gint selected = cue_ui_selected_index(ui);
    if(ui->shut || !list || selected < 0 || selected >= (gint)list->cues->len)
        return;
    const gint target = selected + delta;
    if(target < 0 || target >= (gint)list->cues->len)
        return;
    DirectorCuePlayerAnchor anchor;
    director_cue_player_anchor(ui->player, &anchor);
    gpointer tmp = list->cues->pdata[selected];
    list->cues->pdata[selected] = list->cues->pdata[target];
    list->cues->pdata[target] = tmp;
    cue_ui_edited(ui, &anchor, target);
}

static void on_cue_up(GtkButton *button, gpointer data)
{
    (void)button;
    cue_ui_move(data, -1);
}

static void on_cue_down(GtkButton *button, gpointer data)
{
    (void)button;
    cue_ui_move(data, 1);
}

static void on_cue_selection_changed(GtkTreeSelection *selection, gpointer data)
{
    (void)selection;
    DirectorCueUi *ui = data;
    if(!ui->shut)
        cue_ui_update_sensitivity(ui);
}

/* ------------------------------------------------------------------------ */
/* player actions                                                            */

static void on_cue_play(GtkButton *button, gpointer data)
{
    (void)button;
    DirectorCueUi *ui = data;
    if(ui->shut || director_cue_player_active(ui->player))
        return;
    cue_ui_want_status(ui);
    if(director_cue_player_list(ui->player) && director_cue_player_resume(ui->player))
        return;
    DirectorCueList *list = cue_ui_current_list(ui);
    if(list)
        director_cue_player_play(ui->player, list, 0);
}

static void on_cue_play_here(GtkButton *button, gpointer data)
{
    (void)button;
    DirectorCueUi *ui = data;
    DirectorCueList *list = cue_ui_current_list(ui);
    const gint selected = cue_ui_selected_index(ui);
    if(ui->shut || !list || selected < 0)
        return;
    cue_ui_want_status(ui);
    director_cue_player_play(ui->player, list, selected);
}

static void on_cue_stop(GtkButton *button, gpointer data)
{
    (void)button;
    DirectorCueUi *ui = data;
    if(!ui->shut)
        director_cue_player_stop(ui->player);
}

static void cue_ui_go(DirectorCueUi *ui, gint value)
{
    if(ui->shut)
        return;
    if(!director_cue_player_active(ui->player)) {
        on_cue_play(NULL, ui);
        return;
    }
    director_cue_player_go(ui->player, value);
}

static void on_cue_go(GtkButton *button, gpointer data)
{
    (void)button;
    cue_ui_go(data, 0);
}

static void on_cue_reset(GtkButton *button, gpointer data)
{
    (void)button;
    DirectorCueUi *ui = data;
    if(!ui->shut)
        director_cue_player_reset(ui->player);
}

static gboolean on_cue_window_key(GtkWidget *widget, GdkEventKey *event, gpointer data)
{
    DirectorCueUi *ui = data;
    if(ui->shut || !ui->root || !gtk_widget_get_mapped(ui->root))
        return FALSE;
    if(event->state & (GDK_CONTROL_MASK | GDK_MOD1_MASK | GDK_SUPER_MASK))
        return FALSE;
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(widget));
    if(focus && (GTK_IS_EDITABLE(focus) || GTK_IS_TEXT_VIEW(focus)))
        return FALSE;
    switch(event->keyval) {
        case GDK_KEY_space:
            cue_ui_go(ui, 0);
            return TRUE;
        case GDK_KEY_Escape:
            director_cue_player_stop(ui->player);
            return TRUE;
        default:
            break;
    }
    if(event->keyval >= GDK_KEY_0 && event->keyval <= GDK_KEY_9) {
        cue_ui_go(ui, (gint)(event->keyval - GDK_KEY_0));
        return TRUE;
    }
    if(event->keyval >= GDK_KEY_KP_0 && event->keyval <= GDK_KEY_KP_9) {
        cue_ui_go(ui, (gint)(event->keyval - GDK_KEY_KP_0));
        return TRUE;
    }
    return FALSE;
}

/* ------------------------------------------------------------------------ */
/* construction                                                              */

static GtkWidget *cue_ui_button(const gchar *label, const gchar *tooltip,
                                GCallback callback, DirectorCueUi *ui)
{
    GtkWidget *button = gtk_button_new_with_label(label);
    gtk_widget_set_tooltip_text(button, tooltip);
    g_signal_connect(button, "clicked", callback, ui);
    return button;
}

DirectorCueUi *director_cue_ui_new(GtkWindow *parent, const DirectorCueUiHost *host,
                                   gpointer user_data)
{
    DirectorCueUi *ui = g_new0(DirectorCueUi, 1);
    ui->parent = parent;
    if(host)
        ui->host = *host;
    ui->user_data = user_data;
    ui->readers = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                        (GDestroyNotify)director_status_reader_free);
    const DirectorCueHost player_host = {
        cue_ui_send_vims,
        cue_ui_player_log,
        cue_ui_player_changed
    };
    ui->player = director_cue_player_new(&player_host, ui);
    GPtrArray *lists = cue_ui_lists(ui);
    director_cue_player_set_lists(ui->player, lists);

    ui->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(ui->root), 8);

    /* cue list selection */
    GtkWidget *list_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *list_caption = gtk_label_new("Cue list");
    gtk_style_context_add_class(gtk_widget_get_style_context(list_caption), "section-title");
    ui->list_combo = gtk_combo_box_text_new();
    gtk_widget_set_size_request(ui->list_combo, 220, -1);
    gtk_widget_set_tooltip_text(ui->list_combo,
        "Cue lists of this show. Any cue list can be played directly or called as a scene from another one.");
    GtkWidget *list_new = cue_ui_button("Add list…", "Add an empty cue list to the show.",
                                        G_CALLBACK(on_cue_list_new), ui);
    ui->list_buttons[0] = cue_ui_button("Rename…", "Rename this cue list; scene calls follow the new name.",
                                        G_CALLBACK(on_cue_list_rename), ui);
    ui->list_buttons[1] = cue_ui_button("Delete", "Delete this cue list.",
                                        G_CALLBACK(on_cue_list_delete), ui);
    gtk_box_pack_start(GTK_BOX(list_row), list_caption, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(list_row), ui->list_combo, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(list_row), list_new, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(list_row), ui->list_buttons[0], FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(list_row), ui->list_buttons[1], FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(ui->root), list_row, FALSE, FALSE, 0);

    /* cue view */
    ui->store = gtk_list_store_new(CUE_COL_COUNT, G_TYPE_INT, G_TYPE_STRING, G_TYPE_STRING,
                                   G_TYPE_INT, G_TYPE_STRING, G_TYPE_BOOLEAN);
    ui->view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(ui->store));
    g_object_unref(ui->store);
    gtk_tree_view_set_enable_search(GTK_TREE_VIEW(ui->view), FALSE);
    const gchar *titles[] = { "#", "Label", "Cue" };
    const gint columns[] = { CUE_COL_NUMBER, CUE_COL_LABEL, CUE_COL_SUMMARY };
    for(guint i = 0; i < G_N_ELEMENTS(columns); i++) {
        GtkCellRenderer *renderer = gtk_cell_renderer_text_new();
        g_object_set(renderer, "xpad", 6, "ypad", 3, NULL);
        GtkTreeViewColumn *column = gtk_tree_view_column_new_with_attributes(
            titles[i], renderer,
            "text", columns[i],
            "weight", CUE_COL_WEIGHT,
            "cell-background", CUE_COL_BACKGROUND,
            "cell-background-set", CUE_COL_BACKGROUND_SET,
            NULL);
        if(columns[i] == CUE_COL_SUMMARY)
            gtk_tree_view_column_set_expand(column, TRUE);
        else
            gtk_tree_view_column_set_min_width(column, i == 0 ? 40 : 110);
        gtk_tree_view_append_column(GTK_TREE_VIEW(ui->view), column);
    }
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(ui->view));
    gtk_tree_selection_set_mode(selection, GTK_SELECTION_SINGLE);
    gtk_widget_set_tooltip_text(ui->view,
        "Cues run from top to bottom. Double-click a cue to edit it. The running cue is highlighted "
        "(green while playing, amber when stopped).");
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll), ui->view);
    gtk_box_pack_start(GTK_BOX(ui->root), scroll, TRUE, TRUE, 0);

    /* cue edit buttons */
    GtkWidget *edit_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    ui->edit_buttons[0] = cue_ui_button("Add cue…", "Insert a cue after the selected cue.",
                                        G_CALLBACK(on_cue_add), ui);
    ui->edit_buttons[1] = cue_ui_button("Edit…", "Edit the selected cue.",
                                        G_CALLBACK(on_cue_edit), ui);
    ui->edit_buttons[2] = cue_ui_button("Duplicate", "Copy the selected cue below it (without its label).",
                                        G_CALLBACK(on_cue_duplicate), ui);
    ui->edit_buttons[3] = cue_ui_button("Remove", "Remove the selected cue.",
                                        G_CALLBACK(on_cue_remove), ui);
    ui->edit_buttons[4] = cue_ui_button("Up", "Move the selected cue up.",
                                        G_CALLBACK(on_cue_up), ui);
    ui->edit_buttons[5] = cue_ui_button("Down", "Move the selected cue down.",
                                        G_CALLBACK(on_cue_down), ui);
    for(guint i = 0; i < G_N_ELEMENTS(ui->edit_buttons); i++)
        gtk_box_pack_start(GTK_BOX(edit_row), ui->edit_buttons[i], FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(ui->root), edit_row, FALSE, FALSE, 0);

    /* player */
    GtkWidget *frame = gtk_frame_new("Cue player");
    g_object_set(G_OBJECT(frame), "shadow-type", GTK_SHADOW_NONE, NULL);
    gtk_style_context_add_class(gtk_widget_get_style_context(frame), "director-section-frame");
    GtkWidget *player_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(player_box), 8);
    GtkWidget *transport = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    ui->play_button = cue_ui_button("Play",
        "Continue where the player stopped, or start the shown cue list from its first cue.",
        G_CALLBACK(on_cue_play), ui);
    ui->play_here_button = cue_ui_button("Play from selected",
        "Start the shown cue list at the selected cue.", G_CALLBACK(on_cue_play_here), ui);
    ui->stop_button = cue_ui_button("Stop", "Stop the player at the current cue (Escape).",
                                    G_CALLBACK(on_cue_stop), ui);
    ui->go_button = cue_ui_button("GO",
        "Raise the GO event (Space; digit keys raise GO with that value). Starts a stopped player.",
        G_CALLBACK(on_cue_go), ui);
    gtk_style_context_add_class(gtk_widget_get_style_context(ui->go_button), "suggested-action");
    ui->reset_button = cue_ui_button("Reset",
        "Stop, return to the top, clear registers, the call stack and the show clock.",
        G_CALLBACK(on_cue_reset), ui);
    gtk_box_pack_start(GTK_BOX(transport), ui->play_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(transport), ui->play_here_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(transport), ui->stop_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(transport), ui->reset_button, FALSE, FALSE, 0);
    gtk_widget_set_size_request(ui->go_button, 120, -1);
    gtk_box_pack_end(GTK_BOX(transport), ui->go_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(player_box), transport, FALSE, FALSE, 0);

    ui->state_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(ui->state_label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(ui->state_label), PANGO_ELLIPSIZE_END);
    ui->register_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(ui->register_label), 0.0f);
    gtk_label_set_selectable(GTK_LABEL(ui->register_label), FALSE);
    gtk_label_set_ellipsize(GTK_LABEL(ui->register_label), PANGO_ELLIPSIZE_END);
    ui->stream_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(ui->stream_label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(ui->stream_label), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(ui->stream_label), "dim-label");
    gtk_box_pack_start(GTK_BOX(player_box), ui->state_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(player_box), ui->register_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(player_box), ui->stream_label, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(frame), player_box);
    gtk_box_pack_start(GTK_BOX(ui->root), frame, FALSE, FALSE, 0);

    g_signal_connect(ui->list_combo, "changed", G_CALLBACK(on_cue_list_changed), ui);
    g_signal_connect(selection, "changed", G_CALLBACK(on_cue_selection_changed), ui);
    g_signal_connect(ui->view, "row-activated", G_CALLBACK(on_cue_row_activated), ui);
    if(parent)
        g_signal_connect(parent, "key-press-event", G_CALLBACK(on_cue_window_key), ui);

    cue_ui_rebuild_combo(ui, NULL);
    cue_ui_update_player(ui);
    return ui;
}

GtkWidget *director_cue_ui_widget(DirectorCueUi *ui)
{
    return ui ? ui->root : NULL;
}

void director_cue_ui_show_changed(DirectorCueUi *ui)
{
    if(!ui || ui->shut)
        return;
    cue_ui_close_readers(ui);
    ui->readers_wanted = FALSE;
    if(ui->status_sync_source) {
        g_source_remove(ui->status_sync_source);
        ui->status_sync_source = 0;
    }
    director_cue_player_set_lists(ui->player, cue_ui_lists(ui));
    cue_ui_rebuild_combo(ui, NULL);
    cue_ui_update_player(ui);
}

void director_cue_ui_shutdown(DirectorCueUi *ui)
{
    if(!ui || ui->shut)
        return;
    director_cue_player_reset(ui->player);
    ui->shut = TRUE;
    if(ui->status_sync_source) {
        g_source_remove(ui->status_sync_source);
        ui->status_sync_source = 0;
    }
    if(ui->refresh_source) {
        g_source_remove(ui->refresh_source);
        ui->refresh_source = 0;
    }
    g_hash_table_remove_all(ui->readers);
    director_cue_player_set_lists(ui->player, NULL);
}
