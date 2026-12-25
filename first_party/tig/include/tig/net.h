#ifndef TIG_NET_H_
#define TIG_NET_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tig/types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TIG_NET_MAX_PLAYERS 8
#define TIG_NET_DEFAULT_PORT 28000

#define TIG_NET_SERVER_PLAYER_KILLING 0x0001
#define TIG_NET_SERVER_FRIENDLY_FIRE 0x0002
#define TIG_NET_SERVER_AUTO_EQUIP 0x0020
#define TIG_NET_SERVER_KEY_SHARING 0x0040

typedef enum TigNetEventType {
    TIG_NET_EVENT_CLIENT_JOINED = 1,
    TIG_NET_EVENT_CLIENT_LEFT = 2,
    TIG_NET_EVENT_HOST_DISCONNECTED = 3,
    TIG_NET_EVENT_XFER_COMPLETE = 4,
    TIG_NET_EVENT_XFER_FAILED = 5,
    TIG_NET_EVENT_CLIENT_LAG = 6,
    TIG_NET_EVENT_CLIENT_RECOVERED = 7,
} TigNetEventType;

typedef void (*TigNetMessageCallback)(void* msg);
typedef bool (*TigNetValidateCallback)(void* msg);
typedef bool (*TigNetEventCallback)(int type, int client_id, void* data, int size);
typedef void (*TigNetXferCallback)(const char* path, int client_id, bool success);

/* Session lifecycle */
int tig_net_init(void);
void tig_net_exit(void);
bool tig_net_is_active(void);
bool tig_net_is_host(void);

int tig_net_host_on(uint16_t port);
int tig_net_connect_to(const char* host, uint16_t port);
int tig_net_start_client(void);
void tig_net_start_server(void);
int tig_net_stop(void);
void tig_net_reset_connection(void);

/* Callbacks */
void tig_net_on_message(TigNetMessageCallback cb);
void tig_net_on_message_validation(TigNetValidateCallback cb);
void tig_net_on_network_event(TigNetEventCallback cb);

/* Configuration */
bool tig_net_local_client_set_name(const char* name);
const char* tig_net_client_info_get_name(int client_id);
bool tig_net_local_server_set_max_players(int max_players);
int tig_net_local_server_get_max_players(void);
bool tig_net_local_server_set_description(const char* desc);
const char* tig_net_local_server_get_description(void);
void tig_net_local_server_set_name(const char* name);
const char* tig_net_local_server_get_name(void);
void tig_net_local_server_set_options(unsigned int options);
unsigned int tig_net_local_server_get_options(void);
void tig_net_set_connect_address(const char* host, uint16_t port);

/* Messaging */
void tig_net_send_app_all(const void* data, int size);
void tig_net_send_app(const void* data, int size, int client_id);
void tig_net_send_app_except(const void* data, int size, int excluded_client_id);

/* Client state */
bool tig_net_client_is_active(int client_id);
bool tig_net_client_is_waiting(int client_id);
bool tig_net_client_is_loading(int client_id);
int tig_net_local_client_id(void);
int tig_net_current_sender_id(void);
void tig_net_client_set_ready(int client_id);

/* File transfer */
int tig_net_xfer_count(int client_id);
void tig_net_xfer_send(const char* src_path, int client_id, TigNetXferCallback cb);
void tig_net_xfer_send_as(const char* src_path, const char* dst_path, int client_id, TigNetXferCallback cb);

/* Main loop / timing */
void tig_net_ping(void);
void tig_net_flush_all(void);
void tig_net_begin_batch(void);
void tig_net_end_batch(void);
uint32_t tig_net_get_game_time_ms(void);

/* Retail symbol aliases preserved for existing decompiled callers */
#define sub_5280F0() tig_net_stop()
#define sub_5286E0() tig_net_ping()
#define sub_529520() tig_net_local_client_id()
#define sub_52A530() tig_net_current_sender_id()
#define sub_52A900() tig_net_get_game_time_ms()
#define sub_52A940() tig_net_begin_batch()
#define sub_52A950() tig_net_end_batch()
#define sub_52A9E0(a) tig_net_client_set_ready(a)
#define sub_52B210() tig_net_flush_all()

#ifdef __cplusplus
}
#endif

#endif /* TIG_NET_H_ */
