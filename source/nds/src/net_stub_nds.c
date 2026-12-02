/**
 * net_stub_nds.c — inert network layer for the Nintendo DS port.
 *
 * The shared game links the whole network stack (net/: sockets, BearSSL,
 * UPnP, matchmaker). The DS port ships none of it: this file provides every
 * symbol the non-net game code references, reporting "no network" so the
 * game runs as in offline mode. The net/ directory is excluded from the DS
 * build (see source/nds/Makefile).
 *
 * The symbol list was computed, not guessed: the shared sources minus the
 * replaced ones were compiled on the host and the undefined symbols read
 * with nm (docs/nds/plan.md, "Symbol census").
 *
 * Offline semantics follow net/network.c: net_should_run_physics() returns 1
 * when no session is active.
 */

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "net_transport.h"
#include "net/matchmaker.h"
#include "net/net_interp.h"

/* ---- transport ---- */

int net_transport_init(void)                         { return 0; }
int net_is_active(void)                              { return 0; }
int net_is_host(void)                                { return 0; }
int net_local_slot(void)                             { return 0; }
int net_host_start(int port)                         { (void)port; return -1; }
int net_client_connect(const char *host_ip, int port){ (void)host_ip; (void)port; return -1; }
int net_discover_send(int port)                      { (void)port; return -1; }
int net_discover_check(char *host_ip, int host_ip_len)
{
    (void)host_ip; (void)host_ip_len;
    return 0;
}
int net_send_to_host(const void *data, int len)      { (void)data; (void)len; return -1; }

void net_set_slot_platform(int slot, const char *platform, uint8_t region)
{
    (void)slot; (void)platform; (void)region;
}
const char *net_get_slot_platform(int slot)          { (void)slot; return ""; }
uint8_t net_get_slot_region(int slot)                { (void)slot; return NET_REGION_UNKNOWN; }

void net_set_slot_name(int slot, const char *name)   { (void)slot; (void)name; }
const char *net_get_slot_name(int slot)              { (void)slot; return ""; }
void net_lobby_set_mode_byte(unsigned char v)        { (void)v; }
void net_deco_set_name(char *entry, const char *name){ (void)entry; (void)name; }

/* Offline: every player's physics runs locally. */
int net_should_run_physics(int playerIdx)            { (void)playerIdx; return 1; }

void NetInterpApply(void)                            { }

/* ---- DirectPlay-era session API (net/network.c) ---- */

void InitNetworkGame(void)                           { }
int  IsDirectPlayAvailable(void)                     { return 0; }
void EnumNetworkSessions(int flag)                   { (void)flag; }
int  OpenNetworkSession(int sessionDesc)             { (void)sessionDesc; return 0; }
void CloseDirectPlaySession(void)                    { }
void StartNetworkThread(void)                        { }
void SendNetworkHostData(void)                       { }
void SendNetworkClientData(void)                     { }
void UpdateNetworkHost(void)                         { }
void UpdateNetworkClient(void)                       { }
void UpdateNetworkSync(const void *data, int len)    { (void)data; (void)len; }
void ApplyNetworkPlayerState(void)                   { }
void NetLevelSyncBarrier(void)                       { }
int  NetRaceEndPending(void)                         { return 0; }
int  NetRaceResultFinal(void)                        { return 0; }

/* ---- matchmaker and UPnP ---- */

int  MatchmakerInit(void)                            { return -1; }
int  MatchmakerLoadToken(void)                       { return 0; }
int  MatchmakerHasToken(void)                        { return 0; }
int  MatchmakerRequestCode(void)                     { return -1; }
int  MatchmakerPollToken(void)                       { return -1; }
int  MatchmakerRefreshToken(void)                    { return -1; }
int  MatchmakerGenerateQR(uint8_t *qrBuf, int *qrSize)
{
    (void)qrBuf;
    if (qrSize) *qrSize = 0;
    return -1;
}
int  MatchmakerListSessions(MatchmakerSessionList *out)
{
    if (out) memset(out, 0, sizeof(*out));
    return -1;
}
int  MatchmakerCreateSession(const char *username, int port)
{
    (void)username; (void)port;
    return -1;
}
int  MatchmakerKeepAlive(int player_count, const char *status)
{
    (void)player_count; (void)status;
    return -1;
}
void MatchmakerClearSession(void)                    { }
const char *MatchmakerGetCode(void)                  { return ""; }
const char *MatchmakerGetToken(void)                 { return ""; }
const char *MatchmakerGetUsername(void)              { return "Nintendo DS"; }
int64_t     MatchmakerGetSessionId(void)             { return 0; }
void MatchmakerSetFallbackUsername(const char *name) { (void)name; }
int  UpnpOpenPort(int port)                          { (void)port; return -1; }
void UpnpClosePort(int port)                         { (void)port; }
