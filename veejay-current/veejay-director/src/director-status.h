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
#ifndef VEEJAY_DIRECTOR_STATUS_H
#define VEEJAY_DIRECTOR_STATUS_H

/* Engine status stream reader.  A VeeJay engine pushes one status line per
 * rendered frame to every client of its status port (control port + 1):
 * "V" + four length digits + "S" + space separated integers.  The reader
 * runs entirely on the GLib main loop with non-blocking GIO; it reconnects
 * with a backoff while reconnecting is allowed. */

#include <glib.h>

G_BEGIN_DECLS

#define DIRECTOR_STATUS_MAX_TOKENS 512

typedef struct _DirectorStatusReader DirectorStatusReader;

typedef void (*DirectorStatusFunc)(const gchar *instance_id,
                                   const gint *tokens,
                                   guint n_tokens,
                                   gpointer user_data);

DirectorStatusReader *director_status_reader_new(const gchar *instance_id,
                                                 const gchar *host,
                                                 gint control_port,
                                                 DirectorStatusFunc callback,
                                                 gpointer user_data);
void director_status_reader_free(DirectorStatusReader *reader);
/* Reconnect attempts happen only while allowed (the engine is reachable). */
void director_status_reader_set_allowed(DirectorStatusReader *reader, gboolean allowed);
gboolean director_status_reader_matches(const DirectorStatusReader *reader,
                                        const gchar *host, gint control_port);
gboolean director_status_reader_connected(const DirectorStatusReader *reader);
gint64 director_status_reader_last_frame_us(const DirectorStatusReader *reader);

G_END_DECLS

#endif
