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

#include "director-status.h"

#include <gio/gio.h>
#include <string.h>

#define DIRECTOR_STATUS_PORT_OFFSET   1
#define DIRECTOR_STATUS_HEADER_LEN    6
#define DIRECTOR_STATUS_BUFFER_MAX    (64 * 1024)
#define DIRECTOR_STATUS_CONNECT_S     3
#define DIRECTOR_STATUS_RETRY_MIN_MS  1000
#define DIRECTOR_STATUS_RETRY_MAX_MS  10000
#define DIRECTOR_STATUS_READS_PER_DISPATCH 16

typedef struct {
    DirectorStatusReader *reader;
    GCancellable *cancellable;
} DirectorStatusAttempt;

struct _DirectorStatusReader {
    gchar *instance_id;
    gchar *host;
    gint port;
    DirectorStatusFunc callback;
    gpointer user_data;
    GSocketClient *client;
    GCancellable *cancellable;
    GSocketConnection *connection;
    GSource *read_source;
    GByteArray *buffer;
    gint tokens[DIRECTOR_STATUS_MAX_TOKENS];
    guint retry_source;
    guint failures;
    gboolean allowed;
    gboolean connecting;
    gint64 last_frame_us;
};

static void director_status_try_connect(DirectorStatusReader *reader);

static void director_status_close(DirectorStatusReader *reader)
{
    if(reader->read_source) {
        g_source_destroy(reader->read_source);
        g_source_unref(reader->read_source);
        reader->read_source = NULL;
    }
    if(reader->connection) {
        g_io_stream_close(G_IO_STREAM(reader->connection), NULL, NULL);
        g_object_unref(reader->connection);
        reader->connection = NULL;
    }
    if(reader->buffer)
        g_byte_array_set_size(reader->buffer, 0);
}

static gboolean director_status_retry_cb(gpointer data)
{
    DirectorStatusReader *reader = data;
    reader->retry_source = 0;
    director_status_try_connect(reader);
    return G_SOURCE_REMOVE;
}

static void director_status_schedule_retry(DirectorStatusReader *reader)
{
    director_status_close(reader);
    if(reader->retry_source)
        return;
    guint delay = DIRECTOR_STATUS_RETRY_MIN_MS;
    for(guint i = 0; i < reader->failures && delay < DIRECTOR_STATUS_RETRY_MAX_MS; i++)
        delay *= 2;
    delay = MIN(delay, (guint)DIRECTOR_STATUS_RETRY_MAX_MS);
    if(reader->failures < 32)
        reader->failures++;
    reader->retry_source = g_timeout_add(delay, director_status_retry_cb, reader);
}

static gboolean director_status_parse_frame(DirectorStatusReader *reader,
                                            const guint8 *data, gsize length)
{
    guint n = 0;
    gsize i = 0;
    while(i < length && n < DIRECTOR_STATUS_MAX_TOKENS) {
        while(i < length && (data[i] == ' ' || data[i] == '\t' ||
                             data[i] == '\r' || data[i] == '\n'))
            i++;
        if(i >= length)
            break;
        gboolean negative = FALSE;
        if(data[i] == '-') {
            negative = TRUE;
            i++;
        }
        if(i >= length || !g_ascii_isdigit(data[i])) {
            /* not a number: skip the token */
            while(i < length && data[i] != ' ')
                i++;
            reader->tokens[n++] = 0;
            continue;
        }
        gint64 value = 0;
        while(i < length && g_ascii_isdigit(data[i])) {
            if(value < G_MAXINT)
                value = value * 10 + (data[i] - '0');
            i++;
        }
        while(i < length && data[i] != ' ')
            i++;
        value = MIN(value, (gint64)G_MAXINT);
        reader->tokens[n++] = (gint)(negative ? -value : value);
    }
    if(n == 0)
        return FALSE;
    reader->last_frame_us = g_get_monotonic_time();
    reader->failures = 0;
    if(reader->callback)
        reader->callback(reader->instance_id, reader->tokens, n, reader->user_data);
    return TRUE;
}

static gboolean director_status_header_valid(const guint8 *data, guint *length)
{
    if(data[0] != 'V' || data[DIRECTOR_STATUS_HEADER_LEN - 1] != 'S')
        return FALSE;
    guint value = 0;
    for(gint i = 1; i < DIRECTOR_STATUS_HEADER_LEN - 1; i++) {
        if(!g_ascii_isdigit(data[i]))
            return FALSE;
        value = value * 10 + (guint)(data[i] - '0');
    }
    *length = value;
    return TRUE;
}

static void director_status_parse(DirectorStatusReader *reader)
{
    GByteArray *buffer = reader->buffer;
    while(buffer->len >= DIRECTOR_STATUS_HEADER_LEN) {
        guint length = 0;
        if(!director_status_header_valid(buffer->data, &length)) {
            const guint8 *next = memchr(buffer->data + 1, 'V', buffer->len - 1);
            if(!next) {
                g_byte_array_set_size(buffer, 0);
                break;
            }
            g_byte_array_remove_range(buffer, 0, (guint)(next - buffer->data));
            continue;
        }
        if(buffer->len < DIRECTOR_STATUS_HEADER_LEN + length)
            break;
        director_status_parse_frame(reader, buffer->data + DIRECTOR_STATUS_HEADER_LEN, length);
        g_byte_array_remove_range(buffer, 0, DIRECTOR_STATUS_HEADER_LEN + length);
    }
    if(buffer->len > DIRECTOR_STATUS_BUFFER_MAX)
        g_byte_array_set_size(buffer, 0);
}

static gboolean director_status_readable(GObject *stream, gpointer data)
{
    DirectorStatusReader *reader = data;
    guint8 chunk[8192];
    for(gint i = 0; i < DIRECTOR_STATUS_READS_PER_DISPATCH; i++) {
        GError *error = NULL;
        const gssize n = g_pollable_input_stream_read_nonblocking(
            G_POLLABLE_INPUT_STREAM(stream), chunk, sizeof(chunk), NULL, &error);
        if(n > 0) {
            g_byte_array_append(reader->buffer, chunk, (guint)n);
            continue;
        }
        if(n < 0 && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK)) {
            g_error_free(error);
            break;
        }
        if(error)
            g_error_free(error);
        /* end of stream or socket error: the source is destroyed by the retry */
        g_source_unref(reader->read_source);
        reader->read_source = NULL;
        director_status_schedule_retry(reader);
        return G_SOURCE_REMOVE;
    }
    director_status_parse(reader);
    return G_SOURCE_CONTINUE;
}

static void director_status_connected(GObject *source, GAsyncResult *result, gpointer data)
{
    DirectorStatusAttempt *attempt = data;
    GError *error = NULL;
    GSocketConnection *connection =
        g_socket_client_connect_to_host_finish(G_SOCKET_CLIENT(source), result, &error);
    if(g_cancellable_is_cancelled(attempt->cancellable)) {
        /* The reader is gone or restarted; it must not be touched. */
        if(connection) {
            g_io_stream_close(G_IO_STREAM(connection), NULL, NULL);
            g_object_unref(connection);
        }
        g_clear_error(&error);
        g_object_unref(attempt->cancellable);
        g_free(attempt);
        return;
    }
    DirectorStatusReader *reader = attempt->reader;
    g_object_unref(attempt->cancellable);
    g_free(attempt);
    g_clear_object(&reader->cancellable);
    reader->connecting = FALSE;
    if(!connection) {
        g_clear_error(&error);
        director_status_schedule_retry(reader);
        return;
    }
    GSocket *socket = g_socket_connection_get_socket(connection);
    if(socket)
        g_socket_set_timeout(socket, 0);
    GInputStream *input = g_io_stream_get_input_stream(G_IO_STREAM(connection));
    if(!G_IS_POLLABLE_INPUT_STREAM(input) ||
       !g_pollable_input_stream_can_poll(G_POLLABLE_INPUT_STREAM(input))) {
        g_io_stream_close(G_IO_STREAM(connection), NULL, NULL);
        g_object_unref(connection);
        director_status_schedule_retry(reader);
        return;
    }
    reader->connection = connection;
    g_byte_array_set_size(reader->buffer, 0);
    reader->read_source = g_pollable_input_stream_create_source(G_POLLABLE_INPUT_STREAM(input), NULL);
    g_source_set_callback(reader->read_source,
                          (GSourceFunc)(void (*)(void))director_status_readable,
                          reader, NULL);
    g_source_attach(reader->read_source, NULL);
}

static void director_status_try_connect(DirectorStatusReader *reader)
{
    if(!reader->allowed || reader->connecting || reader->connection || reader->retry_source)
        return;
    reader->connecting = TRUE;
    reader->cancellable = g_cancellable_new();
    DirectorStatusAttempt *attempt = g_new0(DirectorStatusAttempt, 1);
    attempt->reader = reader;
    attempt->cancellable = g_object_ref(reader->cancellable);
    g_socket_client_connect_to_host_async(reader->client, reader->host,
                                          (guint16)(reader->port + DIRECTOR_STATUS_PORT_OFFSET),
                                          reader->cancellable,
                                          director_status_connected, attempt);
}

DirectorStatusReader *director_status_reader_new(const gchar *instance_id,
                                                 const gchar *host,
                                                 gint control_port,
                                                 DirectorStatusFunc callback,
                                                 gpointer user_data)
{
    if(!instance_id || !host || !*host || control_port <= 0 || control_port >= 65535)
        return NULL;
    DirectorStatusReader *reader = g_new0(DirectorStatusReader, 1);
    reader->instance_id = g_strdup(instance_id);
    reader->host = g_strdup(host);
    reader->port = control_port;
    reader->callback = callback;
    reader->user_data = user_data;
    reader->client = g_socket_client_new();
    g_socket_client_set_timeout(reader->client, DIRECTOR_STATUS_CONNECT_S);
    reader->buffer = g_byte_array_sized_new(16384);
    return reader;
}

void director_status_reader_free(DirectorStatusReader *reader)
{
    if(!reader)
        return;
    if(reader->retry_source)
        g_source_remove(reader->retry_source);
    if(reader->cancellable) {
        g_cancellable_cancel(reader->cancellable);
        g_clear_object(&reader->cancellable);
    }
    director_status_close(reader);
    g_byte_array_unref(reader->buffer);
    g_object_unref(reader->client);
    g_free(reader->instance_id);
    g_free(reader->host);
    g_free(reader);
}

void director_status_reader_set_allowed(DirectorStatusReader *reader, gboolean allowed)
{
    if(!reader)
        return;
    reader->allowed = allowed;
    if(allowed)
        director_status_try_connect(reader);
}

gboolean director_status_reader_matches(const DirectorStatusReader *reader,
                                        const gchar *host, gint control_port)
{
    return reader && control_port == reader->port && g_strcmp0(host, reader->host) == 0;
}

gboolean director_status_reader_connected(const DirectorStatusReader *reader)
{
    return reader && reader->connection != NULL;
}

gint64 director_status_reader_last_frame_us(const DirectorStatusReader *reader)
{
    return reader ? reader->last_frame_us : 0;
}
