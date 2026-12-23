/*
 * Host twin (P06): the network (src/net) is not in the twin or the console. Never active: each function returns
 * what the network files return with no session open, as in the oracle, which never opens one.
 */
#include <stdint.h>
#include <stddef.h>

#include "net/matchmaker.h"

void MatchmakerClearSession(void) {}
int MatchmakerCreateSession(const char *username, int port) { (void)username; (void)port; return 0; }
int MatchmakerGenerateQR(uint8_t *qrBuf, int *qrSize) { (void)qrBuf; (void)qrSize; return 0; }
const char *MatchmakerGetCode(void) { return ""; }
int64_t MatchmakerGetSessionId(void) { return 0; }
const char *MatchmakerGetToken(void) { return ""; }
const char *MatchmakerGetUsername(void) { return ""; }
int MatchmakerHasToken(void) { return 0; }
int MatchmakerInit(void) { return 0; }
int MatchmakerKeepAlive(int n, const char *status) { (void)n; (void)status; return 0; }
int MatchmakerListSessions(MatchmakerSessionList *out) { (void)out; return 0; }
int MatchmakerLoadToken(void) { return 0; }
int MatchmakerPollToken(void) { return 0; }
int MatchmakerRefreshToken(void) { return 0; }
int MatchmakerRequestCode(void) { return 0; }
void MatchmakerSetFallbackUsername(const char *name) { (void)name; }
void UpnpClosePort(int port) { (void)port; }
int UpnpOpenPort(int port) { (void)port; return 0; }
void NetInterpApply(void) {}
int net_client_connect(const char *ip, int port) { (void)ip; (void)port; return 0; }
int net_discover_check(char *ip, int len) { (void)ip; (void)len; return 0; }
int net_discover_send(int port) { (void)port; return 0; }
int net_host_start(int port) { (void)port; return 0; }
int net_is_active(void) { return 0; }
int net_is_host(void) { return 0; }
int net_local_slot(void) { return 0; }
int net_send_to_host(const void *data, int len) { (void)data; (void)len; return 0; }
int net_transport_init(void) { return 0; }
void ApplyNetworkPlayerState(void) {}
void CloseDirectPlaySession(void) {}
void EnumNetworkSessions(int flag) { (void)flag; }
void InitNetworkGame(void) {}
int IsDirectPlayAvailable(void) { return 0; }
void NetLevelSyncBarrier(void) {}
int NetRaceEndPending(void) { return 0; }
int NetRaceResultFinal(void) { return 0; }
int OpenNetworkSession(int desc) { (void)desc; return 0; }
void SendNetworkClientData(void) {}
void SendNetworkHostData(void) {}
void StartNetworkThread(void) {}
void UpdateNetworkClient(void) {}
void UpdateNetworkHost(void) {}
void UpdateNetworkSync(const void *data, int len) { (void)data; (void)len; }
void net_deco_set_name(char *entry, const char *name) { (void)entry; (void)name; }
const char *net_get_slot_name(int slot) { (void)slot; return ""; }
const char *net_get_slot_platform(int slot) { (void)slot; return ""; }
uint8_t net_get_slot_region(int slot) { (void)slot; return 0; }
void net_lobby_set_mode_byte(unsigned char v) { (void)v; }
void net_set_slot_name(int slot, const char *name) { (void)slot; (void)name; }
void net_set_slot_platform(int slot, const char *platform, uint8_t region) { (void)slot; (void)platform; (void)region; }
#ifdef SONICR_NDS
extern int g_ndsRemoteSlot; /* net_nds.c: the AI slot the other DS's player drives */
int net_should_run_physics(int playerIdx) { return playerIdx != g_ndsRemoteSlot; }
#else
int net_should_run_physics(int playerIdx) { (void)playerIdx; return 1; }
#endif

