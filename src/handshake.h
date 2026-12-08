#ifndef HANDSHAKE_H
#define HANDSHAKE_H

#include <stdint.h>
#include <stdbool.h>
#include "Limelight.h"

typedef struct {
    char address[64];
    char client_cert_path[256];
    char client_key_path[256];
    char server_cert_hash_path[256];
    char unique_id[64];
    char rtsp_session_url[256];
    char server_app_version[32]; // e.g. "7.1.431.0" from /serverinfo
    char server_hostname[64];    // Optional host display name from /serverinfo <hostname>
} handshake_info_t;

#define MAX_APP_ENTRIES 32

typedef struct {
    int id;
    char name[64];
} ps3_app_entry_t;

typedef struct {
    ps3_app_entry_t apps[MAX_APP_ENTRIES];
    int count;
} ps3_app_list_t;

int hv_init(handshake_info_t *info, const char *address);
int hv_get_server_info(handshake_info_t *info);
int hv_get_first_appid(handshake_info_t *info);
int hv_get_app_list(handshake_info_t *info, ps3_app_list_t *list);
int hv_is_paired(handshake_info_t *info);
int hv_pair(handshake_info_t *info, const char *pin);
int hv_launch(handshake_info_t *info, int app_id, const char *rikey, int rikeyid);

// Internal helpers (could be exposed if needed)
int hv_generate_credentials(handshake_info_t *info);
int hv_host_has_cert(const char *address);
int hv_delete_host_credentials(const char *address);

#endif
