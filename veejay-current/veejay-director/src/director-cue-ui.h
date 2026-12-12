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
#ifndef VEEJAY_DIRECTOR_CUE_UI_H
#define VEEJAY_DIRECTOR_CUE_UI_H

/* Cues page: cue list editor, cue player controls and the engine status
 * readers that feed the player with events. */

#include <gtk/gtk.h>
#include "director-model.h"

G_BEGIN_DECLS

typedef struct _DirectorCueUi DirectorCueUi;

typedef struct {
    DirectorShow *(*get_show)(gpointer user_data);
    void (*log)(const gchar *message, gpointer user_data);
    void (*mark_dirty)(gpointer user_data);
} DirectorCueUiHost;

DirectorCueUi *director_cue_ui_new(GtkWindow *parent,
                                   const DirectorCueUiHost *host,
                                   gpointer user_data);
GtkWidget *director_cue_ui_widget(DirectorCueUi *ui);
/* The host replaced its show: stop the player and rebind to the new show. */
void director_cue_ui_show_changed(DirectorCueUi *ui);
/* Stop the player and close status streams; the UI stays inert afterwards. */
void director_cue_ui_shutdown(DirectorCueUi *ui);

G_END_DECLS

#endif
