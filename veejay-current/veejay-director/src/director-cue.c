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

#include "director-cue.h"

#include <stdlib.h>
#include <string.h>

/* Engine status line token indices (see veejay-server status writer and
 * veejaycore/vims.h).  Only the stable leading part of the line is used:
 * the base block (0..38) and the audio beat block (39..57). */
#define CUE_STATUS_FRAME          1
#define CUE_STATUS_MODE           2
#define CUE_STATUS_ID             3
#define CUE_STATUS_SPEED          7
#define CUE_STATUS_REC_ACTIVE     9
#define CUE_STATUS_REC_DONE       11
#define CUE_STATUS_SEQ_ACTIVE     21
#define CUE_STATUS_SEQ_SLOT       22
#define CUE_STATUS_BASE_MIN       23
#define CUE_STATUS_BEAT_ENABLED   39
#define CUE_STATUS_BEAT_BASS      46
#define CUE_STATUS_BEAT_HIT_SEQ   54

#define CUE_MODE_SAMPLE  0
#define CUE_MODE_STREAM  1
#define CUE_MODE_PATTERN 3

#define CUE_TICK_MS 20

/* ------------------------------------------------------------------------ */
/* names                                                                     */

static const struct {
    const gchar *name;
    const gchar *title;
} cue_types[DIRECTOR_CUE_TYPE_COUNT] = {
    { "vims",          "Send VIMS" },
    { "wait",          "Wait" },
    { "trigger",       "Wait for event" },
    { "goto",          "Go to label" },
    { "computed-goto", "Computed go to" },
    { "set",           "Set register" },
    { "add",           "Add to register" },
    { "call",          "Call scene" },
    { "return",        "Return" },
    { "stop",          "Stop" }
};

static const struct {
    const gchar *name;
    const gchar *title;
    gboolean has_source;
} cue_events[DIRECTOR_CUE_EVENT_COUNT] = {
    { "go",       "GO (operator)",       FALSE },
    { "timer",    "Show clock (seconds)", FALSE },
    { "beat",     "Audio beat",          TRUE },
    { "sample",   "Sample changed",      TRUE },
    { "stream",   "Stream changed",      TRUE },
    { "loop",     "Sample loop edge",    TRUE },
    { "frame",    "Frame position",      TRUE },
    { "sequence", "Sequence slot changed", TRUE },
    { "recorder", "Recorder stopped",    TRUE }
};

static const struct {
    const gchar *name;
    const gchar *symbol;
} cue_compares[DIRECTOR_CUE_COMPARE_COUNT] = {
    { "any", "any" },
    { "eq",  "=" },
    { "ne",  "≠" },
    { "gt",  ">" },
    { "ge",  "≥" },
    { "lt",  "<" },
    { "le",  "≤" }
};

const gchar *director_cue_type_name(DirectorCueType type)
{
    return (guint)type < DIRECTOR_CUE_TYPE_COUNT ? cue_types[type].name : "stop";
}

const gchar *director_cue_type_title(DirectorCueType type)
{
    return (guint)type < DIRECTOR_CUE_TYPE_COUNT ? cue_types[type].title : "Unknown";
}

DirectorCueType director_cue_type_from_name(const gchar *name, gboolean *ok)
{
    for(guint i = 0; name && i < DIRECTOR_CUE_TYPE_COUNT; i++) {
        if(g_ascii_strcasecmp(name, cue_types[i].name) == 0) {
            if(ok)
                *ok = TRUE;
            return (DirectorCueType)i;
        }
    }
    if(ok)
        *ok = FALSE;
    return DIRECTOR_CUE_STOP;
}

const gchar *director_cue_event_name(DirectorCueEvent event)
{
    return (guint)event < DIRECTOR_CUE_EVENT_COUNT ? cue_events[event].name : "go";
}

const gchar *director_cue_event_title(DirectorCueEvent event)
{
    return (guint)event < DIRECTOR_CUE_EVENT_COUNT ? cue_events[event].title : "Unknown";
}

DirectorCueEvent director_cue_event_from_name(const gchar *name)
{
    for(guint i = 0; name && i < DIRECTOR_CUE_EVENT_COUNT; i++)
        if(g_ascii_strcasecmp(name, cue_events[i].name) == 0)
            return (DirectorCueEvent)i;
    return DIRECTOR_CUE_EVENT_GO;
}

gboolean director_cue_event_has_source(DirectorCueEvent event)
{
    return (guint)event < DIRECTOR_CUE_EVENT_COUNT && cue_events[event].has_source;
}

const gchar *director_cue_compare_name(DirectorCueCompare compare)
{
    return (guint)compare < DIRECTOR_CUE_COMPARE_COUNT ? cue_compares[compare].name : "any";
}

const gchar *director_cue_compare_symbol(DirectorCueCompare compare)
{
    return (guint)compare < DIRECTOR_CUE_COMPARE_COUNT ? cue_compares[compare].symbol : "any";
}

DirectorCueCompare director_cue_compare_from_name(const gchar *name)
{
    for(guint i = 0; name && i < DIRECTOR_CUE_COMPARE_COUNT; i++)
        if(g_ascii_strcasecmp(name, cue_compares[i].name) == 0)
            return (DirectorCueCompare)i;
    return DIRECTOR_CUE_COMPARE_ANY;
}

static gboolean cue_compare(DirectorCueCompare compare, gint value, gint reference)
{
    switch(compare) {
        case DIRECTOR_CUE_COMPARE_EQ: return value == reference;
        case DIRECTOR_CUE_COMPARE_NE: return value != reference;
        case DIRECTOR_CUE_COMPARE_GT: return value > reference;
        case DIRECTOR_CUE_COMPARE_GE: return value >= reference;
        case DIRECTOR_CUE_COMPARE_LT: return value < reference;
        case DIRECTOR_CUE_COMPARE_LE: return value <= reference;
        default: return TRUE;
    }
}

/* ------------------------------------------------------------------------ */
/* model                                                                     */

DirectorCue *director_cue_new(DirectorCueType type)
{
    DirectorCue *cue = g_new0(DirectorCue, 1);
    cue->type = (guint)type < DIRECTOR_CUE_TYPE_COUNT ? type : DIRECTOR_CUE_STOP;
    cue->label = g_strdup("");
    cue->instance = g_strdup(DIRECTOR_CUE_TARGET_ALL);
    cue->args = g_strdup("");
    cue->operand = g_strdup(type == DIRECTOR_CUE_COMPUTED_GOTO ? "$e" : "0");
    cue->target = g_strdup("");
    cue->table = g_strdup("");
    cue->selector = 1;
    cue->duration_ms = type == DIRECTOR_CUE_WAIT ? 1000 : 0;
    cue->event = DIRECTOR_CUE_EVENT_GO;
    cue->compare = DIRECTOR_CUE_COMPARE_ANY;
    return cue;
}

DirectorCue *director_cue_copy(const DirectorCue *cue)
{
    if(!cue)
        return NULL;
    DirectorCue *copy = g_new0(DirectorCue, 1);
    *copy = *cue;
    copy->label = g_strdup(cue->label ? cue->label : "");
    copy->instance = g_strdup(cue->instance ? cue->instance : DIRECTOR_CUE_TARGET_ALL);
    copy->args = g_strdup(cue->args ? cue->args : "");
    copy->operand = g_strdup(cue->operand ? cue->operand : "0");
    copy->target = g_strdup(cue->target ? cue->target : "");
    copy->table = g_strdup(cue->table ? cue->table : "");
    return copy;
}

void director_cue_free(DirectorCue *cue)
{
    if(!cue)
        return;
    g_free(cue->label);
    g_free(cue->instance);
    g_free(cue->args);
    g_free(cue->operand);
    g_free(cue->target);
    g_free(cue->table);
    g_free(cue);
}

static gboolean cue_target_is_all(const gchar *instance)
{
    return !instance || !*instance || g_strcmp0(instance, DIRECTOR_CUE_TARGET_ALL) == 0;
}

gchar *director_cue_describe(const DirectorCue *cue)
{
    if(!cue)
        return g_strdup("");
    const gchar *target = cue->target && *cue->target ? cue->target : NULL;
    switch(cue->type) {
        case DIRECTOR_CUE_VIMS:
            return g_strdup_printf("VIMS %03d:%s;  →  %s", cue->selector,
                                   cue->args ? cue->args : "",
                                   cue_target_is_all(cue->instance) ? "all engines" : cue->instance);
        case DIRECTOR_CUE_WAIT:
            return g_strdup_printf("Wait %d ms", cue->duration_ms);
        case DIRECTOR_CUE_TRIGGER: {
            GString *text = g_string_new("Wait for ");
            g_string_append(text, director_cue_event_title(cue->event));
            if(director_cue_event_has_source(cue->event))
                g_string_append_printf(text, " from %s",
                                       cue_target_is_all(cue->instance) ? "any engine" : cue->instance);
            if(cue->compare != DIRECTOR_CUE_COMPARE_ANY)
                g_string_append_printf(text, " (value %s %d)",
                                       director_cue_compare_symbol(cue->compare), cue->value);
            if(cue->duration_ms > 0)
                g_string_append_printf(text, ", timeout %d ms → %s", cue->duration_ms,
                                       target ? target : "next cue");
            return g_string_free(text, FALSE);
        }
        case DIRECTOR_CUE_GOTO:
            return g_strdup_printf("Go to %s", target ? target : "(no label)");
        case DIRECTOR_CUE_COMPUTED_GOTO:
            return g_strdup_printf("Go to table[%s]: %s",
                                   cue->operand && *cue->operand ? cue->operand : "$e",
                                   cue->table && *cue->table ? cue->table : "(empty)");
        case DIRECTOR_CUE_SET:
            return g_strdup_printf("$%d = %s", cue->reg, cue->operand ? cue->operand : "0");
        case DIRECTOR_CUE_ADD:
            return g_strdup_printf("$%d += %s", cue->reg, cue->operand ? cue->operand : "0");
        case DIRECTOR_CUE_CALL:
            return g_strdup_printf("Call scene %s", target ? target : "(none)");
        case DIRECTOR_CUE_RETURN:
            return g_strdup("Return");
        case DIRECTOR_CUE_STOP:
        default:
            return g_strdup("Stop");
    }
}

DirectorCueList *director_cue_list_new(const gchar *name)
{
    DirectorCueList *list = g_new0(DirectorCueList, 1);
    list->name = g_strdup(name && *name ? name : "Cues");
    list->cues = g_ptr_array_new_with_free_func((GDestroyNotify)director_cue_free);
    return list;
}

void director_cue_list_free(DirectorCueList *list)
{
    if(!list)
        return;
    g_free(list->name);
    if(list->cues)
        g_ptr_array_free(list->cues, TRUE);
    g_free(list);
}

gint director_cue_list_find_label(const DirectorCueList *list, const gchar *label)
{
    if(!list || !label || !*label)
        return -1;
    for(guint i = 0; i < list->cues->len; i++) {
        const DirectorCue *cue = g_ptr_array_index(list->cues, i);
        if(cue->label && g_strcmp0(cue->label, label) == 0)
            return (gint)i;
    }
    return -1;
}

GPtrArray *director_cue_lists_new(void)
{
    return g_ptr_array_new_with_free_func((GDestroyNotify)director_cue_list_free);
}

DirectorCueList *director_cue_lists_find(GPtrArray *lists, const gchar *name)
{
    for(guint i = 0; lists && name && i < lists->len; i++) {
        DirectorCueList *list = g_ptr_array_index(lists, i);
        if(g_strcmp0(list->name, name) == 0)
            return list;
    }
    return NULL;
}

/* ------------------------------------------------------------------------ */
/* expressions and tables                                                    */

static gboolean cue_parse_int(const gchar *text, gint *value)
{
    if(!text)
        return FALSE;
    while(g_ascii_isspace(*text))
        text++;
    if(!*text)
        return FALSE;
    gchar *end = NULL;
    const gint64 parsed = g_ascii_strtoll(text, &end, 10);
    if(!end || end == text)
        return FALSE;
    while(g_ascii_isspace(*end))
        end++;
    if(*end)
        return FALSE;
    *value = (gint)CLAMP(parsed, (gint64)G_MININT, (gint64)G_MAXINT);
    return TRUE;
}

static gint cue_register_ref(const gchar *text)
{
    if(!text)
        return -2;
    while(g_ascii_isspace(*text))
        text++;
    if(text[0] != '$')
        return -2;
    gint index = -2;
    if(g_ascii_isdigit(text[1]))
        index = text[1] - '0';
    else if(text[1] == 'e' || text[1] == 'E')
        index = -1;
    else
        return -2;
    const gchar *rest = text + 2;
    while(*rest != '\0' && g_ascii_isspace(*rest))
        rest++;
    return *rest ? -2 : index;
}

gboolean director_cue_expression_valid(const gchar *text)
{
    gint value = 0;
    return cue_register_ref(text) != -2 || cue_parse_int(text, &value);
}

const gchar *director_cue_table_lookup(const gchar *table, gint value, gchar **owned_label)
{
    *owned_label = NULL;
    if(!table || !*table)
        return NULL;
    gchar **entries = g_strsplit(table, ",", -1);
    gchar *fallback = NULL;
    gint position = 0;
    for(gint i = 0; entries && entries[i]; i++) {
        gchar *entry = g_strstrip(entries[i]);
        if(!*entry)
            continue;
        gchar *equals = strchr(entry, '=');
        if(!equals) {
            if(position == value && !*owned_label)
                *owned_label = g_strdup(entry);
            position++;
            continue;
        }
        *equals = '\0';
        gchar *key = g_strstrip(entry);
        gchar *label = g_strstrip(equals + 1);
        if(!*label)
            continue;
        if(g_strcmp0(key, "*") == 0) {
            if(!fallback)
                fallback = g_strdup(label);
            continue;
        }
        gint keyed = 0;
        if(cue_parse_int(key, &keyed) && keyed == value && !*owned_label)
            *owned_label = g_strdup(label);
    }
    g_strfreev(entries);
    if(!*owned_label)
        *owned_label = fallback;
    else
        g_free(fallback);
    return *owned_label;
}

/* ------------------------------------------------------------------------ */
/* .vjd serialization                                                        */

static gchar *cue_key_string(GKeyFile *file, const gchar *group, const gchar *key,
                             const gchar *fallback)
{
    gchar *value = g_key_file_get_string(file, group, key, NULL);
    return value ? value : g_strdup(fallback);
}

static gint cue_key_int(GKeyFile *file, const gchar *group, const gchar *key,
                        gint fallback)
{
    GError *error = NULL;
    const gint value = g_key_file_get_integer(file, group, key, &error);
    if(error) {
        g_error_free(error);
        return fallback;
    }
    return value;
}

void director_cue_lists_save(GKeyFile *file, GPtrArray *lists)
{
    if(!file)
        return;
    const guint count = lists ? MIN(lists->len, (guint)DIRECTOR_CUE_MAX_LISTS) : 0;
    g_key_file_set_integer(file, "Show", "cue-lists", (gint)count);
    for(guint l = 0; l < count; l++) {
        DirectorCueList *list = g_ptr_array_index(lists, l);
        const guint cues = MIN(list->cues->len, (guint)DIRECTOR_CUE_MAX_CUES);
        gchar *group = g_strdup_printf("Cue List %u", l);
        g_key_file_set_string(file, group, "name", list->name ? list->name : "");
        g_key_file_set_integer(file, group, "cues", (gint)cues);
        g_free(group);
        for(guint c = 0; c < cues; c++) {
            const DirectorCue *cue = g_ptr_array_index(list->cues, c);
            group = g_strdup_printf("Cue List %u Cue %u", l, c);
            g_key_file_set_string(file, group, "type", director_cue_type_name(cue->type));
            g_key_file_set_string(file, group, "label", cue->label ? cue->label : "");
            switch(cue->type) {
                case DIRECTOR_CUE_VIMS:
                    g_key_file_set_string(file, group, "instance",
                                          cue->instance ? cue->instance : DIRECTOR_CUE_TARGET_ALL);
                    g_key_file_set_integer(file, group, "selector", cue->selector);
                    g_key_file_set_string(file, group, "args", cue->args ? cue->args : "");
                    break;
                case DIRECTOR_CUE_WAIT:
                    g_key_file_set_integer(file, group, "duration-ms", cue->duration_ms);
                    break;
                case DIRECTOR_CUE_TRIGGER:
                    g_key_file_set_string(file, group, "event", director_cue_event_name(cue->event));
                    g_key_file_set_string(file, group, "instance",
                                          cue->instance ? cue->instance : DIRECTOR_CUE_TARGET_ALL);
                    g_key_file_set_string(file, group, "compare",
                                          director_cue_compare_name(cue->compare));
                    g_key_file_set_integer(file, group, "value", cue->value);
                    g_key_file_set_integer(file, group, "timeout-ms", cue->duration_ms);
                    g_key_file_set_string(file, group, "target", cue->target ? cue->target : "");
                    break;
                case DIRECTOR_CUE_GOTO:
                case DIRECTOR_CUE_CALL:
                    g_key_file_set_string(file, group, "target", cue->target ? cue->target : "");
                    break;
                case DIRECTOR_CUE_COMPUTED_GOTO:
                    g_key_file_set_string(file, group, "operand", cue->operand ? cue->operand : "$e");
                    g_key_file_set_string(file, group, "table", cue->table ? cue->table : "");
                    break;
                case DIRECTOR_CUE_SET:
                case DIRECTOR_CUE_ADD:
                    g_key_file_set_integer(file, group, "register", cue->reg);
                    g_key_file_set_string(file, group, "operand", cue->operand ? cue->operand : "0");
                    break;
                default:
                    break;
            }
            g_free(group);
        }
    }
}

static gchar *cue_unique_list_name(GPtrArray *lists, const gchar *name)
{
    if(!director_cue_lists_find(lists, name))
        return g_strdup(name);
    for(guint n = 2; n < 100000; n++) {
        gchar *candidate = g_strdup_printf("%s (%u)", name, n);
        if(!director_cue_lists_find(lists, candidate))
            return candidate;
        g_free(candidate);
    }
    return g_strdup_printf("%s (%08x)", name, g_random_int());
}

void director_cue_lists_load(GKeyFile *file, GPtrArray *lists)
{
    if(!file || !lists)
        return;
    const gint count = CLAMP(cue_key_int(file, "Show", "cue-lists", 0), 0, DIRECTOR_CUE_MAX_LISTS);
    for(gint l = 0; l < count; l++) {
        gchar *group = g_strdup_printf("Cue List %d", l);
        if(!g_key_file_has_group(file, group)) {
            g_free(group);
            continue;
        }
        gchar *fallback = g_strdup_printf("Cues %d", l + 1);
        gchar *name = cue_key_string(file, group, "name", fallback);
        g_strstrip(name);
        if(!*name) {
            g_free(name);
            name = g_strdup(fallback);
        }
        gchar *unique = cue_unique_list_name(lists, name);
        DirectorCueList *list = director_cue_list_new(unique);
        g_free(unique);
        g_free(name);
        g_free(fallback);
        const gint cues = CLAMP(cue_key_int(file, group, "cues", 0), 0, DIRECTOR_CUE_MAX_CUES);
        g_free(group);
        for(gint c = 0; c < cues; c++) {
            group = g_strdup_printf("Cue List %d Cue %d", l, c);
            gchar *type_name = cue_key_string(file, group, "type", "");
            gboolean known = FALSE;
            const DirectorCueType type = director_cue_type_from_name(type_name, &known);
            g_free(type_name);
            if(!known) {
                g_free(group);
                continue;
            }
            DirectorCue *cue = director_cue_new(type);
            g_free(cue->label);
            cue->label = cue_key_string(file, group, "label", "");
            g_strstrip(cue->label);
            g_free(cue->instance);
            cue->instance = cue_key_string(file, group, "instance", DIRECTOR_CUE_TARGET_ALL);
            g_strstrip(cue->instance);
            cue->selector = CLAMP(cue_key_int(file, group, "selector", 1), 1, 999);
            g_free(cue->args);
            cue->args = cue_key_string(file, group, "args", "");
            cue->duration_ms = CLAMP(cue_key_int(file, group,
                                                 type == DIRECTOR_CUE_TRIGGER ? "timeout-ms" : "duration-ms",
                                                 type == DIRECTOR_CUE_WAIT ? 1000 : 0),
                                     0, 24 * 3600 * 1000);
            gchar *event = cue_key_string(file, group, "event", "go");
            cue->event = director_cue_event_from_name(event);
            g_free(event);
            gchar *compare = cue_key_string(file, group, "compare", "any");
            cue->compare = director_cue_compare_from_name(compare);
            g_free(compare);
            cue->value = cue_key_int(file, group, "value", 0);
            cue->reg = CLAMP(cue_key_int(file, group, "register", 0), 0, DIRECTOR_CUE_REGISTERS - 1);
            g_free(cue->operand);
            cue->operand = cue_key_string(file, group, "operand",
                                          type == DIRECTOR_CUE_COMPUTED_GOTO ? "$e" : "0");
            g_free(cue->target);
            cue->target = cue_key_string(file, group, "target", "");
            g_strstrip(cue->target);
            g_free(cue->table);
            cue->table = cue_key_string(file, group, "table", "");
            g_ptr_array_add(list->cues, cue);
            g_free(group);
        }
        g_ptr_array_add(lists, list);
    }
}

/* ------------------------------------------------------------------------ */
/* player                                                                    */

typedef struct {
    DirectorCueList *list;
    gint index;
} CueFrame;

typedef struct {
    gboolean seen;
    gint mode;
    gint id;
    gint frame;
    gint speed;
    gint rec_active;
    gint rec_done;
    gint seq_active;
    gint seq_slot;
    gint hit_seq;
    gint loops;
} CueWatch;

struct _DirectorCuePlayer {
    DirectorCueHost host;
    gpointer user_data;
    GPtrArray *lists;
    DirectorCueList *list;
    gint index;
    CueFrame stack[DIRECTOR_CUE_CALL_DEPTH];
    guint depth;
    gint regs[DIRECTOR_CUE_REGISTERS];
    gint event_value;
    gboolean active;
    gboolean in_run;
    gboolean finished;
    DirectorCuePlayerState state;
    gint64 wait_until_us;
    gint64 trigger_deadline_us;
    gint64 clock_us;
    gint64 clock_last_us;
    gint clock_seconds;
    guint tick_source;
    GHashTable *watches;
    gchar *message;
};

static void cue_log(DirectorCuePlayer *player, const gchar *format, ...) G_GNUC_PRINTF(2, 3);

static void cue_log(DirectorCuePlayer *player, const gchar *format, ...)
{
    va_list ap;
    va_start(ap, format);
    gchar *message = g_strdup_vprintf(format, ap);
    va_end(ap);
    if(player->host.log)
        player->host.log(message, player->user_data);
    g_free(message);
}

static void cue_changed(DirectorCuePlayer *player)
{
    if(player->host.changed)
        player->host.changed(player->user_data);
}

static void cue_set_message(DirectorCuePlayer *player, const gchar *message)
{
    g_free(player->message);
    player->message = message ? g_strdup(message) : NULL;
}

static const gchar *cue_list_name(const DirectorCueList *list)
{
    return list && list->name ? list->name : "?";
}

static gboolean cue_list_alive(const DirectorCuePlayer *player, const DirectorCueList *list)
{
    for(guint i = 0; list && player->lists && i < player->lists->len; i++)
        if(g_ptr_array_index(player->lists, i) == list)
            return TRUE;
    return FALSE;
}

static void cue_tick_stop(DirectorCuePlayer *player)
{
    if(player->tick_source) {
        g_source_remove(player->tick_source);
        player->tick_source = 0;
    }
}

static gboolean cue_tick(gpointer data);

static void cue_tick_start(DirectorCuePlayer *player)
{
    if(!player->tick_source)
        player->tick_source = g_timeout_add(CUE_TICK_MS, cue_tick, player);
}

DirectorCuePlayer *director_cue_player_new(const DirectorCueHost *host, gpointer user_data)
{
    DirectorCuePlayer *player = g_new0(DirectorCuePlayer, 1);
    if(host)
        player->host = *host;
    player->user_data = user_data;
    player->watches = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    return player;
}

void director_cue_player_free(DirectorCuePlayer *player)
{
    if(!player)
        return;
    cue_tick_stop(player);
    g_hash_table_destroy(player->watches);
    g_free(player->message);
    g_free(player);
}

static void cue_halt(DirectorCuePlayer *player)
{
    cue_tick_stop(player);
    player->active = FALSE;
    player->state = DIRECTOR_CUE_PLAYER_STOPPED;
    player->wait_until_us = 0;
    player->trigger_deadline_us = 0;
}

static void cue_clear(DirectorCuePlayer *player)
{
    cue_halt(player);
    player->list = NULL;
    player->index = 0;
    player->depth = 0;
    memset(player->regs, 0, sizeof(player->regs));
    player->event_value = 0;
    player->finished = FALSE;
    player->clock_us = 0;
    player->clock_seconds = 0;
    cue_set_message(player, NULL);
}

void director_cue_player_set_lists(DirectorCuePlayer *player, GPtrArray *lists)
{
    if(!player)
        return;
    cue_clear(player);
    player->lists = lists;
    g_hash_table_remove_all(player->watches);
    cue_changed(player);
}

static void cue_run(DirectorCuePlayer *player);

static void cue_start(DirectorCuePlayer *player)
{
    player->active = TRUE;
    player->finished = FALSE;
    player->state = DIRECTOR_CUE_PLAYER_RUNNING;
    player->clock_last_us = g_get_monotonic_time();
    cue_set_message(player, NULL);
    cue_tick_start(player);
    cue_run(player);
    cue_changed(player);
}

gboolean director_cue_player_play(DirectorCuePlayer *player, DirectorCueList *list, gint index)
{
    if(!player || !cue_list_alive(player, list))
        return FALSE;
    cue_halt(player);
    player->list = list;
    player->index = CLAMP(index, 0, (gint)list->cues->len);
    player->depth = 0;
    player->clock_us = 0;
    player->clock_seconds = 0;
    cue_log(player, "Cue player: start '%s' at cue %d", cue_list_name(list), player->index + 1);
    cue_start(player);
    return TRUE;
}

gboolean director_cue_player_resume(DirectorCuePlayer *player)
{
    if(!player || player->active || !cue_list_alive(player, player->list))
        return FALSE;
    if(player->finished || player->index >= (gint)player->list->cues->len) {
        if(player->depth == 0) {
            player->index = 0;
            player->clock_us = 0;
            player->clock_seconds = 0;
        }
    }
    cue_log(player, "Cue player: continue '%s' at cue %d",
            cue_list_name(player->list), player->index + 1);
    cue_start(player);
    return TRUE;
}

void director_cue_player_stop(DirectorCuePlayer *player)
{
    if(!player || !player->active)
        return;
    cue_halt(player);
    cue_set_message(player, "Stopped by operator");
    cue_log(player, "Cue player: stopped at '%s' cue %d",
            cue_list_name(player->list), player->index + 1);
    cue_changed(player);
}

void director_cue_player_reset(DirectorCuePlayer *player)
{
    if(!player)
        return;
    cue_clear(player);
    cue_changed(player);
}

static void cue_fail(DirectorCuePlayer *player, const gchar *format, ...) G_GNUC_PRINTF(2, 3);

static void cue_fail(DirectorCuePlayer *player, const gchar *format, ...)
{
    va_list ap;
    va_start(ap, format);
    gchar *message = g_strdup_vprintf(format, ap);
    va_end(ap);
    cue_halt(player);
    cue_set_message(player, message);
    cue_log(player, "Cue player stopped: %s", message);
    g_free(message);
}

static gboolean cue_eval(DirectorCuePlayer *player, const gchar *text, gint *value)
{
    const gint ref = cue_register_ref(text);
    if(ref == -1) {
        *value = player->event_value;
        return TRUE;
    }
    if(ref >= 0 && ref < DIRECTOR_CUE_REGISTERS) {
        *value = player->regs[ref];
        return TRUE;
    }
    return cue_parse_int(text, value);
}

static gchar *cue_expand_args(DirectorCuePlayer *player, const gchar *args)
{
    GString *out = g_string_new(NULL);
    for(const gchar *p = args ? args : ""; *p; p++) {
        if(*p == '$' && g_ascii_isdigit(p[1])) {
            g_string_append_printf(out, "%d", player->regs[p[1] - '0']);
            p++;
        }
        else if(*p == '$' && (p[1] == 'e' || p[1] == 'E')) {
            g_string_append_printf(out, "%d", player->event_value);
            p++;
        }
        else if(*p == '$' && p[1] == '$') {
            g_string_append_c(out, '$');
            p++;
        }
        else if(*p == ';' || *p == '\n' || *p == '\r')
            g_string_append_c(out, ' ');
        else
            g_string_append_c(out, *p);
    }
    return g_strstrip(g_string_free(out, FALSE));
}

static void cue_jump(DirectorCuePlayer *player, const DirectorCue *cue, const gchar *label)
{
    const gint target = director_cue_list_find_label(player->list, label);
    if(target < 0) {
        cue_log(player, "Cue player: '%s' cue %d: label '%s' does not exist in this list; continuing",
                cue_list_name(player->list), player->index + 1, label ? label : "");
        player->index++;
        return;
    }
    (void)cue;
    player->index = target;
}

static void cue_finish(DirectorCuePlayer *player)
{
    cue_halt(player);
    player->finished = TRUE;
    cue_set_message(player, "Finished");
    cue_log(player, "Cue player: '%s' finished", cue_list_name(player->list));
}

static void cue_execute(DirectorCuePlayer *player, DirectorCue *cue, gint64 now)
{
    switch(cue->type) {
        case DIRECTOR_CUE_VIMS: {
            const gint selector = CLAMP(cue->selector, 0, 999);
            gchar *args = cue_expand_args(player, cue->args);
            gchar *message = g_strdup_printf("%03d:%s;", selector, args);
            const gboolean all = cue_target_is_all(cue->instance);
            const guint sent = player->host.send_vims ?
                player->host.send_vims(all ? NULL : cue->instance, message, player->user_data) : 0;
            if(sent == 0)
                cue_log(player, "Cue player: %s not sent: %s", message,
                        all ? "no engine is connected" : "the target engine is not connected or missing");
            g_free(message);
            g_free(args);
            player->index++;
            break;
        }
        case DIRECTOR_CUE_WAIT:
            if(cue->duration_ms <= 0) {
                player->index++;
                break;
            }
            player->state = DIRECTOR_CUE_PLAYER_WAITING;
            player->wait_until_us = now + (gint64)cue->duration_ms * 1000;
            break;
        case DIRECTOR_CUE_TRIGGER:
            player->state = DIRECTOR_CUE_PLAYER_TRIGGER;
            player->trigger_deadline_us = cue->duration_ms > 0 ?
                now + (gint64)cue->duration_ms * 1000 : 0;
            break;
        case DIRECTOR_CUE_GOTO:
            cue_jump(player, cue, cue->target);
            break;
        case DIRECTOR_CUE_COMPUTED_GOTO: {
            gint value = 0;
            const gchar *operand = cue->operand && *cue->operand ? cue->operand : "$e";
            if(!cue_eval(player, operand, &value)) {
                cue_log(player, "Cue player: '%s' cue %d: invalid value '%s'; continuing",
                        cue_list_name(player->list), player->index + 1, operand);
                player->index++;
                break;
            }
            gchar *label = NULL;
            director_cue_table_lookup(cue->table, value, &label);
            if(label)
                cue_jump(player, cue, label);
            else
                player->index++;
            g_free(label);
            break;
        }
        case DIRECTOR_CUE_SET:
        case DIRECTOR_CUE_ADD: {
            gint value = 0;
            const gint reg = CLAMP(cue->reg, 0, DIRECTOR_CUE_REGISTERS - 1);
            if(!cue_eval(player, cue->operand, &value))
                cue_log(player, "Cue player: '%s' cue %d: invalid value '%s'; register unchanged",
                        cue_list_name(player->list), player->index + 1,
                        cue->operand ? cue->operand : "");
            else if(cue->type == DIRECTOR_CUE_SET)
                player->regs[reg] = value;
            else
                player->regs[reg] = (gint)CLAMP((gint64)player->regs[reg] + value,
                                                (gint64)G_MININT, (gint64)G_MAXINT);
            player->index++;
            break;
        }
        case DIRECTOR_CUE_CALL: {
            DirectorCueList *scene = director_cue_lists_find(player->lists, cue->target);
            if(!scene) {
                cue_log(player, "Cue player: '%s' cue %d: scene '%s' does not exist; continuing",
                        cue_list_name(player->list), player->index + 1,
                        cue->target ? cue->target : "");
                player->index++;
                break;
            }
            if(player->depth >= DIRECTOR_CUE_CALL_DEPTH) {
                cue_fail(player, "'%s' cue %d: scene calls nested deeper than %d",
                         cue_list_name(player->list), player->index + 1, DIRECTOR_CUE_CALL_DEPTH);
                break;
            }
            player->stack[player->depth].list = player->list;
            player->stack[player->depth].index = player->index + 1;
            player->depth++;
            player->list = scene;
            player->index = 0;
            break;
        }
        case DIRECTOR_CUE_RETURN:
            if(player->depth == 0) {
                cue_finish(player);
                break;
            }
            player->depth--;
            player->list = player->stack[player->depth].list;
            player->index = player->stack[player->depth].index;
            break;
        case DIRECTOR_CUE_STOP:
        default:
            player->index++;
            cue_halt(player);
            cue_set_message(player, "Stopped by cue");
            cue_log(player, "Cue player: stopped by cue in '%s'", cue_list_name(player->list));
            break;
    }
}

static void cue_run(DirectorCuePlayer *player)
{
    if(!player->active || player->in_run)
        return;
    player->in_run = TRUE;
    guint steps = 0;
    while(player->active) {
        const gint64 now = g_get_monotonic_time();
        if(!cue_list_alive(player, player->list)) {
            cue_fail(player, "the running cue list no longer exists");
            break;
        }
        if(player->state == DIRECTOR_CUE_PLAYER_WAITING) {
            if(now < player->wait_until_us)
                break;
            player->state = DIRECTOR_CUE_PLAYER_RUNNING;
            player->index++;
            continue;
        }
        if(player->state == DIRECTOR_CUE_PLAYER_TRIGGER) {
            if(player->trigger_deadline_us <= 0 || now < player->trigger_deadline_us)
                break;
            player->state = DIRECTOR_CUE_PLAYER_RUNNING;
            player->trigger_deadline_us = 0;
            const DirectorCue *cue = player->index < (gint)player->list->cues->len ?
                g_ptr_array_index(player->list->cues, player->index) : NULL;
            if(cue && cue->target && *cue->target)
                cue_jump(player, cue, cue->target);
            else
                player->index++;
            continue;
        }
        if(player->index < 0)
            player->index = 0;
        if(player->index >= (gint)player->list->cues->len) {
            if(player->depth > 0) {
                player->depth--;
                player->list = player->stack[player->depth].list;
                player->index = player->stack[player->depth].index;
                continue;
            }
            cue_finish(player);
            break;
        }
        if(++steps > DIRECTOR_CUE_STEP_BUDGET) {
            cue_fail(player, "'%s' cue %d: %d cues ran without a wait or trigger; "
                     "a loop needs a wait or trigger inside it",
                     cue_list_name(player->list), player->index + 1, DIRECTOR_CUE_STEP_BUDGET);
            break;
        }
        DirectorCue *cue = g_ptr_array_index(player->list->cues, player->index);
        cue_execute(player, cue, now);
    }
    player->in_run = FALSE;
}

static void cue_raise(DirectorCuePlayer *player, const gchar *instance_id,
                      DirectorCueEvent event, gint value)
{
    if(!player->active || player->in_run || player->state != DIRECTOR_CUE_PLAYER_TRIGGER ||
       !cue_list_alive(player, player->list) ||
       player->index < 0 || player->index >= (gint)player->list->cues->len)
        return;
    const DirectorCue *cue = g_ptr_array_index(player->list->cues, player->index);
    if(cue->type != DIRECTOR_CUE_TRIGGER || cue->event != event)
        return;
    if(director_cue_event_has_source(event) && !cue_target_is_all(cue->instance) &&
       g_strcmp0(cue->instance, instance_id) != 0)
        return;
    if(!cue_compare(cue->compare, value, cue->value))
        return;
    player->event_value = value;
    player->state = DIRECTOR_CUE_PLAYER_RUNNING;
    player->trigger_deadline_us = 0;
    player->index++;
    cue_run(player);
    cue_changed(player);
}

static gboolean cue_tick(gpointer data)
{
    DirectorCuePlayer *player = data;
    if(!player->active) {
        player->tick_source = 0;
        return G_SOURCE_REMOVE;
    }
    const gint64 now = g_get_monotonic_time();
    if(player->clock_last_us > 0 && now > player->clock_last_us)
        player->clock_us += now - player->clock_last_us;
    player->clock_last_us = now;
    const gint seconds = (gint)MIN(player->clock_us / G_USEC_PER_SEC, (gint64)G_MAXINT);
    const DirectorCuePlayerState before_state = player->state;
    const DirectorCueList *before_list = player->list;
    const gint before_index = player->index;
    if(seconds != player->clock_seconds) {
        player->clock_seconds = seconds;
        cue_raise(player, NULL, DIRECTOR_CUE_EVENT_TIMER, seconds);
    }
    cue_run(player);
    if(!player->active || before_state != player->state ||
       before_list != player->list || before_index != player->index)
        cue_changed(player);
    if(!player->active) {
        player->tick_source = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

void director_cue_player_go(DirectorCuePlayer *player, gint value)
{
    if(!player)
        return;
    if(!player->active) {
        director_cue_player_resume(player);
        return;
    }
    cue_raise(player, NULL, DIRECTOR_CUE_EVENT_GO, value);
}

typedef struct {
    DirectorCueEvent event;
    gint value;
} CuePending;

void director_cue_player_status(DirectorCuePlayer *player, const gchar *instance_id,
                                const gint *tokens, guint n_tokens)
{
    if(!player || !instance_id || !tokens || n_tokens < CUE_STATUS_BASE_MIN)
        return;
    CueWatch *watch = g_hash_table_lookup(player->watches, instance_id);
    if(!watch) {
        watch = g_new0(CueWatch, 1);
        g_hash_table_insert(player->watches, g_strdup(instance_id), watch);
    }

    const gint mode = tokens[CUE_STATUS_MODE];
    const gint id = tokens[CUE_STATUS_ID];
    const gint frame = tokens[CUE_STATUS_FRAME];
    const gint speed = tokens[CUE_STATUS_SPEED];
    const gint rec_active = tokens[CUE_STATUS_REC_ACTIVE];
    const gint rec_done = tokens[CUE_STATUS_REC_DONE];
    const gint seq_active = tokens[CUE_STATUS_SEQ_ACTIVE];
    const gint seq_slot = tokens[CUE_STATUS_SEQ_SLOT];
    const gboolean has_beat = n_tokens > CUE_STATUS_BEAT_HIT_SEQ;
    const gint hit_seq = has_beat ? tokens[CUE_STATUS_BEAT_HIT_SEQ] : 0;
    const gboolean beat_enabled = has_beat && tokens[CUE_STATUS_BEAT_ENABLED] != 0;
    const gint bass = has_beat ? tokens[CUE_STATUS_BEAT_BASS] : 0;
    const gboolean sample_mode = mode == CUE_MODE_SAMPLE || mode == CUE_MODE_PATTERN;

    CuePending pending[8];
    guint n_pending = 0;
    if(watch->seen) {
        if(mode != watch->mode || id != watch->id) {
            watch->loops = 0;
            if(sample_mode)
                pending[n_pending++] = (CuePending){ DIRECTOR_CUE_EVENT_SAMPLE, id };
            else if(mode == CUE_MODE_STREAM)
                pending[n_pending++] = (CuePending){ DIRECTOR_CUE_EVENT_STREAM, id };
        }
        else if(sample_mode) {
            gboolean edge = FALSE;
            if(speed != 0 && watch->speed != 0 && ((speed > 0) != (watch->speed > 0)))
                edge = TRUE;
            else if(speed > 0 && frame < watch->frame)
                edge = TRUE;
            else if(speed < 0 && frame > watch->frame)
                edge = TRUE;
            if(edge) {
                if(watch->loops < G_MAXINT)
                    watch->loops++;
                pending[n_pending++] = (CuePending){ DIRECTOR_CUE_EVENT_LOOP, watch->loops };
            }
        }
        if(seq_active && (!watch->seq_active || seq_slot != watch->seq_slot))
            pending[n_pending++] = (CuePending){ DIRECTOR_CUE_EVENT_SEQUENCE, seq_slot };
        else if(!seq_active && watch->seq_active)
            pending[n_pending++] = (CuePending){ DIRECTOR_CUE_EVENT_SEQUENCE, -1 };
        if(watch->rec_active && !rec_active)
            pending[n_pending++] = (CuePending){ DIRECTOR_CUE_EVENT_RECORDER, watch->rec_done };
        if(beat_enabled && hit_seq != watch->hit_seq)
            pending[n_pending++] = (CuePending){ DIRECTOR_CUE_EVENT_BEAT, bass };
    }
    pending[n_pending++] = (CuePending){ DIRECTOR_CUE_EVENT_FRAME, frame };

    watch->seen = TRUE;
    watch->mode = mode;
    watch->id = id;
    watch->frame = frame;
    watch->speed = speed;
    watch->rec_active = rec_active;
    watch->rec_done = rec_done;
    watch->seq_active = seq_active;
    watch->seq_slot = seq_slot;
    watch->hit_seq = hit_seq;

    /* The watch is not touched below: raising an event runs cues. */
    for(guint i = 0; i < n_pending; i++)
        cue_raise(player, instance_id, pending[i].event, pending[i].value);
}

void director_cue_player_forget_instance(DirectorCuePlayer *player, const gchar *instance_id)
{
    if(player && instance_id)
        g_hash_table_remove(player->watches, instance_id);
}

static gint cue_find_pointer(const DirectorCueList *list, gconstpointer cue)
{
    for(guint i = 0; list && cue && i < list->cues->len; i++)
        if(g_ptr_array_index(list->cues, i) == cue)
            return (gint)i;
    return -1;
}

void director_cue_player_anchor(const DirectorCuePlayer *player,
                                DirectorCuePlayerAnchor *anchor)
{
    memset(anchor, 0, sizeof(*anchor));
    if(!player || !cue_list_alive(player, player->list))
        return;
    if(player->index >= 0 && player->index < (gint)player->list->cues->len)
        anchor->current = g_ptr_array_index(player->list->cues, player->index);
    for(guint i = 0; i < player->depth; i++) {
        const DirectorCueList *list = player->stack[i].list;
        const gint call = player->stack[i].index - 1;
        if(cue_list_alive(player, list) && call >= 0 && call < (gint)list->cues->len)
            anchor->calls[i] = g_ptr_array_index(list->cues, call);
    }
}

void director_cue_player_lists_changed(DirectorCuePlayer *player,
                                       const DirectorCuePlayerAnchor *anchor)
{
    if(!player)
        return;
    gboolean valid = !player->list || cue_list_alive(player, player->list);
    for(guint i = 0; valid && i < player->depth; i++)
        valid = cue_list_alive(player, player->stack[i].list);
    if(!valid) {
        if(player->active)
            cue_log(player, "Cue player: the running cue list was removed; player reset");
        cue_clear(player);
        cue_changed(player);
        return;
    }
    gboolean current_moved = FALSE;
    if(player->list) {
        const gint found = anchor ? cue_find_pointer(player->list, anchor->current) : -1;
        if(found >= 0)
            player->index = found;
        else if(anchor && anchor->current)
            current_moved = TRUE;
        player->index = CLAMP(player->index, 0, (gint)player->list->cues->len);
    }
    for(guint i = 0; i < player->depth; i++) {
        const gint found = anchor ? cue_find_pointer(player->stack[i].list, anchor->calls[i]) : -1;
        if(found >= 0)
            player->stack[i].index = found + 1;
        player->stack[i].index = CLAMP(player->stack[i].index, 0,
                                       (gint)player->stack[i].list->cues->len);
    }
    /* A wait or trigger whose cue was removed, replaced or changed type runs
     * the cue now at its position afresh. */
    if(player->active && player->list &&
       player->state != DIRECTOR_CUE_PLAYER_RUNNING) {
        const DirectorCue *cue = player->index < (gint)player->list->cues->len ?
            g_ptr_array_index(player->list->cues, player->index) : NULL;
        const DirectorCueType expected = player->state == DIRECTOR_CUE_PLAYER_WAITING ?
            DIRECTOR_CUE_WAIT : DIRECTOR_CUE_TRIGGER;
        if(current_moved || !cue || cue->type != expected) {
            player->state = DIRECTOR_CUE_PLAYER_RUNNING;
            player->wait_until_us = 0;
            player->trigger_deadline_us = 0;
        }
    }
    cue_changed(player);
}

gboolean director_cue_player_active(const DirectorCuePlayer *player)
{
    return player && player->active;
}

DirectorCuePlayerState director_cue_player_state(const DirectorCuePlayer *player)
{
    return player ? player->state : DIRECTOR_CUE_PLAYER_STOPPED;
}

DirectorCueList *director_cue_player_list(const DirectorCuePlayer *player)
{
    return player && cue_list_alive(player, player->list) ? player->list : NULL;
}

gint director_cue_player_index(const DirectorCuePlayer *player)
{
    return player ? player->index : -1;
}

gint director_cue_player_register(const DirectorCuePlayer *player, gint index)
{
    if(!player || index < 0 || index >= DIRECTOR_CUE_REGISTERS)
        return 0;
    return player->regs[index];
}

gint director_cue_player_event_value(const DirectorCuePlayer *player)
{
    return player ? player->event_value : 0;
}

guint director_cue_player_depth(const DirectorCuePlayer *player)
{
    return player ? player->depth : 0;
}

gchar *director_cue_player_describe(const DirectorCuePlayer *player)
{
    if(!player)
        return g_strdup("");
    const gint seconds = player->clock_seconds;
    gchar *clock = g_strdup_printf("clock %02d:%02d", seconds / 60, seconds % 60);
    gchar *where = player->list ?
        g_strdup_printf("'%s' cue %d%s", cue_list_name(player->list), player->index + 1,
                        player->depth > 0 ? " (in scene)" : "") :
        g_strdup("no cue list");
    gchar *text = NULL;
    const gint64 now = g_get_monotonic_time();
    if(!player->active) {
        text = g_strdup_printf("%s · %s · %s",
                               player->message ? player->message : "Stopped", where, clock);
    }
    else if(player->state == DIRECTOR_CUE_PLAYER_WAITING) {
        const gdouble left = MAX(0.0, (gdouble)(player->wait_until_us - now) / G_USEC_PER_SEC);
        text = g_strdup_printf("Waiting %.1f s · %s · %s", left, where, clock);
    }
    else if(player->state == DIRECTOR_CUE_PLAYER_TRIGGER) {
        const DirectorCue *cue = player->list && player->index < (gint)player->list->cues->len ?
            g_ptr_array_index(player->list->cues, player->index) : NULL;
        gchar *timeout = player->trigger_deadline_us > 0 ?
            g_strdup_printf(" · timeout in %.1f s",
                            MAX(0.0, (gdouble)(player->trigger_deadline_us - now) / G_USEC_PER_SEC)) :
            g_strdup("");
        text = g_strdup_printf("Waiting for %s%s · %s · %s",
                               cue ? director_cue_event_title(cue->event) : "event",
                               timeout, where, clock);
        g_free(timeout);
    }
    else {
        text = g_strdup_printf("Running · %s · %s", where, clock);
    }
    g_free(where);
    g_free(clock);
    return text;
}
