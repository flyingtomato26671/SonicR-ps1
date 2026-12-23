/**
 * net_nds.c — two-player link over the DS's local Wi-Fi (DSWiFi multiplayer mode, no access point).
 *
 * Stage 0 (this file): a link test, started at power-on with L + R + X held, on the bottom screen's text console. One DS
 * hosts (A), the other joins (Y); the host sends a command packet every frame, the client's reply rides on the next one.
 * It shows what the game needs to know before it goes lock-step on it: the radio works on these consoles, the packet
 * rate, the round trip in frames and the packets lost. B leaves.
 *
 * The plan (user, 2026-12-23: simplified, host + client, race only): lock-step. Both consoles run the whole game with two
 * humans (the logic is deterministic: the twin suite relies on it); each sends its pad for tick T + D and plays tick T
 * from what both had sent. Every packet repeats the last few inputs, so one lost packet costs nothing.
 *
 * Needs the ARM7 core with DSWiFi (Makefile.blocksds picks arm7_dswifi_maxmod.elf when the SDK has it). DSWiFi's
 * multiplayer mode runs the radio in DS compatibility mode, so a DSi must run the game in DS mode.
 */

#ifdef __BLOCKSDS__
#include <dswifi9.h>
#include <nds.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifndef iprintf
#define iprintf printf
#endif

#define NET_GAME_ID 0x52434E53u /* "SNCR" */
#define NET_HOST_BYTES 16
#define NET_CLIENT_BYTES 16

typedef struct {
    uint32_t magic, seq, a, b;
} NetPkt;

static volatile uint32_t s_rxCmd, s_rxReply, s_lastSeq, s_lastReplySeq, s_gaps;
static volatile int s_clientsSeen;

/* host: a reply from the client (handlers run on DSWiFi's own thread: counters only) */
static void fromClient(Wifi_MPPacketType type, int aid, int base, int len)
{
    (void)aid;
    NetPkt p;
    if (type != WIFI_MPTYPE_REPLY || len < (int)sizeof p) return;
    Wifi_RxRawReadPacket((uint32_t)base, sizeof p, &p);
    if (p.magic != 0x52504C59u) return;
    s_rxReply++;
    s_lastReplySeq = p.a; /* the host's own sequence number, echoed */
}

/* client: a command from the host; the reply for it goes out with the next one */
static void fromHost(Wifi_MPPacketType type, int base, int len)
{
    NetPkt p, r;
    if (type != WIFI_MPTYPE_CMD || len < (int)sizeof p) return;
    Wifi_RxRawReadPacket((uint32_t)base, sizeof p, &p);
    if (p.magic != 0x434D4421u) return;
    if (s_lastSeq && p.seq != s_lastSeq + 1) s_gaps += p.seq - s_lastSeq - 1;
    s_lastSeq = p.seq;
    s_rxCmd++;
    r.magic = 0x52504C59u, r.seq = s_rxCmd, r.a = p.seq, r.b = 0;
    Wifi_MultiplayerClientReplyTxFrame(&r, sizeof r);
}

static void waitReady(void)
{
    while (!Wifi_LibraryModeReady()) swiWaitForVBlank();
}

static void report(const char *role, uint32_t frame, uint32_t sent)
{
    iprintf("\x1b[2J\x1b[1;1H");
    iprintf("Sonic R link test (%s)\n\n", role);
    iprintf("frames %lu\n", (unsigned long)frame);
    if (role[0] == 'h') {
        iprintf("clients %d\ncmd sent %lu\nreplies %lu\nlast echoed %lu\nbehind %ld\n", Wifi_MultiplayerGetNumClients(),
                (unsigned long)sent, (unsigned long)s_rxReply, (unsigned long)s_lastReplySeq, (long)(sent - s_lastReplySeq));
    } else {
        iprintf("cmd received %lu\ngaps (lost) %lu\nlast seq %lu\n", (unsigned long)s_rxCmd, (unsigned long)s_gaps, (unsigned long)s_lastSeq);
    }
    iprintf("\nB: leave\n");
}

static void hostLoop(void)
{
    iprintf("hosting...\n");
    Wifi_InitDefault(INIT_ONLY | WIFI_LOCAL_ONLY | WIFI_DS_MODE_ONLY);
    Wifi_MultiplayerFromClientSetPacketHandler(fromClient);
    Wifi_MultiplayerHostMode(1, NET_HOST_BYTES, NET_CLIENT_BYTES);
    waitReady();
    static const int ch[3] = {1, 6, 11};
    Wifi_SetChannel(ch[(unsigned)ndsTicks() % 3]);
    Wifi_MultiplayerAllowNewClients(true);
    Wifi_BeaconStart("SONICR", NET_GAME_ID);
    uint32_t seq = 0, frame = 0;
    for (;;) {
        swiWaitForVBlank();
        scanKeys();
        if (keysDown() & KEY_B) break;
        frame++;
        if (Wifi_MultiplayerGetNumClients() > 0) {
            NetPkt p = {0x434D4421u, ++seq, 0, 0};
            Wifi_MultiplayerHostCmdTxFrame(&p, sizeof p);
        }
        if (frame % 15 == 0) report("host", frame, seq);
    }
    Wifi_IdleMode();
}

static void clientLoop(void)
{
    iprintf("searching...\n");
    Wifi_InitDefault(INIT_ONLY | WIFI_LOCAL_ONLY | WIFI_DS_MODE_ONLY);
    Wifi_MultiplayerFromHostSetPacketHandler(fromHost);
    Wifi_MultiplayerClientMode(NET_CLIENT_BYTES);
    waitReady();
    Wifi_ScanMode();
    Wifi_AccessPoint ap;
    int found = 0;
    uint32_t frame = 0;
    while (!found) {
        swiWaitForVBlank();
        scanKeys();
        if (keysDown() & KEY_B) { Wifi_IdleMode(); return; }
        const int n = Wifi_GetNumAP();
        for (int i = 0; i < n && !found; i++)
            if (Wifi_GetAPData(i, &ap) == 0 && ap.nintendo.game_id == NET_GAME_ID && ap.nintendo.allows_connections) found = 1;
        if (++frame % 30 == 0) iprintf("scanning, %d APs\n", n);
    }
    iprintf("found, connecting\n");
    Wifi_ConnectOpenAP(&ap);
    for (;;) {
        swiWaitForVBlank();
        const int st = Wifi_AssocStatus();
        if (st == ASSOCSTATUS_ASSOCIATED) break;
        if (st == ASSOCSTATUS_CANNOTCONNECT) { iprintf("cannot connect\n"); Wifi_IdleMode(); return; }
    }
    {   /* a first reply, so the host's first command already finds one */
        NetPkt r = {0x52504C59u, 0, 0, 0};
        Wifi_MultiplayerClientReplyTxFrame(&r, sizeof r);
    }
    frame = 0;
    for (;;) {
        swiWaitForVBlank();
        scanKeys();
        if (keysDown() & KEY_B) break;
        if (++frame % 15 == 0) report("client", frame, 0);
    }
    Wifi_IdleMode();
}

extern uint32_t ndsTicks(void);

void ndsNetLinkTest(void)
{
    for (;;) {
        iprintf("\x1b[2J\x1b[1;1H");
        iprintf("Sonic R link test\n\nA: host\nY: join\nB: back to the game\n");
        for (;;) {
            swiWaitForVBlank();
            scanKeys();
            const uint32_t d = keysDown();
            if (d & KEY_A) { hostLoop(); break; }
            if (d & KEY_Y) { clientLoop(); break; }
            if (d & KEY_B) { iprintf("\x1b[2J\x1b[1;1H"); return; }
        }
        Wifi_Deinit();
        s_rxCmd = s_rxReply = s_lastSeq = s_lastReplySeq = s_gaps = 0;
    }
}
#else
void ndsNetLinkTest(void) {}
#endif
