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
#ifndef VEEJAY_DIRECTOR_CUE_H
#define VEEJAY_DIRECTOR_CUE_H

/* Cue lists: an ordered, event-driven program per show.  The model and its
 * .vjd serialization live here together with the cue player, a small state
 * machine that runs on the GLib main loop.  The player never blocks: waits
 * and triggers park it until a timer tick or an engine event moves it on. */

#include <glib.h>

G_BEGIN_DECLS

#define DIRECTOR_CUE_REGISTERS        10
#define DIRECTOR_CUE_CALL_DEPTH       16
#define DIRECTOR_CUE_STEP_BUDGET      2000
#define DIRECTOR_CUE_MAX_LISTS        256
#define DIRECTOR_CUE_MAX_CUES         4096
#define DIRECTOR_CUE_TARGET_ALL       "*"

typedef enum {
    DIRECTOR_CUE_VIMS = 0,
    DIRECTOR_CUE_WAIT,
    DIRECTOR_CUE_TRIGGER,
    DIRECTOR_CUE_GOTO,
    DIRECTOR_CUE_COMPUTED_GOTO,
    DIRECTOR_CUE_SET,
    DIRECTOR_CUE_ADD,
    DIRECTOR_CUE_CALL,
    DIRECTOR_CUE_RETURN,
    DIRECTOR_CUE_STOP,
    DIRECTOR_CUE_TYPE_COUNT
} DirectorCueType;

typedef enum {
    DIRECTOR_CUE_EVENT_GO = 0,
    DIRECTOR_CUE_EVENT_TIMER,
    DIRECTOR_CUE_EVENT_BEAT,
    DIRECTOR_CUE_EVENT_SAMPLE,
    DIRECTOR_CUE_EVENT_STREAM,
    DIRECTOR_CUE_EVENT_LOOP,
    DIRECTOR_CUE_EVENT_FRAME,
    DIRECTOR_CUE_EVENT_SEQUENCE,
    DIRECTOR_CUE_EVENT_RECORDER,
    DIRECTOR_CUE_EVENT_COUNT
} DirectorCueEvent;

typedef enum {
    DIRECTOR_CUE_COMPARE_ANY = 0,
    DIRECTOR_CUE_COMPARE_EQ,
    DIRECTOR_CUE_COMPARE_NE,
    DIRECTOR_CUE_COMPARE_GT,
    DIRECTOR_CUE_COMPARE_GE,
    DIRECTOR_CUE_COMPARE_LT,
    DIRECTOR_CUE_COMPARE_LE,
    DIRECTOR_CUE_COMPARE_COUNT
} DirectorCueCompare;

typedef struct {
    DirectorCueType type;
    gchar *label;          /* optional jump target name */
    gchar *instance;       /* VIMS target / trigger source; "" or "*" = all */
    gint selector;         /* VIMS selector */
    gchar *args;           /* VIMS arguments; $0..$9 and $e are substituted */
    gint duration_ms;      /* WAIT duration, TRIGGER timeout (0 = none) */
    DirectorCueEvent event;
    DirectorCueCompare compare;
    gint value;            /* TRIGGER comparison value */
    gint reg;              /* SET / ADD register */
    gchar *operand;        /* SET / ADD value, COMPUTED_GOTO selector value */
    gchar *target;         /* GOTO label, TRIGGER timeout label, CALL list */
    gchar *table;          /* COMPUTED_GOTO label table */
} DirectorCue;

typedef struct {
    gchar *name;
    GPtrArray *cues;       /* DirectorCue* */
} DirectorCueList;

const gchar *director_cue_type_name(DirectorCueType type);      /* stable key */
const gchar *director_cue_type_title(DirectorCueType type);     /* UI text */
DirectorCueType director_cue_type_from_name(const gchar *name, gboolean *ok);
const gchar *director_cue_event_name(DirectorCueEvent event);
const gchar *director_cue_event_title(DirectorCueEvent event);
DirectorCueEvent director_cue_event_from_name(const gchar *name);
gboolean director_cue_event_has_source(DirectorCueEvent event);
const gchar *director_cue_compare_name(DirectorCueCompare compare);
const gchar *director_cue_compare_symbol(DirectorCueCompare compare);
DirectorCueCompare director_cue_compare_from_name(const gchar *name);

DirectorCue *director_cue_new(DirectorCueType type);
DirectorCue *director_cue_copy(const DirectorCue *cue);
void director_cue_free(DirectorCue *cue);
gchar *director_cue_describe(const DirectorCue *cue);

DirectorCueList *director_cue_list_new(const gchar *name);
void director_cue_list_free(DirectorCueList *list);
gint director_cue_list_find_label(const DirectorCueList *list, const gchar *label);

GPtrArray *director_cue_lists_new(void);
DirectorCueList *director_cue_lists_find(GPtrArray *lists, const gchar *name);
void director_cue_lists_save(GKeyFile *file, GPtrArray *lists);
void director_cue_lists_load(GKeyFile *file, GPtrArray *lists);

/* Value expressions: an integer literal, $0..$9 (register) or $e (value of
 * the event that released the last trigger). */
gboolean director_cue_expression_valid(const gchar *text);

/* Look up a label in a computed-goto table for a selector value. */
const gchar *director_cue_table_lookup(const gchar *table, gint value,
                                       gchar **owned_label);

typedef struct _DirectorCuePlayer DirectorCuePlayer;

typedef struct {
    /* Send a complete VIMS message ("NNN:args;") to one instance, or to every
     * connected instance when instance_id is NULL.  Returns how many engines
     * accepted the message for sending. */
    guint (*send_vims)(const gchar *instance_id, const gchar *message,
                       gpointer user_data);
    void (*log)(const gchar *message, gpointer user_data);
    /* Position, run state or registers changed. */
    void (*changed)(gpointer user_data);
} DirectorCueHost;

typedef enum {
    DIRECTOR_CUE_PLAYER_STOPPED = 0,
    DIRECTOR_CUE_PLAYER_RUNNING,
    DIRECTOR_CUE_PLAYER_WAITING,
    DIRECTOR_CUE_PLAYER_TRIGGER
} DirectorCuePlayerState;

DirectorCuePlayer *director_cue_player_new(const DirectorCueHost *host,
                                           gpointer user_data);
void director_cue_player_free(DirectorCuePlayer *player);
void director_cue_player_set_lists(DirectorCuePlayer *player, GPtrArray *lists);
gboolean director_cue_player_play(DirectorCuePlayer *player,
                                  DirectorCueList *list, gint index);
gboolean director_cue_player_resume(DirectorCuePlayer *player);
void director_cue_player_stop(DirectorCuePlayer *player);
void director_cue_player_reset(DirectorCuePlayer *player);
void director_cue_player_go(DirectorCuePlayer *player, gint value);
void director_cue_player_status(DirectorCuePlayer *player,
                                const gchar *instance_id,
                                const gint *tokens, guint n_tokens);
void director_cue_player_forget_instance(DirectorCuePlayer *player,
                                         const gchar *instance_id);
/* Edits move cues around under a running player.  Take an anchor before
 * changing a list and pass it afterwards: the player follows its current cue
 * and the scene calls on its stack to their new positions.  A current cue
 * that was removed or replaced runs again from its position.  Anchors are
 * only compared by address, never dereferenced. */
typedef struct {
    gconstpointer current;
    gconstpointer calls[DIRECTOR_CUE_CALL_DEPTH];
} DirectorCuePlayerAnchor;

void director_cue_player_anchor(const DirectorCuePlayer *player,
                                DirectorCuePlayerAnchor *anchor);
void director_cue_player_lists_changed(DirectorCuePlayer *player,
                                       const DirectorCuePlayerAnchor *anchor);

gboolean director_cue_player_active(const DirectorCuePlayer *player);
DirectorCuePlayerState director_cue_player_state(const DirectorCuePlayer *player);
DirectorCueList *director_cue_player_list(const DirectorCuePlayer *player);
gint director_cue_player_index(const DirectorCuePlayer *player);
gint director_cue_player_register(const DirectorCuePlayer *player, gint index);
gint director_cue_player_event_value(const DirectorCuePlayer *player);
guint director_cue_player_depth(const DirectorCuePlayer *player);
gchar *director_cue_player_describe(const DirectorCuePlayer *player);

G_END_DECLS

#endif
