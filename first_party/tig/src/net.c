#include "tig/net.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "tig/debug.h"
#include "tig/file.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN 1
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET tig_sock_t;
#define TIG_INVALID_SOCK INVALID_SOCKET
#define tig_sock_close closesocket
static bool tig_sock_would_block(void)
{
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
}
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int tig_sock_t;
#define TIG_INVALID_SOCK (-1)
#define tig_sock_close close
static bool tig_sock_would_block(void)
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS;
}
#endif

/* Wire frame types: [uint8 kind][uint32 le length][payload] */
#define FRAME_HELLO 1
#define FRAME_WELCOME 2
#define FRAME_APP 3
#define FRAME_XFER_START 4
#define FRAME_XFER_DATA 5
#define FRAME_XFER_END 6

#define FRAME_HDR_SIZE 5
#define MAX_FRAME_SIZE (4 * 1024 * 1024)
#define XFER_CHUNK_SIZE 8192

typedef struct XferOut {
    char dst_path[256];
    TigFile* file;
    TigNetXferCallback cb;
    struct XferOut* next;
} XferOut;

typedef struct NetPeer {
    tig_sock_t sock;
    bool active;
    bool waiting;
    bool loading;
    char name[64];

    /* Receive buffer */
    uint8_t* rx_buf;
    size_t rx_cap;
    size_t rx_len;

    /* Send buffer */
    uint8_t* tx_buf;
    size_t tx_cap;
    size_t tx_len;
    size_t tx_off;

    /* Outgoing file transfer queue */
    XferOut* xfer_head;
    XferOut* xfer_tail;
    int xfer_count;

    /* Incoming file transfer state */
    TigFile* rx_xfer_file;
    char rx_xfer_path[256];
} NetPeer;

static bool g_net_initialized = false;
static bool g_net_active = false;
static bool g_net_is_host = false;
static int g_local_client_id = 0;
static int g_current_sender_id = 0;
static int g_batch_depth = 0;
static uint64_t g_session_start_ms = 0;

static tig_sock_t g_listen_sock = TIG_INVALID_SOCK;
static NetPeer g_peers[TIG_NET_MAX_PLAYERS];

static char g_local_client_name[64] = "Player";
static char g_server_name[64] = "Arcanum";
static char g_server_desc[256] = "Description";
static int g_max_players = TIG_NET_MAX_PLAYERS;
static unsigned int g_server_options = 0;
static char g_connect_host[128] = "127.0.0.1";
static uint16_t g_connect_port = TIG_NET_DEFAULT_PORT;

static TigNetMessageCallback g_msg_cb = NULL;
static TigNetValidateCallback g_val_cb = NULL;
static TigNetEventCallback g_event_cb = NULL;

static void write_u32_le(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static uint32_t read_u32_le(const uint8_t* p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static bool set_nonblocking(tig_sock_t s)
{
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
#ifdef _WIN32
    u_long mode = 1;
    return ioctlsocket(s, FIONBIO, &mode) == 0;
#else
    int flags = fcntl(s, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    return fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

static void peer_reset(NetPeer* p)
{
    if (p->sock != TIG_INVALID_SOCK) {
        tig_sock_close(p->sock);
        p->sock = TIG_INVALID_SOCK;
    }
    if (p->rx_xfer_file != NULL) {
        tig_file_fclose(p->rx_xfer_file);
        p->rx_xfer_file = NULL;
    }
    while (p->xfer_head != NULL) {
        XferOut* x = p->xfer_head;
        p->xfer_head = x->next;
        if (x->file != NULL) {
            tig_file_fclose(x->file);
        }
        free(x);
    }
    p->xfer_tail = NULL;
    p->xfer_count = 0;

    free(p->rx_buf);
    free(p->tx_buf);
    memset(p, 0, sizeof(*p));
    p->sock = TIG_INVALID_SOCK;
}

static bool peer_queue_frame(NetPeer* p, uint8_t kind, const void* payload, uint32_t len)
{
    if (p->sock == TIG_INVALID_SOCK) {
        return false;
    }

    size_t need = FRAME_HDR_SIZE + (size_t)len;
    if (p->tx_off > 0 && p->tx_len == p->tx_off) {
        p->tx_len = 0;
        p->tx_off = 0;
    }
    if (p->tx_len + need > p->tx_cap) {
        /* Compact first if possible. */
        if (p->tx_off > 0) {
            size_t rem = p->tx_len - p->tx_off;
            memmove(p->tx_buf, p->tx_buf + p->tx_off, rem);
            p->tx_len = rem;
            p->tx_off = 0;
        }
        if (p->tx_len + need > p->tx_cap) {
            size_t new_cap = p->tx_cap ? p->tx_cap * 2 : 16384;
            while (new_cap < p->tx_len + need) {
                new_cap *= 2;
            }
            uint8_t* nb = (uint8_t*)realloc(p->tx_buf, new_cap);
            if (nb == NULL) {
                return false;
            }
            p->tx_buf = nb;
            p->tx_cap = new_cap;
        }
    }

    uint8_t* dst = p->tx_buf + p->tx_len;
    dst[0] = kind;
    write_u32_le(dst + 1, len);
    if (len > 0 && payload != NULL) {
        memcpy(dst + FRAME_HDR_SIZE, payload, len);
    }
    p->tx_len += need;
    return true;
}

static bool peer_flush(NetPeer* p)
{
    if (p->sock == TIG_INVALID_SOCK) {
        return false;
    }
    while (p->tx_off < p->tx_len) {
        int n = (int)send(p->sock, (const char*)(p->tx_buf + p->tx_off), (int)(p->tx_len - p->tx_off), 0);
        if (n > 0) {
            p->tx_off += (size_t)n;
        } else if (n < 0 && tig_sock_would_block()) {
            break;
        } else {
            return false;
        }
    }
    if (p->tx_off == p->tx_len) {
        p->tx_len = 0;
        p->tx_off = 0;
    }
    return true;
}

static void peer_pump_xfer(int idx)
{
    NetPeer* p = &g_peers[idx];
    if (p->sock == TIG_INVALID_SOCK || p->xfer_head == NULL) {
        return;
    }
    /* Keep tx queue bounded while streaming chunks. */
    if (p->tx_len - p->tx_off > 65536) {
        return;
    }

    XferOut* x = p->xfer_head;
    uint8_t chunk[XFER_CHUNK_SIZE];
    size_t n = tig_file_fread(chunk, 1, sizeof(chunk), x->file);
    if (n > 0) {
        peer_queue_frame(p, FRAME_XFER_DATA, chunk, (uint32_t)n);
    }
    if (n < sizeof(chunk)) {
        peer_queue_frame(p, FRAME_XFER_END, NULL, 0);
        tig_file_fclose(x->file);
        x->file = NULL;
        TigNetXferCallback cb = x->cb;
        char finished_path[256];
        SDL_strlcpy(finished_path, x->dst_path, sizeof(finished_path));

        p->xfer_head = x->next;
        if (p->xfer_head == NULL) {
            p->xfer_tail = NULL;
        }
        if (p->xfer_count > 0) {
            p->xfer_count--;
        }
        free(x);

        /* Start next queued transfer if any. */
        if (p->xfer_head != NULL) {
            peer_queue_frame(p, FRAME_XFER_START, p->xfer_head->dst_path, (uint32_t)(strlen(p->xfer_head->dst_path) + 1));
        }

        if (cb != NULL) {
            cb(finished_path, idx, true);
        }
    }
}

static void handle_peer_frame(int idx, uint8_t kind, uint8_t* payload, uint32_t len)
{
    NetPeer* p = &g_peers[idx];
    switch (kind) {
    case FRAME_HELLO:
        if (g_net_is_host && len > 0) {
            size_t copy_len = len < sizeof(p->name) - 1 ? len : sizeof(p->name) - 1;
            memcpy(p->name, payload, copy_len);
            p->name[copy_len] = '\0';
        }
        break;
    case FRAME_WELCOME:
        if (!g_net_is_host && len >= 8) {
            g_local_client_id = (int)read_u32_le(payload);
            g_server_options = read_u32_le(payload + 4);
            if (g_local_client_id >= 0 && g_local_client_id < TIG_NET_MAX_PLAYERS) {
                g_peers[g_local_client_id].active = true;
                SDL_strlcpy(g_peers[g_local_client_id].name, g_local_client_name, sizeof(g_peers[g_local_client_id].name));
            }
        }
        break;
    case FRAME_APP:
        if (len >= 4) {
            if (g_val_cb == NULL || g_val_cb(payload)) {
                g_current_sender_id = idx;
                if (g_msg_cb != NULL) {
                    g_msg_cb(payload);
                }
            }
        }
        break;
    case FRAME_XFER_START:
        if (p->rx_xfer_file != NULL) {
            tig_file_fclose(p->rx_xfer_file);
            p->rx_xfer_file = NULL;
        }
        if (len > 0 && len < sizeof(p->rx_xfer_path)) {
            memcpy(p->rx_xfer_path, payload, len);
            p->rx_xfer_path[len - 1] = '\0';
            p->rx_xfer_file = tig_file_fopen(p->rx_xfer_path, "wb");
        }
        break;
    case FRAME_XFER_DATA:
        if (p->rx_xfer_file != NULL && len > 0) {
            tig_file_fwrite(payload, 1, len, p->rx_xfer_file);
        }
        break;
    case FRAME_XFER_END:
        if (p->rx_xfer_file != NULL) {
            tig_file_fclose(p->rx_xfer_file);
            p->rx_xfer_file = NULL;
            if (g_event_cb != NULL) {
                g_event_cb(TIG_NET_EVENT_XFER_COMPLETE, idx, p->rx_xfer_path, (int)strlen(p->rx_xfer_path) + 1);
            }
        }
        break;
    default:
        break;
    }
}

static void peer_disconnect(int idx)
{
    bool was_host = g_net_is_host;
    peer_reset(&g_peers[idx]);
    if (g_event_cb != NULL) {
        if (was_host) {
            g_event_cb(TIG_NET_EVENT_CLIENT_LEFT, idx, NULL, 0);
        } else {
            g_net_active = false;
            g_event_cb(TIG_NET_EVENT_HOST_DISCONNECTED, idx, NULL, 0);
        }
    }
}

static void peer_poll_rx(int idx)
{
    NetPeer* p = &g_peers[idx];
    if (p->sock == TIG_INVALID_SOCK) {
        return;
    }

    uint8_t tmp[4096];
    for (;;) {
        int n = (int)recv(p->sock, (char*)tmp, (int)sizeof(tmp), 0);
        if (n > 0) {
            if (p->rx_len + (size_t)n > p->rx_cap) {
                size_t new_cap = p->rx_cap ? p->rx_cap * 2 : 16384;
                while (new_cap < p->rx_len + (size_t)n) {
                    new_cap *= 2;
                }
                uint8_t* nb = (uint8_t*)realloc(p->rx_buf, new_cap);
                if (nb == NULL) {
                    peer_disconnect(idx);
                    return;
                }
                p->rx_buf = nb;
                p->rx_cap = new_cap;
            }
            memcpy(p->rx_buf + p->rx_len, tmp, (size_t)n);
            p->rx_len += (size_t)n;
        } else if (n == 0) {
            peer_disconnect(idx);
            return;
        } else {
            if (!tig_sock_would_block()) {
                peer_disconnect(idx);
                return;
            }
            break;
        }
    }

    size_t off = 0;
    while (p->rx_len - off >= FRAME_HDR_SIZE) {
        uint8_t kind = p->rx_buf[off];
        uint32_t flen = read_u32_le(p->rx_buf + off + 1);
        if (flen > MAX_FRAME_SIZE) {
            peer_disconnect(idx);
            return;
        }
        if (p->rx_len - off < FRAME_HDR_SIZE + (size_t)flen) {
            break;
        }
        handle_peer_frame(idx, kind, p->rx_buf + off + FRAME_HDR_SIZE, flen);
        off += FRAME_HDR_SIZE + (size_t)flen;
        if (!p->active && p->sock == TIG_INVALID_SOCK) {
            return;
        }
    }

    if (off > 0) {
        size_t rem = p->rx_len - off;
        if (rem > 0) {
            memmove(p->rx_buf, p->rx_buf + off, rem);
        }
        p->rx_len = rem;
    }
}

int tig_net_init(void)
{
    if (g_net_initialized) {
        return TIG_OK;
    }

#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        return TIG_ERR_GENERIC;
    }
#endif

    for (int i = 0; i < TIG_NET_MAX_PLAYERS; i++) {
        memset(&g_peers[i], 0, sizeof(g_peers[i]));
        g_peers[i].sock = TIG_INVALID_SOCK;
    }
    g_listen_sock = TIG_INVALID_SOCK;
    g_net_initialized = true;
    return TIG_OK;
}

void tig_net_exit(void)
{
    if (!g_net_initialized) {
        return;
    }
    tig_net_stop();
#ifdef _WIN32
    WSACleanup();
#endif
    g_net_initialized = false;
}

bool tig_net_is_active(void)
{
    return g_net_active;
}

bool tig_net_is_host(void)
{
    return g_net_active && g_net_is_host;
}

void tig_net_set_connect_address(const char* host, uint16_t port)
{
    if (host != NULL && host[0] != '\0') {
        SDL_strlcpy(g_connect_host, host, sizeof(g_connect_host));
    }
    if (port != 0) {
        g_connect_port = port;
    }
}

int tig_net_host_on(uint16_t port)
{
    if (!g_net_initialized && tig_net_init() != TIG_OK) {
        return TIG_ERR_GENERIC;
    }
    tig_net_stop();

    tig_sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == TIG_INVALID_SOCK) {
        return TIG_ERR_GENERIC;
    }

    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port ? port : TIG_NET_DEFAULT_PORT);

    if (bind(s, (struct sockaddr*)&addr, sizeof(addr)) != 0 || listen(s, TIG_NET_MAX_PLAYERS) != 0) {
        tig_sock_close(s);
        return TIG_ERR_GENERIC;
    }

    set_nonblocking(s);
    g_listen_sock = s;
    g_net_is_host = true;
    g_net_active = true;
    g_local_client_id = 0;
    g_session_start_ms = SDL_GetTicks();

    g_peers[0].active = true;
    SDL_strlcpy(g_peers[0].name, g_local_client_name, sizeof(g_peers[0].name));
    return TIG_OK;
}

int tig_net_connect_to(const char* host, uint16_t port)
{
    if (!g_net_initialized && tig_net_init() != TIG_OK) {
        return TIG_ERR_GENERIC;
    }
    tig_net_stop();

    const char* target_host = (host != NULL && host[0] != '\0') ? host : g_connect_host;
    uint16_t target_port = port ? port : g_connect_port;

    struct addrinfo hints;
    struct addrinfo* res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)target_port);
    if (getaddrinfo(target_host, port_str, &hints, &res) != 0 || res == NULL) {
        return TIG_ERR_GENERIC;
    }

    tig_sock_t s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == TIG_INVALID_SOCK) {
        freeaddrinfo(res);
        return TIG_ERR_GENERIC;
    }

    if (connect(s, res->ai_addr, (int)res->ai_addrlen) != 0) {
        tig_sock_close(s);
        freeaddrinfo(res);
        return TIG_ERR_GENERIC;
    }
    freeaddrinfo(res);

    set_nonblocking(s);
    g_peers[0].sock = s;
    g_peers[0].active = true;
    g_net_is_host = false;
    g_net_active = true;
    g_local_client_id = 1;
    g_session_start_ms = SDL_GetTicks();

    peer_queue_frame(&g_peers[0], FRAME_HELLO, g_local_client_name, (uint32_t)(strlen(g_local_client_name) + 1));
    peer_flush(&g_peers[0]);
    return TIG_OK;
}

int tig_net_start_client(void)
{
    return tig_net_connect_to(g_connect_host, g_connect_port);
}

void tig_net_start_server(void)
{
    tig_net_host_on(g_connect_port);
}

int tig_net_stop(void)
{
    if (g_listen_sock != TIG_INVALID_SOCK) {
        tig_sock_close(g_listen_sock);
        g_listen_sock = TIG_INVALID_SOCK;
    }
    for (int i = 0; i < TIG_NET_MAX_PLAYERS; i++) {
        peer_reset(&g_peers[i]);
    }
    g_net_active = false;
    g_net_is_host = false;
    g_local_client_id = 0;
    g_current_sender_id = 0;
    g_batch_depth = 0;
    return TIG_OK;
}

void tig_net_reset_connection(void)
{
    tig_net_stop();
}

void tig_net_on_message(TigNetMessageCallback cb)
{
    g_msg_cb = cb;
}

void tig_net_on_message_validation(TigNetValidateCallback cb)
{
    g_val_cb = cb;
}

void tig_net_on_network_event(TigNetEventCallback cb)
{
    g_event_cb = cb;
}

bool tig_net_local_client_set_name(const char* name)
{
    if (name == NULL) {
        return false;
    }
    SDL_strlcpy(g_local_client_name, name, sizeof(g_local_client_name));
    if (g_net_active && g_local_client_id >= 0 && g_local_client_id < TIG_NET_MAX_PLAYERS) {
        SDL_strlcpy(g_peers[g_local_client_id].name, name, sizeof(g_peers[g_local_client_id].name));
    }
    return true;
}

const char* tig_net_client_info_get_name(int client_id)
{
    if (client_id < 0 || client_id >= TIG_NET_MAX_PLAYERS) {
        return "";
    }
    return g_peers[client_id].name;
}

bool tig_net_local_server_set_max_players(int max_players)
{
    if (max_players < 1 || max_players > TIG_NET_MAX_PLAYERS) {
        return false;
    }
    g_max_players = max_players;
    return true;
}

int tig_net_local_server_get_max_players(void)
{
    return g_max_players;
}

bool tig_net_local_server_set_description(const char* desc)
{
    if (desc == NULL) {
        return false;
    }
    SDL_strlcpy(g_server_desc, desc, sizeof(g_server_desc));
    return true;
}

const char* tig_net_local_server_get_description(void)
{
    return g_server_desc;
}

void tig_net_local_server_set_name(const char* name)
{
    if (name != NULL) {
        SDL_strlcpy(g_server_name, name, sizeof(g_server_name));
    }
}

const char* tig_net_local_server_get_name(void)
{
    return g_server_name;
}

void tig_net_local_server_set_options(unsigned int options)
{
    g_server_options = options;
}

unsigned int tig_net_local_server_get_options(void)
{
    return g_server_options;
}

void tig_net_send_app(const void* data, int size, int client_id)
{
    if (!g_net_active || data == NULL || size <= 0) {
        return;
    }

    if (g_net_is_host) {
        if (client_id <= 0 || client_id >= g_max_players) {
            return;
        }
        if (g_peers[client_id].active && g_peers[client_id].sock != TIG_INVALID_SOCK) {
            peer_queue_frame(&g_peers[client_id], FRAME_APP, data, (uint32_t)size);
            if (g_batch_depth == 0) {
                peer_flush(&g_peers[client_id]);
            }
        }
    } else {
        /* Clients always send to host (slot 0). */
        if (g_peers[0].sock != TIG_INVALID_SOCK) {
            peer_queue_frame(&g_peers[0], FRAME_APP, data, (uint32_t)size);
            if (g_batch_depth == 0) {
                peer_flush(&g_peers[0]);
            }
        }
    }
}

void tig_net_send_app_all(const void* data, int size)
{
    if (!g_net_active || data == NULL || size <= 0) {
        return;
    }
    if (g_net_is_host) {
        for (int i = 1; i < g_max_players; i++) {
            if (g_peers[i].active && g_peers[i].sock != TIG_INVALID_SOCK) {
                tig_net_send_app(data, size, i);
            }
        }
    } else {
        tig_net_send_app(data, size, 0);
    }
}

void tig_net_send_app_except(const void* data, int size, int excluded_client_id)
{
    if (!g_net_active || data == NULL || size <= 0) {
        return;
    }
    if (g_net_is_host) {
        for (int i = 1; i < g_max_players; i++) {
            if (i != excluded_client_id && g_peers[i].active && g_peers[i].sock != TIG_INVALID_SOCK) {
                tig_net_send_app(data, size, i);
            }
        }
    } else if (excluded_client_id != 0) {
        tig_net_send_app(data, size, 0);
    }
}

bool tig_net_client_is_active(int client_id)
{
    if (!g_net_active || client_id < 0 || client_id >= TIG_NET_MAX_PLAYERS) {
        return false;
    }
    return g_peers[client_id].active;
}

bool tig_net_client_is_waiting(int client_id)
{
    if (!g_net_active || client_id < 0 || client_id >= TIG_NET_MAX_PLAYERS) {
        return false;
    }
    return g_peers[client_id].waiting;
}

bool tig_net_client_is_loading(int client_id)
{
    if (!g_net_active || client_id < 0 || client_id >= TIG_NET_MAX_PLAYERS) {
        return false;
    }
    return g_peers[client_id].loading;
}

int tig_net_local_client_id(void)
{
    return g_local_client_id;
}

int tig_net_current_sender_id(void)
{
    return g_current_sender_id;
}

void tig_net_client_set_ready(int client_id)
{
    if (client_id >= 0 && client_id < TIG_NET_MAX_PLAYERS) {
        g_peers[client_id].waiting = false;
        g_peers[client_id].loading = false;
    }
}

int tig_net_xfer_count(int client_id)
{
    if (!g_net_active || client_id < 0 || client_id >= TIG_NET_MAX_PLAYERS) {
        return 0;
    }
    return g_peers[client_id].xfer_count;
}

void tig_net_xfer_send_as(const char* src_path, const char* dst_path, int client_id, TigNetXferCallback cb)
{
    if (!g_net_active || src_path == NULL || dst_path == NULL) {
        return;
    }
    int peer_idx = g_net_is_host ? client_id : 0;
    if (peer_idx < 0 || peer_idx >= TIG_NET_MAX_PLAYERS || g_peers[peer_idx].sock == TIG_INVALID_SOCK) {
        if (cb != NULL) {
            cb(dst_path, client_id, false);
        }
        return;
    }

    TigFile* f = tig_file_fopen(src_path, "rb");
    if (f == NULL) {
        if (cb != NULL) {
            cb(dst_path, client_id, false);
        }
        return;
    }

    XferOut* x = (XferOut*)calloc(1, sizeof(*x));
    if (x == NULL) {
        tig_file_fclose(f);
        return;
    }
    SDL_strlcpy(x->dst_path, dst_path, sizeof(x->dst_path));
    x->file = f;
    x->cb = cb;

    NetPeer* p = &g_peers[peer_idx];
    bool was_empty = (p->xfer_head == NULL);
    if (p->xfer_tail != NULL) {
        p->xfer_tail->next = x;
    } else {
        p->xfer_head = x;
    }
    p->xfer_tail = x;
    p->xfer_count++;

    if (was_empty) {
        peer_queue_frame(p, FRAME_XFER_START, x->dst_path, (uint32_t)(strlen(x->dst_path) + 1));
    }
}

void tig_net_xfer_send(const char* src_path, int client_id, TigNetXferCallback cb)
{
    tig_net_xfer_send_as(src_path, src_path, client_id, cb);
}

void tig_net_ping(void)
{
    if (!g_net_active) {
        return;
    }

    if (g_net_is_host && g_listen_sock != TIG_INVALID_SOCK) {
        for (;;) {
            tig_sock_t cs = accept(g_listen_sock, NULL, NULL);
            if (cs == TIG_INVALID_SOCK) {
                break;
            }
            int slot = -1;
            for (int i = 1; i < g_max_players; i++) {
                if (!g_peers[i].active) {
                    slot = i;
                    break;
                }
            }
            if (slot == -1) {
                tig_sock_close(cs);
                continue;
            }
            set_nonblocking(cs);
            g_peers[slot].sock = cs;
            g_peers[slot].active = true;
            g_peers[slot].waiting = true;
            SDL_strlcpy(g_peers[slot].name, "Player", sizeof(g_peers[slot].name));

            uint8_t welcome[8];
            write_u32_le(welcome, (uint32_t)slot);
            write_u32_le(welcome + 4, g_server_options);
            peer_queue_frame(&g_peers[slot], FRAME_WELCOME, welcome, sizeof(welcome));
            peer_flush(&g_peers[slot]);

            if (g_event_cb != NULL) {
                g_event_cb(TIG_NET_EVENT_CLIENT_JOINED, slot, NULL, 0);
            }
        }
    }

    int start = g_net_is_host ? 1 : 0;
    int end = g_net_is_host ? g_max_players : 1;
    for (int i = start; i < end; i++) {
        if (g_peers[i].sock != TIG_INVALID_SOCK) {
            peer_poll_rx(i);
        }
        if (g_peers[i].sock != TIG_INVALID_SOCK) {
            peer_pump_xfer(i);
            peer_flush(&g_peers[i]);
        }
    }
}

void tig_net_flush_all(void)
{
    if (!g_net_active) {
        return;
    }
    int start = g_net_is_host ? 1 : 0;
    int end = g_net_is_host ? g_max_players : 1;
    for (int i = start; i < end; i++) {
        if (g_peers[i].sock != TIG_INVALID_SOCK) {
            peer_flush(&g_peers[i]);
        }
    }
}

void tig_net_begin_batch(void)
{
    g_batch_depth++;
}

void tig_net_end_batch(void)
{
    if (g_batch_depth > 0) {
        g_batch_depth--;
        if (g_batch_depth == 0) {
            tig_net_flush_all();
        }
    }
}

uint32_t tig_net_get_game_time_ms(void)
{
    if (!g_net_active) {
        return 0;
    }
    return (uint32_t)(SDL_GetTicks() - g_session_start_ms);
}
