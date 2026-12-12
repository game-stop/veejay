/* libvjnet - Linux VeeJay
 * 	     (C) 2002-2007 Niels Elburg <nwelburg@gmail.com> 
 *
 *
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
#include <config.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <netdb.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <arpa/inet.h>
#include <time.h>
#include <poll.h>

#include <libavutil/avutil.h>
#include <libavcodec/avcodec.h>

#include <libvjmsg/vj-msg.h>
#include <veejaycore/veejaycore.h>
#include <libvjmem/vjmem.h>
#include <libvjnet/mcastreceiver.h>
#include <libvjnet/mcastsender.h>
#include <libvjnet/vj-server.h>
#include <libvjnet/cmd.h>


#define __INVALID 0
#define __SENDER 1
#define __RECEIVER 2

typedef struct
{
	char *msg;
	int   len;
    int   allocated;
} vj_message;

typedef struct {
	int handle;
	int in_use;
	int promote;
	vj_message **m_queue;
	vj_message *lin_queue;
	int n_queued;
	int n_retrieved;
	void *pool;
	int broken; /* a message was cut off; the link is dropped at the next update */
	char *orphan_msg; /* K/X buffer still being parsed when the link was closed */
	int mcast_pos; /* multicast: read position in the datagram held in recv_buf */
	int mcast_len; /* multicast: length of that datagram */
} vj_link;

typedef struct
{
	mcast_sender	*s;  // for sending frames only
	mcast_receiver	*r; // for taking commands
	int type;
} vj_proto;

/* largest UDP datagram, a multicast VIMS datagram is read whole */
#define VJ_SERVER_MCAST_DGRAM_MAX 65536

/* the link for link_id, or NULL when it does not exist. A multicast server
   has only link 0. */
static vj_link *vj_server_get_link(vj_server *vje, int link_id)
{
	if( !vje || !vje->link || link_id < 0 || link_id >= VJ_MAX_CONNECTIONS )
		return NULL;
	if( vje->use_mcast && link_id != 0 )
		return NULL;
	return ((vj_link**) vje->link)[link_id];
}

static int default_timeout_sec = 10;

#define RECV_SIZE 4096 
#define MSG_POOL_SIZE (VJ_MAX_PENDING_MSG * 1024)

static void printbuf(FILE *f, const uint8_t *buf, int len)
{
    if(!f || !buf || len <= 0)
        return;

    const uint8_t *p = buf;
    for(int i = 0; i < len; i++, p++) {
        if((i % 32) == 0)
            fprintf(f, "\n");
        fprintf(f, "%02x ", (unsigned int)*p);
    }

    fprintf(f, "\ntext:");
    p = buf;
    for(int i = 0; i < len; i++, p++) {
        if((i % 32) == 0)
            fprintf(f, "\n");
        fprintf(f, "%c", (int)*p);
    }

    fprintf(f, "\n-------\n");
}
int		_vj_server_free_slot(vj_server *vje);
int		_vj_server_new_client(vj_server *vje, int socket_fd);
int		_vj_server_parse_msg(vj_server *vje,int link_id, char *buf, int buf_len, int priority );
static  void _vj_put_kf_msg(vj_server *vje, int link_id, char *buf, int buf_len, int num_msg);

static void		_vj_server_empty_queue(vj_server *vje, int link_id);

void		vj_server_set_mcast_mode( vj_server *v , int mode )
{
	v->mcast_gray = mode;
	veejay_msg(VEEJAY_MSG_DEBUG, "Sending in %s", (mode==0 ? "Color" : "Grayscale" ) );
}

static	int	_vj_server_multicast( vj_server *v, char *group_name, int port )
{
	vj_link **link;
	int i;

	vj_proto	**proto  = (vj_proto**) vj_calloc(sizeof( vj_proto* ) * 2);
	
	proto[0] = (vj_proto*) vj_calloc(sizeof( vj_proto ) );
	if( v->server_type == V_CMD )
	{
		proto[0]->s = mcast_new_sender( group_name );
		if(!proto[0]->s) {
			free(proto);
			return 0;
		}

		proto[0]->r = mcast_new_receiver( group_name , port + VJ_CMD_MCAST_IN );
		if(!proto[0]->r ) {
			free(proto[0]->s);
			free(proto[0]);
			free(proto);
			return 0;
		}

		v->ports[0] = port + VJ_CMD_MCAST;
		v->ports[1] = port + VJ_CMD_MCAST_IN;
	}

	v->protocol = (void**) proto;

	if( v->server_type == V_CMD && v->recv_bufsize < VJ_SERVER_MCAST_DGRAM_MAX ) {
		char *rb = (char*) vj_calloc( sizeof(char) * VJ_SERVER_MCAST_DGRAM_MAX );
		if(!rb) {
			veejay_msg(VEEJAY_MSG_ERROR, "Out of memory");
			return 0;
		}
		free( v->recv_buf );
		v->recv_buf = rb;
		v->recv_bufsize = VJ_SERVER_MCAST_DGRAM_MAX;
	}

	/* unused entries stay NULL: only link 0 exists */
	link = (vj_link **) vj_calloc(sizeof(vj_link *) * VJ_MAX_CONNECTIONS);

	if(!link)
	{
		veejay_msg(VEEJAY_MSG_ERROR, "Out of memory");
		if(proto[0]) {
			if(proto[0]->s) free(proto[0]->s);
			if(proto[0]->r) free(proto[0]->r);
			free(proto[0]);
			free(proto);
		}
		return 0;
	}

	for( i = 0; i < 1; i ++ ) /* only 1 link needed for multicast:
					the link hold all messages received  */
	{
		int j;
		link[i] = (vj_link*) vj_calloc(sizeof(vj_link));
		if(!link[i])
		{
			return 0;
		}
		link[i]->handle = -1;
		link[i]->in_use = 1;
		link[i]->promote = 0;
		link[i]->m_queue = (vj_message**) vj_malloc(sizeof( vj_message * ) * VJ_MAX_PENDING_MSG );
		if(!link[i]->m_queue)
			return 0;
		link[i]->lin_queue = (vj_message*) vj_calloc(sizeof(vj_message) * VJ_MAX_PENDING_MSG );
		if(!link[i]->lin_queue)
			return 0;

		for( j = 0; j < VJ_MAX_PENDING_MSG; j ++ )
		{
			link[i]->m_queue[j] = &(link[i]->lin_queue[j]);
		}
		link[i]->n_queued = 0;
		link[i]->n_retrieved = 0;
	}
	v->link = (void**) link;

	veejay_msg(VEEJAY_MSG_INFO, "UDP multicast frame sender ready at (group '%s')",
	  	 group_name );

	return 1;
}

static int vj_server_env_enabled(const char *name)
{
	char *v = getenv(name);
	if(!v || !*v)
		return 0;
	if(!strcasecmp(v, "1") || !strcasecmp(v, "yes") || !strcasecmp(v, "true") || !strcasecmp(v, "on"))
		return 1;
	return 0;
}

static int vj_server_addr_loopback(struct in_addr addr)
{
	uint32_t a = ntohl(addr.s_addr);
	return ((a & 0xff000000U) == 0x7f000000U);
}

static int vj_server_addr_linklocal(struct in_addr addr)
{
	uint32_t a = ntohl(addr.s_addr);
	return ((a & 0xffff0000U) == 0xa9fe0000U);
}

static int vj_server_addr_private_lan(struct in_addr addr)
{
	uint32_t a = ntohl(addr.s_addr);
	if((a & 0xff000000U) == 0x0a000000U)
		return 1;
	if((a & 0xfff00000U) == 0xac100000U)
		return 1;
	if((a & 0xffff0000U) == 0xc0a80000U)
		return 1;
	return 0;
}

static int vj_server_addr_allowed(struct in_addr addr, int allow_internet)
{
	if(vj_server_addr_loopback(addr))
		return 1;
	if(vj_server_addr_private_lan(addr))
		return 1;
	if(vj_server_addr_linklocal(addr))
		return 1;
	return allow_internet ? 1 : 0;
}


static long long vj_server_now_ms(void)
{
    struct timespec ts;
#ifdef CLOCK_MONOTONIC_COARSE
    if(clock_gettime(CLOCK_MONOTONIC_COARSE, &ts) == 0)
        return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
#endif
    if(clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
    return 0;
}

static int vj_server_discovery_have_target(vj_server *vjs, struct in_addr addr)
{
    for(int i = 0; i < vjs->discovery_target_count; i++) {
        if(vjs->discovery_targets[i].sin_addr.s_addr == addr.s_addr)
            return 1;
    }
    return 0;
}

static void vj_server_discovery_add_target(vj_server *vjs, struct in_addr addr)
{
    if(vjs->discovery_target_count >= VJ_MAX_DISCOVERY_TARGETS ||
       vj_server_discovery_have_target(vjs, addr))
        return;
    struct sockaddr_in *target = &vjs->discovery_targets[vjs->discovery_target_count++];
    veejay_memset(target, 0, sizeof(*target));
    target->sin_family = AF_INET;
    target->sin_addr = addr;
    target->sin_port = htons(VJ_DISCOVERY_PORT);
}

static void vj_server_discovery_build_targets(vj_server *vjs)
{
    struct ifaddrs *ifaddr = NULL;
    struct ifaddrs *ifa;
    struct in_addr loopback;
    struct in_addr global_broadcast;
    vjs->discovery_target_count = 0;

    if(inet_pton(AF_INET, "127.0.0.1", &loopback) == 1)
        vj_server_discovery_add_target(vjs, loopback);
    global_broadcast.s_addr = htonl(INADDR_BROADCAST);
    vj_server_discovery_add_target(vjs, global_broadcast);

    if(getifaddrs(&ifaddr) != 0)
        return;
    for(ifa = ifaddr; ifa; ifa = ifa->ifa_next) {
        if(!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET ||
           !(ifa->ifa_flags & IFF_UP) || (ifa->ifa_flags & IFF_LOOPBACK))
            continue;
        struct sockaddr_in *sin = (struct sockaddr_in*)ifa->ifa_addr;
        if(!vj_server_addr_allowed(sin->sin_addr,
                                   vj_server_env_enabled("VEEJAY_ALLOW_BIND_INTERNET")))
            continue;

        struct in_addr broadcast;
        if((ifa->ifa_flags & IFF_BROADCAST) && ifa->ifa_broadaddr &&
           ifa->ifa_broadaddr->sa_family == AF_INET) {
            broadcast = ((struct sockaddr_in*)ifa->ifa_broadaddr)->sin_addr;
        }
        else if(ifa->ifa_netmask && ifa->ifa_netmask->sa_family == AF_INET) {
            uint32_t addr = ntohl(sin->sin_addr.s_addr);
            uint32_t mask = ntohl(((struct sockaddr_in*)ifa->ifa_netmask)->sin_addr.s_addr);
            broadcast.s_addr = htonl(addr | ~mask);
        }
        else {
            continue;
        }
        vj_server_discovery_add_target(vjs, broadcast);
    }
    freeifaddrs(ifaddr);
}

static void vj_server_discovery_send(vj_server *vjs)
{
    if(!vjs || !vjs->discovery_enabled || vjs->discovery_fd < 0)
        return;

    char packet[384];
    int len = snprintf(packet, sizeof(packet),
                       "VEEJAY_DISCOVERY 1 id=%s role=%s port=%d host=%s",
                       vjs->discovery_id, vjs->discovery_role,
                       vjs->discovery_port, vjs->discovery_hostname);
    if(len <= 0)
        return;
    if(len >= (int)sizeof(packet))
        len = (int)sizeof(packet) - 1;

    for(int i = 0; i < vjs->discovery_target_count; i++) {
        ssize_t sent = sendto(vjs->discovery_fd, packet, (size_t)len, MSG_DONTWAIT,
                              (struct sockaddr*)&vjs->discovery_targets[i],
                              sizeof(vjs->discovery_targets[i]));
        if(sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != ENETUNREACH)
            veejay_msg(VEEJAY_MSG_DEBUG, "LAN discovery broadcast failed: %s", strerror(errno));
    }
}

static void vj_server_discovery_maybe_send(vj_server *vjs)
{
    if(!vjs || !vjs->discovery_enabled)
        return;
    const long long now = vj_server_now_ms();
    if(vjs->discovery_last_ms != 0 && now - vjs->discovery_last_ms < 2000)
        return;
    vjs->discovery_last_ms = now;
    vj_server_discovery_send(vjs);
}

int vj_server_discovery_enable(vj_server *vjs, const char *instance_id,
                               const char *role, int control_port)
{
    if(!vjs || vjs->server_type != V_CMD || vjs->use_mcast ||
       !instance_id || !*instance_id || !role || !*role ||
       control_port < 1 || control_port > 65535)
        return 0;
    if(vj_server_env_enabled("VEEJAY_DISABLE_DISCOVERY")) {
        veejay_msg(VEEJAY_MSG_INFO, "LAN discovery disabled by VEEJAY_DISABLE_DISCOVERY");
        return 1;
    }

    if(vjs->discovery_fd < 0) {
        int on = 1;
        vjs->discovery_fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if(vjs->discovery_fd < 0) {
            veejay_msg(VEEJAY_MSG_WARNING, "Unable to create LAN discovery socket: %s", strerror(errno));
            return 0;
        }
        if(setsockopt(vjs->discovery_fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on)) < 0) {
            veejay_msg(VEEJAY_MSG_WARNING, "Unable to enable LAN discovery broadcast: %s", strerror(errno));
            close(vjs->discovery_fd);
            vjs->discovery_fd = -1;
            return 0;
        }
    }

    snprintf(vjs->discovery_id, sizeof(vjs->discovery_id), "%s", instance_id);
    snprintf(vjs->discovery_role, sizeof(vjs->discovery_role), "%s", role);
    if(gethostname(vjs->discovery_hostname, sizeof(vjs->discovery_hostname)) < 0)
        snprintf(vjs->discovery_hostname, sizeof(vjs->discovery_hostname), "veejay-node");
    vjs->discovery_hostname[sizeof(vjs->discovery_hostname) - 1] = '\0';
    vjs->discovery_port = control_port;
    vj_server_discovery_build_targets(vjs);
    vjs->discovery_enabled = 1;
    vjs->discovery_last_ms = 0;
    vj_server_discovery_maybe_send(vjs);
    veejay_msg(VEEJAY_MSG_INFO,
               "LAN discovery advertising %s/%s on UDP port %d",
               vjs->discovery_role, vjs->discovery_id, VJ_DISCOVERY_PORT);
    return 1;
}

static int vj_server_have_listener(vj_server *vjs, struct in_addr addr)
{
	int i;
	for(i = 0; i < vjs->n_listen_handles; i ++ ) {
		if(vjs->listen_addr[i].sin_addr.s_addr == addr.s_addr)
			return 1;
	}
	return 0;
}

static int vj_server_bind_listener(vj_server *vjs, struct in_addr addr, int port_num, int required)
{
	int on = 1;
	int fd = -1;
	struct sockaddr_in sa;
	char addr_text[INET_ADDRSTRLEN];
	int send_size = 1024 * 1024;
	unsigned int tmp = sizeof(int);
	int flag = 1;
	struct timeval timeout;

	if(vjs->n_listen_handles >= VJ_MAX_LISTEN_SOCKETS)
		return 0;

	if(vj_server_have_listener(vjs, addr))
		return 1;

	if(!inet_ntop(AF_INET, &addr, addr_text, sizeof(addr_text)))
		snprintf(addr_text, sizeof(addr_text), "<invalid>");

	fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if(fd == -1) {
		veejay_msg(VEEJAY_MSG_ERROR, "Unable to create a socket: %s", strerror(errno));
		return required ? 0 : 1;
	}

	if(setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char*) &on, sizeof(on)) == -1) {
		veejay_msg(required ? VEEJAY_MSG_ERROR : VEEJAY_MSG_DEBUG, "%s", strerror(errno));
		close(fd);
		return required ? 0 : 1;
	}

	veejay_memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_addr = addr;
	sa.sin_port = htons(port_num);

	if(bind(fd, (struct sockaddr*) &sa, sizeof(sa)) == -1) {
		veejay_msg(required ? VEEJAY_MSG_ERROR : VEEJAY_MSG_DEBUG,
			"Cannot bind VIMS socket to %s:%d: %s", addr_text, port_num, strerror(errno));
		close(fd);
		return required ? 0 : 1;
	}

	if(listen(fd, VJ_MAX_CONNECTIONS) == -1) {
		veejay_msg(required ? VEEJAY_MSG_ERROR : VEEJAY_MSG_DEBUG,
			"Cannot listen on %s:%d: %s", addr_text, port_num, strerror(errno));
		close(fd);
		return required ? 0 : 1;
	}

	if(setsockopt(fd, SOL_SOCKET, SO_SNDBUF, (const char*) &send_size, sizeof(send_size)) == -1)
		veejay_msg(0, "Cannot set send buffer size: %s", strerror(errno));

	if(getsockopt(fd, SOL_SOCKET, SO_SNDBUF, (unsigned char*) &(vjs->send_size), &tmp) == -1) {
		veejay_msg(0, "Cannot read socket buffer size: %s", strerror(errno));
		close(fd);
		return required ? 0 : 1;
	}

	if(setsockopt(fd, SOL_SOCKET, SO_RCVBUF, (const char*) &send_size, sizeof(send_size)) == -1) {
		veejay_msg(0, "Cannot set recv buffer size:%s", strerror(errno));
		close(fd);
		return required ? 0 : 1;
	}

	if(getsockopt(fd, SOL_SOCKET, SO_RCVBUF, (unsigned char*) &(vjs->recv_size), &tmp) == -1) {
		veejay_msg(0, "Cannot read socket buffer receive size %s" , strerror(errno));
		close(fd);
		return required ? 0 : 1;
	}

	if(setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (char*) &flag, sizeof(int)) == -1) {
		veejay_msg(0, "Cannot disable Nagle buffering algorithm: %s", strerror(errno));
		close(fd);
		return required ? 0 : 1;
	}

	timeout.tv_sec = default_timeout_sec;
	timeout.tv_usec = 0;

	if(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (char*) &timeout, sizeof(timeout)) == -1)
		veejay_msg(0, "Cannot set receive timeout");

	if(setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (char*) &timeout, sizeof(timeout)) == -1)
		veejay_msg(0,"Cannot set send timeout");

	vjs->listen_handles[vjs->n_listen_handles] = fd;
	vjs->listen_addr[vjs->n_listen_handles] = sa;
	vjs->n_listen_handles ++;

	if(vjs->handle <= 0) {
		vjs->handle = fd;
		vjs->myself = sa;
		snprintf(vjs->bind_address, sizeof(vjs->bind_address), "%s", addr_text);
	}
	if(vjs->nr_of_connections < fd)
		vjs->nr_of_connections = fd;

	veejay_msg(VEEJAY_MSG_INFO, "VIMS listener bound to %s:%d", addr_text, port_num);
	veejay_msg(VEEJAY_MSG_DEBUG, "Port: %d [ receive buffer is %d bytes, send buffer is %d bytes ]", port_num, vjs->recv_size, vjs->send_size);

	if(vjs->logfd) {
		fprintf(vjs->logfd, "selected port %d on %s, maximum connections is %d\n", port_num, addr_text, VJ_MAX_CONNECTIONS);
		fprintf(vjs->logfd, "socket send buffer size is %d bytes\n", vjs->send_size);
		fprintf(vjs->logfd, "socket recv buffer size is %d bytes\n", vjs->recv_size);
	}

	return 1;
}


static int	_vj_server_classic(vj_server *vjs, int port_offset)
{
	int port_num = 0;
	vj_link **link;
	int i = 0;
	struct in_addr loopback_addr;
	struct ifaddrs *ifaddr = NULL;
	struct ifaddrs *ifa;
	int allow_internet = vj_server_env_enabled("VEEJAY_ALLOW_BIND_INTERNET");

	vjs->handle = -1;
	vjs->n_listen_handles = 0;
	vjs->nr_of_connections = -1;
	veejay_memset(vjs->listen_handles, 0, sizeof(vjs->listen_handles));
	veejay_memset(vjs->listen_addr, 0, sizeof(vjs->listen_addr));
	veejay_memset(&(vjs->myself), 0, sizeof(vjs->myself));

	if( vjs->server_type == V_CMD )
		port_num = port_offset + VJ_CMD_PORT;
	if( vjs->server_type == V_STATUS )
		port_num = port_offset + VJ_STA_PORT;

	if(!inet_pton(AF_INET, "127.0.0.1", &loopback_addr)) {
		veejay_msg(VEEJAY_MSG_ERROR, "Unable to prepare loopback bind address");
		return 0;
	}

	if(!vj_server_bind_listener(vjs, loopback_addr, port_num, 1))
		return 0;

	if(getifaddrs(&ifaddr) == 0) {
		for(ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
			struct sockaddr_in *sin;
			if(!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET)
				continue;
			if(!(ifa->ifa_flags & IFF_UP))
				continue;

			sin = (struct sockaddr_in*) ifa->ifa_addr;
			if(vj_server_addr_loopback(sin->sin_addr))
				continue;
			if(!vj_server_addr_allowed(sin->sin_addr, allow_internet))
				continue;

			vj_server_bind_listener(vjs, sin->sin_addr, port_num, 0);
		}
		freeifaddrs(ifaddr);
	}

	if(vjs->n_listen_handles <= 0)
		return 0;

	if(vjs->logfd) {
		fprintf( vjs->logfd, "allocated queue for max %d connctions\n", VJ_MAX_CONNECTIONS );
	}

	link = (vj_link **) vj_malloc(sizeof(vj_link *) * VJ_MAX_CONNECTIONS);
	if(!link)
	{
		veejay_msg(VEEJAY_MSG_ERROR, "Server: Out of memory");
		return 0;
	}

	for( i = 0; i < VJ_MAX_CONNECTIONS; i ++ )
	{
		int j;
		link[i] = (vj_link*) vj_calloc(sizeof(vj_link));
		if(!link[i])
			return 0;
		link[i]->in_use = 0;
		link[i]->promote = 0;
		link[i]->m_queue = (vj_message**) vj_calloc(sizeof( vj_message * ) * VJ_MAX_PENDING_MSG );
		if(!link[i]->m_queue)	return 0;
		link[i]->lin_queue = (vj_message*) vj_calloc(sizeof(vj_message) * VJ_MAX_PENDING_MSG );
		if(!link[i]->lin_queue)
			return 0;
		for( j = 0; j < VJ_MAX_PENDING_MSG; j ++ )
			link[i]->m_queue[j] = &(link[i]->lin_queue[j]);
		link[i]->n_queued = 0;
		link[i]->n_retrieved = 0;		
	}
	vjs->link = (void**) link;

	switch(vjs->server_type )
	{
		case V_STATUS:
			veejay_msg(VEEJAY_MSG_INFO,"TCP/IP unicast VIMS status socket ready at port %d (R:%d, S:%d)",
				port_num, vjs->recv_size, vjs->send_size );
			break;
		case V_CMD:
			veejay_msg(VEEJAY_MSG_INFO,"TCP/IP unicast VIMS control socket ready at port %d (R:%d, S:%d)",
				port_num, vjs->recv_size, vjs->send_size );
			break;
		default:
		break;
	}

	if(!allow_internet)
		veejay_msg(VEEJAY_MSG_INFO, "Internet-routable VIMS bind disabled; set VEEJAY_ALLOW_BIND_INTERNET=1 to allow public interfaces");

	return 1;
}
vj_server *vj_server_alloc(int port_offset, char *mcast_group_name, int type, size_t buflen)
{
	vj_server *vjs = (vj_server *) vj_calloc(sizeof(struct vj_server_t));
	
	if (!vjs)
		return NULL;

	vjs->discovery_fd = -1;

	size_t bl = buflen;
	if( bl < RECV_SIZE ) {
		bl = RECV_SIZE; //@ Ensure that receive buffer is minimally 4kb
	}

	vjs->recv_bufsize = bl;
	vjs->recv_buf = (char*) vj_calloc(sizeof(char) * vjs->recv_bufsize);

	if(!vjs->recv_buf)
	{
		free(vjs);
		return NULL;
	}	

	vjs->server_type = type;

	char *str_rbufsize = getenv( "VEEJAY_SERVER_RECEIVE_BUFFER_SIZE" );
	if( str_rbufsize != NULL ) {
		vjs->recv_bufsize = atoi( str_rbufsize );
		free(vjs->recv_buf);
		vjs->recv_buf = (char*) vj_calloc(sizeof(char) * vjs->recv_bufsize );
		if( vjs->recv_buf == NULL ) {
			free(vjs);
			return NULL;
		}
		veejay_msg(VEEJAY_MSG_INFO, "Changed receive buffer size to %d bytes (%2.2fKb)",
				vjs->recv_bufsize, (float) vjs->recv_bufsize / 1024.0f );
	}
	else {
		veejay_msg(VEEJAY_MSG_DEBUG,"env VEEJAY_SERVER_RECEIVE_BUFFER_SIZE=[num bytes] not set");
	}

	char *netlog = getenv("VEEJAY_LOG_NET_IO" );

	if( netlog != NULL ) {
		char logpath[1024];
		snprintf( logpath,sizeof(logpath), "%s.%d", netlog, port_offset );
		vjs->logfd       = fopen( logpath, "w" );
		if(!vjs->logfd) {
			veejay_msg(VEEJAY_MSG_WARNING, "Unable to open %s for logging Network I/O\n", VEEJAY_SERVER_LOG );
			vjs->logfd=0;
		}
		else {
			fprintf( vjs->logfd, "Server setup: port %d, name %s type %d\n", port_offset,mcast_group_name,type);
			fprintf( vjs->logfd, "receive buffer size: %d bytes\n", vjs->recv_bufsize);
		}
		veejay_msg(VEEJAY_MSG_WARNING, "Logging network messages to %s", netlog );
	} else {
		veejay_msg(VEEJAY_MSG_DEBUG, "env VEEJAY_LOG_NET_IO=/tmp/veejay-server-log not set");
	}

	char *timeout = getenv("VEEJAY_NET_TIMEOUT");
	if(timeout != NULL ) {
		default_timeout_sec = atoi(timeout);
		if( default_timeout_sec < 0 || default_timeout_sec > 65535 ) {
			veejay_msg(VEEJAY_MSG_ERROR, "env VEEJAY_NET_TIMEOUT value must be between 0 and 65535" );
			default_timeout_sec = 10;
		}
	}
	else {
		veejay_msg(VEEJAY_MSG_DEBUG,"env VEEJAY_NET_TIMEOUT=seconds not set");
	}
	
	if( mcast_group_name != NULL )
	{	/* setup multicast socket */
		vjs->use_mcast = 1;
		if ( _vj_server_multicast(vjs, mcast_group_name, port_offset) )
			return vjs;
	}
	
	/* setup peer to peer socket */
	vjs->use_mcast = 0;
	if ( _vj_server_classic( vjs,port_offset ) )
		return vjs;

	//running in mcast mode
	free( vjs->recv_buf );
	free( vjs );

 	return NULL;
}


int	vj_server_link_can_write( vj_server *vje, int link_id );

int vj_server_send( vj_server *vje, int link_id, uint8_t *buf, int len )
{
	unsigned int total = 0;
	unsigned int bytes_left = len;
	vj_link **Link = (vj_link**) vje->link;
	vj_link *l = vj_server_get_link( vje, link_id );

	if( !l || !l->in_use ) {
		return 0;
	}


	if( !vj_server_link_can_write( vje,link_id ) ) {
		veejay_msg(0,"Not ready for sending");
		if( vje->logfd ) {
			fprintf(vje->logfd, "failed to send buf of len %d to link_id %d, not ready for writing!\n", len, link_id );
			printbuf(vje->logfd,buf,len);
		}
		return -1;
	}

	if( !vje->use_mcast)
	{
		total  = sock_t_send_fd( Link[link_id]->handle, vje->send_size, buf, len);
		if( vje->logfd ) {
			fprintf(vje->logfd, "sent %d of %d bytes to handle %d (link %d) %s\n", total,len, Link[link_id]->handle,link_id,(char*)(inet_ntoa(vje->remote.sin_addr)) );
			printbuf( vje->logfd, buf, len );
		}
		if( total <= 0 )
		{
			veejay_msg(0,"Unable to send buffer to %s:%s ",
				(char*)(inet_ntoa(vje->remote.sin_addr)),strerror(errno));
			return -1;
		}
		
		if( total < len )
			return -1;
	}
	else
	{
		vj_proto **proto = (vj_proto**) vje->protocol;
		if( vje->server_type == V_CMD ) {
			return mcast_send( proto[0]->s, buf, bytes_left, vje->ports[0] );
		}
	}

	return total;
}

int	vj_server_link_can_write( vj_server *vje, int link_id)
{
	vj_link **Link = (vj_link**) vje->link;
	vj_link *l = vj_server_get_link( vje, link_id );
	if( !l || !l->in_use || l->handle < 0 )
		return 0;

	int r;
	do {
		fd_set wds;
		struct timeval t = { 0, 0 };
		FD_ZERO(&wds);
		FD_SET(Link[link_id]->handle, &wds);
		r = select(Link[link_id]->handle + 1, NULL, &wds, NULL, &t);
		if(r >= 0)
			return r > 0 && FD_ISSET(Link[link_id]->handle, &wds);
	} while(errno == EINTR);
	return 0;
}

int	vj_server_link_can_read( vj_server *vje, int link_id)
{
	vj_link **Link = (vj_link**) vje->link;
	vj_link *l = vj_server_get_link( vje, link_id );

	if( !l || !l->in_use || l->handle < 0 )
		return 0;

	if( Link[link_id]->broken )
		return 1;

	if( FD_ISSET( Link[link_id]->handle, &(vje->fds) ) )
		return 1;
	return 0;
}
static int vj_server_send_frame_now( vj_server *vje, int link_id, uint8_t *buf, int len )
{
    unsigned int total = 0;

	vj_link **Link = (vj_link**) vje->link;

	/* write size of data to header */
	char hdr_buf[16];
	snprintf(hdr_buf, sizeof(hdr_buf), "F%08dD", len );
	if( sock_t_send_fd( Link[link_id]->handle, vje->send_size, (unsigned char*) hdr_buf, 10 ) <= 0 ) {
		veejay_msg(0, "Unable to send header to %s: %s", (char*)(inet_ntoa(vje->remote.sin_addr)),strerror(errno));
		return 0;
	}

	total  = sock_t_send_fd( Link[link_id]->handle, vje->send_size, buf, len);
	if( vje->logfd ) {
		fprintf(vje->logfd, "sent frame %d of %d bytes to handle %d (link %d) %s\n", total,len, Link[link_id]->handle,link_id,(char*)(inet_ntoa(vje->remote.sin_addr)) );
	}
		
	if( total <= 0 )
	{
		veejay_msg(0,"Unable to send buffer to %s: %s",
			(char*)(inet_ntoa(vje->remote.sin_addr)),strerror(errno));
		return 0;
	}

   	return total;
}

int		vj_server_send_frame( vj_server *vje, int link_id, uint8_t *buf, int len, VJFrame *frame )
{
	if(!vje->use_mcast )
	{
		if( vj_server_link_can_write( vje, link_id ))
		{
			return vj_server_send_frame_now( vje, link_id, buf, len );
		} 
		else {
			veejay_msg(VEEJAY_MSG_ERROR, "Link %d's socket not ready for immediate send: %s", link_id, strerror(errno));
		}
		return 0;
	}
	else
	{
		vj_proto **proto = (vj_proto**) vje->protocol;
		if( vje->server_type == V_CMD  )
			return mcast_send_frame( proto[0]->s, frame, buf,len,vje->ports[0],vje->mcast_gray );
	}
	return 0;
}

int _vj_server_free_slot(vj_server *vje)
{
	vj_link **Link = (vj_link**) vje->link;
    	unsigned int i;
	for (i = 0; i < VJ_MAX_CONNECTIONS; i++)
	{
	    if (!Link[i]->in_use)
			return i;
   	}
   	return VJ_MAX_CONNECTIONS;
}

int _vj_server_new_client(vj_server *vje, int socket_fd)
{
    int entry = _vj_server_free_slot(vje);
    vj_link **Link = (vj_link**) vje->link;
    if (entry == VJ_MAX_CONNECTIONS)
    {
		veejay_msg(VEEJAY_MSG_ERROR, "Cannot take more connections (max %d allowed)", VJ_MAX_CONNECTIONS);
		return VJ_MAX_CONNECTIONS;
    }

    Link[entry]->handle = socket_fd;
    Link[entry]->in_use = 1;
    Link[entry]->broken = 0;

    FD_SET( socket_fd, &(vje->fds) );
	if( vje->logfd ) {
		fprintf(vje->logfd, "new socket %d (link %d)\n", socket_fd,entry );
	}
		
    return entry;
}

int _vj_server_del_client(vj_server * vje, int link_id)
{
	vj_link **Link = (vj_link**) vje->link;
	vj_link *l = vj_server_get_link( vje, link_id );
	/* the multicast link is not a connection: it is never closed */
	if( !l || !l->in_use || vje->use_mcast ) {
		return 0;
	}

	Link[link_id]->in_use = 0;
	Link[link_id]->broken = 0;

	if(Link[link_id]->handle > 0)
	{
		int res = close(Link[link_id]->handle);
		if( res == -1 ) {
			veejay_msg(0,"Error closing connection with socket %d:%s", Link[link_id]->handle, strerror(errno));
		}

		FD_CLR( Link[link_id]->handle, &(vje->fds) );
		if( vje->logfd ) {
			fprintf(vje->logfd, "closing link %d\n",link_id );
		}

	}
	Link[link_id]->handle = -1;
	Link[link_id]->promote = 0;

	/* K/X payloads are heap buffers: release all of them, except the last
	   one handed out, which may still be parsed by the caller that closes
	   this link; that one is kept until the next queue reset. The ones
	   handed out before it are done with. */
	{
		int i;
		const int retrieved = Link[link_id]->n_retrieved;
		for( i = 0; i < Link[link_id]->n_queued; i ++ ) {
			vj_message *m = Link[link_id]->m_queue[i];
			if( i == retrieved - 1 )
				continue;
			if( m->allocated && m->msg )
				free( m->msg );
			m->msg = NULL;
			m->allocated = 0;
		}
		if( retrieved > 0 && retrieved <= Link[link_id]->n_queued ) {
			vj_message *m = Link[link_id]->m_queue[retrieved - 1];
			if( m->allocated && m->msg ) {
				if( Link[link_id]->orphan_msg )
					free( Link[link_id]->orphan_msg );
				Link[link_id]->orphan_msg = m->msg;
			}
			m->msg = NULL;
			m->allocated = 0;
		}
	}

	Link[link_id]->n_queued = 0;
	Link[link_id]->n_retrieved = 0;

	if( Link[link_id]->pool ) {
		vj_simple_pool_free( Link[link_id]->pool );
		Link[link_id]->pool = NULL;
	}

	return 1;
}

void	vj_server_close_connection(vj_server *vje, int link_id )
{
	
	_vj_server_del_client( vje, link_id );

}
int	vj_server_client_promoted( vj_server *vje, int link_id)
{
	vj_link *l = vj_server_get_link( vje, link_id );
	return l ? l->promote : 0;
}
void	vj_server_client_promote( vj_server *vje, int link_id)
{
	vj_link *l = vj_server_get_link( vje, link_id );
	if( !l )
		return;
	l->promote = 1;
	if( vje->logfd ) {
		fprintf(vje->logfd, "promote link %d\n", link_id );
	}

}


int vj_server_poll(vj_server * vje)
{
	int status = 0;
	struct timeval t = (struct timeval) { 0 };
	int i;
	int max_fd = -1;

	vj_server_discovery_maybe_send(vje);

	if( vje->use_mcast )
	{
		vj_proto **proto = (vj_proto**) vje->protocol;
		vj_link *l = vj_server_get_link( vje, 0 );
		if( !proto || !proto[0] || !proto[0]->r || !l )
			return 0;
		/* the rest of a datagram that did not fit the message queue */
		if( l->mcast_pos < l->mcast_len )
			return 1;
		return mcast_poll( proto[0]->r );
	}

	FD_ZERO( &(vje->fds) );

	for( i = 0; i < vje->n_listen_handles; i ++ ) {
		if( vje->listen_handles[i] <= 0 )
			continue;
		FD_SET( vje->listen_handles[i], &(vje->fds) );
		if( max_fd < vje->listen_handles[i] )
			max_fd = vje->listen_handles[i];
	}

	for( i = 0; i < VJ_MAX_CONNECTIONS; i ++ )
	{
		vj_link **Link= (vj_link**) vje->link;
	    if( Link[i]->handle <= 0 || !Link[i]->in_use )
			continue;	
		FD_SET( Link[i]->handle, &(vje->fds) );
		if( max_fd < Link[i]->handle )
			max_fd = Link[i]->handle;
	}		

	vje->nr_of_connections = max_fd;
	if( max_fd < 0 )
		return 0;

	status = select(max_fd + 1, &(vje->fds), NULL, NULL, &t);

	if( status == -1 && errno != EINTR )
		veejay_msg(0, "Error while polling socket: %s", strerror(errno));

	return status;
}

static void	_vj_server_empty_queue(vj_server *vje, int link_id)
{
	vj_link **Link = (vj_link**) vje->link;
    int n = Link[link_id]->n_queued;
    int i;

    for( i = 0; i < n; i ++ ) {
        if( Link[link_id]->m_queue[i]->allocated && Link[link_id]->m_queue[i]->msg )
            free( Link[link_id]->m_queue[i]->msg );
    }

    if( Link[link_id]->orphan_msg ) {
        free( Link[link_id]->orphan_msg );
        Link[link_id]->orphan_msg = NULL;
    }

	veejay_memset( Link[link_id]->lin_queue, 0, sizeof(vj_message) * VJ_MAX_PENDING_MSG );
	if( Link[link_id]->pool )
		vj_simple_pool_reset( Link[link_id]->pool );

	Link[link_id]->n_queued = 0;
	Link[link_id]->n_retrieved = 0;

}

void		vj_server_init_msg_pool(vj_server *vje, int link_id )
{
	vj_link *l = vj_server_get_link( vje, link_id );
	if( l && l->pool == NULL ) {
		l->pool = vj_simple_pool_init( MSG_POOL_SIZE * sizeof(char) );
	}
}

static  void _vj_put_kf_msg(vj_server *vje, int link_id, char *buf, int buf_len, int num_msg)
{
  	vj_link **Link = (vj_link**) vje->link;
	vj_message **v = Link[link_id]->m_queue;

    v[num_msg]->msg = buf;
    v[num_msg]->len = buf_len;
    v[num_msg]->allocated = 0;
}

int	vj_server_new_connection(vj_server *vje)
{
	int i;
	for( i = 0; i < vje->n_listen_handles; i ++ )
	{
		if( vje->listen_handles[i] <= 0 )
			continue;
		if( FD_ISSET( vje->listen_handles[i], &(vje->fds) ) )
		{
			socklen_t addr_len = sizeof(vje->remote);
			int n = 0;
			int fd = accept( vje->listen_handles[i], (struct sockaddr*) &(vje->remote), &addr_len );
			if(fd == -1)
			{
				veejay_msg(VEEJAY_MSG_ERROR, "Error accepting connection: %s",
							strerror(errno));

				return 0;
			}	

			char *host = inet_ntoa( vje->remote.sin_addr ); 

			if( vje->nr_of_connections < fd )
				vje->nr_of_connections = fd;

			n = _vj_server_new_client(vje, fd); 
			if( n >= VJ_MAX_CONNECTIONS )
			{
				veejay_msg(VEEJAY_MSG_ERROR,
						"No more connections allowed");
				close(fd);
				return 0;
			}

			//veejay_msg(VEEJAY_MSG_INFO, "Link %d connected with %s on port %d", n,host,vje->remote.sin_port);
			(void) host;

			if( vje->logfd ) {
				fprintf(vje->logfd, "new connection, socket=%d, max connections=%d\n",
					fd, vje->nr_of_connections );
			}

			FD_CLR( fd, &(vje->fds) );
			return 1;
		}
	}
	return 0;
}

static void vj_server_flush(int sock_fd)
{
	char buffer[RECV_SIZE];
	for(;;) {
		int n = recv(sock_fd, buffer, RECV_SIZE, MSG_DONTWAIT);
		if(n > 0)
			continue;
		if(n == 0)
			return;
		if(errno == EINTR)
			continue;
		if(errno == EAGAIN || errno == EWOULDBLOCK)
			return;
		veejay_msg(VEEJAY_MSG_ERROR, "Error flushing socket: %s", strerror(errno));
		return;
	}
}

#define V_TYPE_VIMS_DATA 1
#define V_TYPE_VIMS_VIDEO 2
#define V_TYPE_VIMS_KF 3
#define V_TYPE_VIMS_LONG 4
#define KF_HEADER_LEN 8
#define VIMS_HEADER_LEN 4

static  void vj_server_log_msg(vj_server *vje, int link_id, char *buf, int buf_len)
{ 
  	vj_link **Link = (vj_link**) vje->link;
		
    fprintf(vje->logfd, "received %d bytes from handle %d (link %d)\n", buf_len,Link[link_id]->handle, link_id );
    printbuf( vje->logfd, (uint8_t*) buf, buf_len );
}

/*
 * Multicast VIMS arrives as datagrams, each holding whole messages. The
 * current datagram is kept in recv_buf and consumed from there; a new one is
 * only received (without blocking) at a message boundary (may_fetch).
 * Returns the number of bytes copied, 0 when nothing is available, -1 on error.
 */
static int vj_server_mcast_read(vj_server *vje, int link_id, char *buffer, int len, int may_fetch)
{
    vj_link *l = vj_server_get_link( vje, link_id );
    vj_proto **proto = (vj_proto**) vje->protocol;

    if( !l || len <= 0 )
        return 0;

    if( l->mcast_pos >= l->mcast_len ) {
        ssize_t n;

        l->mcast_pos = 0;
        l->mcast_len = 0;

        if( !may_fetch || !proto || !proto[0] || !proto[0]->r )
            return 0;

        do {
            n = recv( proto[0]->r->sock_fd, vje->recv_buf, (size_t) vje->recv_bufsize, MSG_DONTWAIT );
        } while( n < 0 && errno == EINTR );

        if( n < 0 ) {
            if( errno == EAGAIN || errno == EWOULDBLOCK )
                return 0;
            veejay_msg(VEEJAY_MSG_ERROR, "Multicast receive error: %s", strerror(errno));
            return -1;
        }

        if( n == 0 )
            return 0;

        l->mcast_len = (int) n;

        if( vje->logfd )
            vj_server_log_msg( vje, link_id, vje->recv_buf, l->mcast_len );
    }

    const int avail = l->mcast_len - l->mcast_pos;
    const int c = ( len < avail ) ? len : avail;

    memcpy( buffer, vje->recv_buf + l->mcast_pos, (size_t) c );
    l->mcast_pos += c;

    return c;
}

/* drop the rest of the current multicast datagram */
static void vj_server_mcast_discard(vj_server *vje, int link_id)
{
    vj_link *l = vj_server_get_link( vje, link_id );
    if( l ) {
        l->mcast_pos = 0;
        l->mcast_len = 0;
    }
}

static int vj_server_socket_consume(vj_server *vje, int sock_fd, int link_id, char *buffer, int buf_size, int flag)
{
    ssize_t n = 0;

    if( vje->use_mcast )
        return vj_server_mcast_read( vje, link_id, buffer, buf_size, 1 );

    do {
        n = recv(sock_fd, buffer, buf_size, flag);
    } while(n < 0 && errno == EINTR);
	
    if( n == -1 ) {
        if(errno == EAGAIN || errno == EWOULDBLOCK)
            return 0;
        veejay_msg(VEEJAY_MSG_ERROR, "Error: %s", strerror(errno));
        return -1;
    }
    else if ( n == 0 ) {
        veejay_msg( VEEJAY_MSG_WARNING, "Remote has disconnected");
        return -1;
    }

    if(n > (ssize_t)buf_size)
        n = (ssize_t)buf_size;

    if( vje->logfd ) {
        vj_server_log_msg( vje, link_id, buffer, (int) n );
    }
    return (int) n;
}


/* a stalled client may hold the render thread for at most this long between two chunks */
#define VJ_SERVER_RECV_IDLE_MS 250
/* a whole message must arrive within this base time plus 1 ms per
   VJ_SERVER_RECV_MIN_RATE bytes (about 1 MB/s, so multi-MB uploads over a
   slower remote link still make it), while a client trickling bytes cannot
   hold the render thread indefinitely */
#define VJ_SERVER_RECV_BASE_MS 2000
#define VJ_SERVER_RECV_MIN_RATE 1024
/* upper bound for the payload of a K (keyframe) or X (long string) message */
#define VJ_SERVER_MAX_LONG_MSG (64 * 1024 * 1024)

/*
 * Read exactly len bytes of a message whose first byte has arrived.  The
 * socket is read without blocking; when no data arrives within
 * VJ_SERVER_RECV_IDLE_MS, or the whole message does not arrive before its
 * deadline, the client is considered broken.
 * Returns len, or -1 on error, disconnect or timeout.
 */
static int vj_server_recv_exact(vj_server *vje, int sock_fd, int link_id, char *buffer, int len)
{
    int got = 0;
    long long deadline;

    if( len <= 0 )
        return -1;

    /* a message never spans two datagrams */
    if( vje->use_mcast )
        return vj_server_mcast_read( vje, link_id, buffer, len, 0 );

    deadline = vj_server_now_ms() + VJ_SERVER_RECV_BASE_MS + (long long) len / VJ_SERVER_RECV_MIN_RATE;

    while( got < len ) {
        ssize_t n = recv( sock_fd, buffer + got, (size_t)(len - got), MSG_DONTWAIT );
        if( n > 0 ) {
            got += (int) n;
            continue;
        }
        if( n == 0 ) {
            veejay_msg( VEEJAY_MSG_WARNING, "Remote has disconnected");
            return -1;
        }
        if( errno == EINTR )
            continue;
        if( errno != EAGAIN && errno != EWOULDBLOCK ) {
            veejay_msg(VEEJAY_MSG_ERROR, "Error: %s", strerror(errno));
            return -1;
        }

        long long left = deadline - vj_server_now_ms();
        if( left <= 0 ) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "VIMS message from link %d too slow (%d of %d bytes)",
                       link_id, got, len );
            return -1;
        }

        struct pollfd pfd;
        pfd.fd = sock_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int r;
        do {
            r = poll( &pfd, 1, left < VJ_SERVER_RECV_IDLE_MS ? (int) left : VJ_SERVER_RECV_IDLE_MS );
        } while( r < 0 && errno == EINTR );

        if( r == 0 ) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "VIMS message from link %d incomplete after %d ms (%d of %d bytes)",
                       link_id, VJ_SERVER_RECV_IDLE_MS, got, len );
            return -1;
        }
        if( r < 0 ) {
            veejay_msg(VEEJAY_MSG_ERROR, "Error: %s", strerror(errno));
            return -1;
        }
    }

    if( vje->logfd )
        vj_server_log_msg( vje, link_id, buffer, len );

    return len;
}

/* parse a fixed-width K/X size header; returns the size or -1 */
static int vj_server_parse_long_size(vj_server *vje, int sock_fd, int link_id, const char *what)
{
    char t_hdr[KF_HEADER_LEN + 1];
    int size = 0;

    if( vj_server_recv_exact( vje, sock_fd, link_id, t_hdr, KF_HEADER_LEN ) != KF_HEADER_LEN )
        return -1;
    t_hdr[KF_HEADER_LEN] = '\0';

    if( sscanf(t_hdr, "%8d", &size ) != 1 || size <= 0 || size > VJ_SERVER_MAX_LONG_MSG ) {
        veejay_msg(VEEJAY_MSG_ERROR, "VIMS %s-message is corrupted (size '%s')", what, t_hdr);
        return -1;
    }
    return size;
}

static int vj_server_update_get_msg_kf(vj_server *vje, int sock_fd, int link_id, int *num_msg)
{
	vj_link **Link = (vj_link**) vje->link;
    // KF messages have no null termination, their payload is packed ints
    int buf_size = vj_server_parse_long_size( vje, sock_fd, link_id, "K" );
    if( buf_size <= 0 )
        return -1;

    char *buf = (char*) vj_calloc( sizeof(char) * ((size_t) buf_size + 1u) );
    if(!buf) {
        veejay_msg(VEEJAY_MSG_ERROR, "Out of memory error");
        return -1;
    }

    int msg_size = vj_server_recv_exact( vje, sock_fd, link_id, buf, buf_size );
    if( msg_size <= 0 ) {
	free(buf);
        return -1;
    }

    _vj_put_kf_msg(vje, link_id, buf, msg_size, *num_msg);
    Link[link_id]->m_queue[*num_msg]->allocated = 1;

    *num_msg = *num_msg + 1;
    
    return 1;
}

static int vj_server_update_get_msg_long(vj_server *vje, int sock_fd, int link_id, int *num_msg)
{
	vj_link **Link = (vj_link**) vje->link;
    int buf_size = vj_server_parse_long_size( vje, sock_fd, link_id, "X" );
    if( buf_size <= 0 )
        return -1;

    char *buf = (char*) vj_calloc( sizeof(char) * ((size_t)buf_size + 1u) );
    if(!buf) {
        veejay_msg(VEEJAY_MSG_ERROR, "Out of memory error");
        return -1;
    }

    int msg_size = vj_server_recv_exact( vje, sock_fd, link_id, buf, buf_size );
    if( msg_size <= 0 ) {
	free(buf);
        return -1;
    }

    buf[msg_size] = '\0';

    _vj_put_kf_msg(vje, link_id, buf, msg_size, *num_msg);
    Link[link_id]->m_queue[*num_msg]->allocated = 1;

    *num_msg = *num_msg + 1;

    return 1;
}


static int vj_server_update_get_msg_vd(vj_server *vje, int sock_fd, int link_id, int *num_msg)
{
	vj_link **Link = (vj_link**) vje->link;
    char v_hdr[VIMS_HEADER_LEN+1] = { 0 };
    if( vj_server_recv_exact( vje, sock_fd, link_id, v_hdr, VIMS_HEADER_LEN ) != VIMS_HEADER_LEN )
        return -1;

    v_hdr[VIMS_HEADER_LEN] = '\0';

	int parsed_size = 0;
	if (sscanf(v_hdr, "%3dD", &parsed_size) != 1 || parsed_size < 0) {
		veejay_msg(VEEJAY_MSG_ERROR, "VIMS V-message is corrupted (header '%s')", v_hdr);
		return -1;
	}

	if( parsed_size == 0 )
		return 1; /* empty message, nothing to queue */

	int buf_size = parsed_size;

    int msg_buf_size = buf_size + 1; // messages are null terminated but not sent with null termination

    char *buf = (char*) vj_simple_pool_alloc( Link[link_id]->pool, msg_buf_size );
    if(!buf) {
        veejay_msg(VEEJAY_MSG_ERROR, "Not enough space in pool to queue received VIMS message");
        return -1;
    }
    
    int msg_size = vj_server_recv_exact( vje, sock_fd, link_id, buf, buf_size );
    if( msg_size <= 0) {
        return -1;
    }

    buf[ msg_size ] = '\0';

    _vj_put_kf_msg(vje, link_id, buf, msg_size, *num_msg);

    *num_msg = *num_msg + 1;

    return 1;
}

static int vj_server_update_get_msg_type(vj_server *vje, int sock_fd, int link_id)
{
    char ptr[1];

    int result = vj_server_socket_consume( vje, sock_fd, link_id, ptr, 1, MSG_DONTWAIT );
    if( result == -1 )
        return -1;
    if( result == 0 )
        return 0;

    switch( ptr[0] ) {
        case 'D':
            return V_TYPE_VIMS_DATA;
        case 'V':
            return V_TYPE_VIMS_VIDEO;
        case 'K':
            return V_TYPE_VIMS_KF;
        case 'X':
            return V_TYPE_VIMS_LONG;
   }

   veejay_msg(VEEJAY_MSG_ERROR, "Expected VIMS header token D,V,K or X"); 

   return -1; 
}

static int vj_server_msg_pending(vj_server *vje, int id)
{
	int sock_fd;
	vj_link *l = vj_server_get_link( vje, id );

	if( !l || !l->in_use )
		return 0;

	/* multicast reads from the receiver socket and never uses sock_fd:
	   any non zero value means "try to read" (reads do not block) */
	if( vje->use_mcast )
		return 1;

	sock_fd = l->handle;

	if( sock_fd < 0 || !FD_ISSET( sock_fd, &(vje->fds)) )
		return 0; //@ nothing to receive, fall through

    return sock_fd;
}

static int vj_server_queue_vims_messages( vj_server *vje, int sock_fd, int id )
{
	vj_link **Link = (vj_link**) vje->link;
    int msg_type = -1;
    int num_msg = 0;

    // consume the whole buffer and prepare the message queue
    while( (msg_type=vj_server_update_get_msg_type(vje,sock_fd, id)) > 0 ) {

        if( num_msg >= VJ_MAX_PENDING_MSG ) {
            if( vje->use_mcast ) {
                /* put the type token back: the rest of the datagram is
                   handled by the next update */
                Link[id]->mcast_pos --;
                goto gremlin_pool;
            }
            veejay_msg(VEEJAY_MSG_ERROR, "Queue too small to handle all VIMS messages");
            vj_server_flush(sock_fd);
            goto gremlin_pool;
        }

        switch( msg_type ) {
            case V_TYPE_VIMS_KF:
                if( vj_server_update_get_msg_kf(vje,sock_fd, id, &num_msg) == -1 )
                    goto broken_link;
                break;
            case V_TYPE_VIMS_LONG:
                if( vj_server_update_get_msg_long(vje,sock_fd, id, &num_msg) == -1 )
                    goto broken_link;
                break;
            case V_TYPE_VIMS_DATA:
            case V_TYPE_VIMS_VIDEO:
                if( vj_server_update_get_msg_vd(vje,sock_fd, id, &num_msg) == -1 )
                  goto broken_link;
                break;
        }
    }     

    /* multicast: a datagram with garbage instead of a type token is dropped */
    if( msg_type < 0 && vje->use_mcast )
        vj_server_mcast_discard( vje, id );

    goto gremlin_pool;

broken_link:
    /* the rest of the stream cannot be trusted: run what arrived intact, then drop the link.
       Multicast has no link to drop: only the rest of the datagram is discarded. */
    if( !vje->use_mcast )
        Link[id]->broken = 1;
    else
        vj_server_mcast_discard( vje, id );

gremlin_pool:
        
	Link[id]->n_queued = num_msg;
	Link[id]->n_retrieved = 0;

    return num_msg;
}

int	vj_server_update( vj_server *vje, int id )
{
	vj_link **Link = (vj_link**) vje->link;
	if( !vj_server_get_link( vje, id ) )
		return -1;

	if( Link[id]->pool || Link[id]->n_queued > 0 )
		_vj_server_empty_queue(vje, id);

    if( Link[id]->broken ) {
        veejay_msg(VEEJAY_MSG_WARNING, "Closing link %d after an incomplete or corrupted VIMS message", id);
        return -1;
    }

    int sock_fd = vj_server_msg_pending( vje,id );
    if( sock_fd == 0 )
        return 0;

    /* D/V messages are queued in the pool */
    vj_server_init_msg_pool( vje, id );
    if( !Link[id]->pool )
        return 0;

    return vj_server_queue_vims_messages(vje, sock_fd, id );
}

void vj_server_shutdown(vj_server *vje)
{
	int i;
	if(vje->discovery_fd >= 0) {
		close(vje->discovery_fd);
		vje->discovery_fd = -1;
	}
	vj_link **Link = (vj_link**) vje->link;
	int k = VJ_MAX_CONNECTIONS;

	if( vje->logfd ) {
		fclose( vje->logfd );
	}

	if(vje->use_mcast) k = 1;
    
	for(i=0; i < k; i++)
	{
		int j;
		for( j = 0; j < Link[i]->n_queued; j ++ ) {
			if( Link[i]->m_queue[j]->allocated && Link[i]->m_queue[j]->msg )
				free( Link[i]->m_queue[j]->msg );
		}
		if( Link[i]->orphan_msg )
			free( Link[i]->orphan_msg );

		if( Link[i]->in_use) 
			close(Link[i]->handle);
		if( Link[i]->pool)
			vj_simple_pool_free( Link[i]->pool );
		if( Link[i]->lin_queue)
			free( Link[i]->lin_queue );
		if( Link[i]->m_queue )
			free( Link[i]->m_queue );
		if( Link[i] ) free( Link[i] );
   	}

	if(!vje->use_mcast)	
	{
		for(i = 0; i < vje->n_listen_handles; i ++ ) {
			if( vje->listen_handles[i] > 0 )
				close(vje->listen_handles[i]);
		}
	}
	else
	{
		vj_proto **proto = (vj_proto**) vje->protocol;
		mcast_close_sender( proto[0]->s );
		mcast_close_receiver( proto[0]->r );
		if(proto[0])
			free(proto[0]);
		if(proto) free(proto);
	}

	if( vje->recv_buf )
		free(vje->recv_buf);

	free(vje->link);
	free(vje);
}

int	vj_server_link_used( vj_server *vje, int link_id)
{
	vj_link *l = vj_server_get_link( vje, link_id );
	return l ? l->in_use : 0;
}

char *vj_server_retrieve_msg(vj_server *vje, int id, int *str_len )
{
	vj_link **Link = (vj_link**) vje->link;
	vj_link *l = vj_server_get_link( vje, id );
   	if (!l || !l->in_use)
		return NULL;

	int index = Link[id]->n_retrieved;

	if( index >= Link[id]->n_queued )
		return NULL; // done

	char *msg = Link[id]->m_queue[index]->msg;
	int len = Link[id]->m_queue[index]->len;

	index ++;
	Link[id]->n_retrieved = index;

	*str_len = len;

	//msg is in pool, no need to free it
	return msg;
}

static int score_ip_address(const char *ip) {
	struct in_addr addr;
	int allow_internet = vj_server_env_enabled("VEEJAY_ALLOW_BIND_INTERNET");
	if(inet_pton(AF_INET, ip, &addr) != 1)
		return -1;
	if(vj_server_addr_loopback(addr)) return 0;
	if(vj_server_addr_linklocal(addr)) return 1;
	if(vj_server_addr_private_lan(addr)) return 3;
	return allow_internet ? 2 : -1;
}

char *vj_server_find_best_ip()
{
    struct ifaddrs *ifaddr, *ifa;
    char *best_ip = NULL;
    int best_score = -1;

    if (getifaddrs(&ifaddr) == -1) return NULL;

    for (ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;

        char host[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, &((struct sockaddr_in *)ifa->ifa_addr)->sin_addr, 
                      host, sizeof(host))) {
            int score = score_ip_address(host);
            if (score < 0) continue;
            if (score > best_score) {
                best_score = score;
                if (best_ip) free(best_ip);
                best_ip = vj_strdup(host);
            }
        }
    }

    freeifaddrs(ifaddr);
    return best_ip;
}

vj_origin_info vj_server_get_origin_info(vj_server *vjs)
{
    vj_origin_info info;
    veejay_memset(&info, 0, sizeof(vj_origin_info));

    char hostname[128];
    if (gethostname(hostname, sizeof(hostname)) < 0) {
        snprintf(hostname, sizeof(hostname), "veejay-node");
    } else {
        hostname[sizeof(hostname) - 1] = '\0';
    }

    snprintf(info.origin_id, sizeof(info.origin_id), "%s:%u", 
             hostname, ntohs(vjs->myself.sin_port));

    char *ip_str = vj_server_find_best_ip();
    if (ip_str) { 
        snprintf(info.ip, sizeof(info.ip), "%s", ip_str);
        free(ip_str);
    } else {
        snprintf(info.ip, sizeof(info.ip), "127.0.0.1");
    }

    info.port = ntohs(vjs->myself.sin_port);
    
    // info.protocol_version = //FIXME

    return info;
}
