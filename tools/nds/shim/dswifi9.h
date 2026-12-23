/* host_check shim of the DSWiFi names net_nds.c uses (signatures from the BlocksDS documentation) */
#ifndef SHIM_DSWIFI9_H
#define SHIM_DSWIFI9_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#define INIT_ONLY (0 << 0)
#define WIFI_LOCAL_ONLY (1 << 2)
#define WIFI_DS_MODE_ONLY (0 << 3)
typedef enum { WIFI_MPTYPE_INVALID = -1, WIFI_MPTYPE_CMD = 0, WIFI_MPTYPE_REPLY = 1, WIFI_MPTYPE_DATA = 2 } Wifi_MPPacketType;
enum { ASSOCSTATUS_DISCONNECTED, ASSOCSTATUS_SEARCHING, ASSOCSTATUS_AUTHENTICATING, ASSOCSTATUS_ASSOCIATING, ASSOCSTATUS_ACQUIRINGDHCP,
       ASSOCSTATUS_ASSOCIATED, ASSOCSTATUS_CANNOTCONNECT };
typedef struct { uint8_t allows_connections; uint32_t game_id; uint16_t name[10]; uint8_t name_len, players_current, players_max; } Wifi_NintendoVendorInfo;
typedef struct { uint8_t bssid[6]; uint8_t channel; uint16_t flags; int16_t rssi; Wifi_NintendoVendorInfo nintendo; char ssid[33]; } Wifi_AccessPoint;
typedef void (*WifiFromClientPacketHandler)(Wifi_MPPacketType, int, int, int);
typedef void (*WifiFromHostPacketHandler)(Wifi_MPPacketType, int, int);
bool Wifi_InitDefault(unsigned int flags);
int Wifi_MultiplayerHostMode(int max_clients, size_t host_packet_size, size_t client_packet_size);
int Wifi_MultiplayerClientMode(size_t client_packet_size);
bool Wifi_LibraryModeReady(void);
void Wifi_SetChannel(int channel);
void Wifi_MultiplayerAllowNewClients(bool allow);
int Wifi_BeaconStart(const char *ssid, uint32_t game_id);
void Wifi_MultiplayerFromClientSetPacketHandler(WifiFromClientPacketHandler func);
void Wifi_MultiplayerFromHostSetPacketHandler(WifiFromHostPacketHandler func);
int Wifi_MultiplayerHostCmdTxFrame(const void *data_src, size_t data_size);
int Wifi_MultiplayerClientReplyTxFrame(const void *data_src, size_t data_size);
int Wifi_MultiplayerGetNumClients(void);
void Wifi_RxRawReadPacket(uint32_t address, uint32_t size, void *dst);
void Wifi_ScanMode(void);
int Wifi_GetNumAP(void);
int Wifi_GetAPData(int apnum, Wifi_AccessPoint *apdata);
int Wifi_ConnectOpenAP(Wifi_AccessPoint *apdata);
int Wifi_AssocStatus(void);
void Wifi_IdleMode(void);
bool Wifi_Deinit(void);
#endif
