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

#include <stdint.h>
#include <string.h>

#include "sonicr_functions.h"
#include "sonicr_globals.h"
#include "player_struct.h"
#include "net/net_delta.c" /* the original game's own player encoder (keyframes: every packet carries the whole pose) */

int g_ndsRemoteSlot = -1; /* the AI slot the other console's player drives (-1: none); read by net_should_run_physics (twin/null_net.c) */

#if defined(__BLOCKSDS__) && !defined(NDS_NO_NET)
#include <dswifi9.h>
#include <nds.h>
#include <stdio.h>

#ifndef iprintf
#define iprintf printf
#endif

extern uint32_t ndsTicks(void);

#define NET_GAME_ID 0x52434E53u /* "SNCR" */
#define NET_POSE_TAG 0x45534F50u /* "POSE" */
#define NET_REMOTE_SLOT 4        /* the last of the five racers */
typedef struct {
    uint32_t tag, seq;
    uint8_t body[NET_DELTA_KEYFRAME_BODY + 1]; /* net_delta keyframe: player index, then the 44 fields */
    uint8_t pad[3];
} PosePkt;
#define NET_HOST_BYTES   ((int)sizeof(PosePkt))
#define NET_CLIENT_BYTES ((int)sizeof(PosePkt))

typedef struct {
    uint32_t magic, seq, a, b;
} NetPkt;

static volatile uint32_t s_rxCmd, s_rxReply, s_lastSeq, s_lastReplySeq, s_gaps;
static volatile int s_clientsSeen;
static volatile int s_link;    /* 0 none, 1 host, 2 client: the session the game carries on with */
static volatile int s_racing;  /* the race tick has been running: the pose is what goes in the replies */
static PosePkt s_poseBuf[2];   /* the last packet from the other console; s_poseSeq & 1 is the finished one */
static volatile uint32_t s_poseSeq, s_poseGot;
static volatile uint32_t s_rxPoses;
/* the race setup's barrier: each console says which racer it chose (a = charId + 1) and whether it is in the setup (b) */
#define NET_READY_MAGIC 0x59444152u
static volatile uint32_t s_remChar, s_remSetup, s_remReadyCount;
static uint32_t s_localChar, s_inSetup, s_setupStart, s_lastTickFrame, s_frames;
static void sendReady(void);


static void takePose(int base, int len)
{
    if (len < (int)sizeof(PosePkt)) return;
    PosePkt *d = &s_poseBuf[(s_poseSeq + 1) & 1];
    Wifi_RxRawReadPacket((uint32_t)base, sizeof(PosePkt), d);
    if (d->tag != NET_POSE_TAG) return;
    s_poseSeq++;
    s_rxPoses++;
}

/* host: a reply from the client (handlers run on DSWiFi's own thread: counters and the pose buffer only) */
static void fromClient(Wifi_MPPacketType type, int aid, int base, int len)
{
    (void)aid;
    if (type != WIFI_MPTYPE_REPLY) return;
    uint32_t tag = 0;
    if (len >= (int)sizeof(PosePkt)) {
        Wifi_RxRawReadPacket((uint32_t)base, 4, &tag);
        if (tag == NET_POSE_TAG) { takePose(base, len); return; }
    }
    NetPkt p;
    if (len < (int)sizeof p) return;
    Wifi_RxRawReadPacket((uint32_t)base, sizeof p, &p);
    if (p.magic == NET_READY_MAGIC) { s_remChar = p.a, s_remSetup = p.b; s_remReadyCount++; return; }
    if (p.magic != 0x52504C59u) return;
    s_rxReply++;
    s_lastReplySeq = p.a; /* the host's own sequence number, echoed */
}

/* client: a command from the host; in the test the reply for it goes out with the next one, in the race the pose does */
static void fromHost(Wifi_MPPacketType type, int base, int len)
{
    NetPkt p, r;
    if (type != WIFI_MPTYPE_CMD) return;
    uint32_t tag = 0;
    if (len >= (int)sizeof(PosePkt)) {
        Wifi_RxRawReadPacket((uint32_t)base, 4, &tag);
        if (tag == NET_POSE_TAG) { takePose(base, len); s_rxCmd++; return; }
    }
    if (len < (int)sizeof p) return;
    Wifi_RxRawReadPacket((uint32_t)base, sizeof p, &p);
    if (p.magic == NET_READY_MAGIC) {
        s_remChar = p.a, s_remSetup = p.b; s_remReadyCount++;
        if (!s_racing) sendReady();
        return;
    }
    if (p.magic != 0x434D4421u) return;
    if (s_lastSeq && p.seq != s_lastSeq + 1) s_gaps += p.seq - s_lastSeq - 1;
    s_lastSeq = p.seq;
    s_rxCmd++;
    if (s_racing) return; /* the race tick prepares the pose reply */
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
    iprintf("\nSTART: play with the link\nB: leave\n");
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
        const uint32_t kd = keysDown();
        if (kd & KEY_B) break;
        if ((kd & KEY_START) && Wifi_MultiplayerGetNumClients() > 0) { s_link = 1; return; } /* to the game, the link stays up */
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
        const uint32_t kd = keysDown();
        if (kd & KEY_B) break;
        if (kd & KEY_START) { s_link = 2; return; }
        if (++frame % 15 == 0) report("client", frame, 0);
    }
    Wifi_IdleMode();
}

/* ---- the race: the other console's player on an AI slot ---- */
static NetDeltaSendState s_sendState;
static NetDeltaRecvState s_recvState;
static uint32_t s_sendSeq, s_appliedSeq;

static int peerAlive(void)
{
    if (s_link == 1) return Wifi_MultiplayerGetNumClients() > 0;
    return Wifi_AssocStatus() == ASSOCSTATUS_ASSOCIATED;
}

static void sendPose(void)
{
    PosePkt pk;
    memset(&pk, 0, sizeof pk);
    pk.tag = NET_POSE_TAG, pk.seq = ++s_sendSeq;
    net_delta_encode(&s_sendState, &g_playerBase[0], 0, 1, pk.body, (int)sizeof pk.body);
    if (s_link == 1) Wifi_MultiplayerHostCmdTxFrame(&pk, sizeof pk);
    else Wifi_MultiplayerClientReplyTxFrame(&pk, sizeof pk);
}


static void sendReady(void)
{
    NetPkt p = {NET_READY_MAGIC, ++s_sendSeq, s_localChar, s_inSetup};
    if (s_link == 1) {
        if (Wifi_MultiplayerGetNumClients() > 0) Wifi_MultiplayerHostCmdTxFrame(&p, sizeof p);
    } else {
        Wifi_MultiplayerClientReplyTxFrame(&p, sizeof p);
    }
}

/* Race setup (race_setup.c, before the racers are made): both consoles wait for each other here, so the race starts together,
 * and the other player's racer is the one he chose. Gives up after ten seconds (the race then goes on without a partner). */
void ndsNetSetupChars(void)
{
    if (!s_link || g_numPlayers != 5 || g_raceType != RACE_GP || !peerAlive()) return;
    s_localChar = (uint32_t)(g_playerBase[0].charId + 1), s_inSetup = 1, s_setupStart = s_frames;
    s_racing = 0;
    const uint32_t seen = s_remReadyCount;
    s_remSetup = 0;
    uint32_t got = 0, extra = 0;
    for (uint32_t waited = 0; waited < 600 && extra < 12; waited++) {
        swiWaitForVBlank();
        s_frames++;
        sendReady();
        if (!got && s_remReadyCount != seen && s_remSetup) got = 1;
        if (got) extra++; /* a few more of ours, so the other side sees it too */
        if (!peerAlive()) return;
    }
    if (got && s_remChar >= 1 && s_remChar <= 10) g_playerBase[NET_REMOTE_SLOT].charId = (short)(s_remChar - 1);
}

/* every tick of a Grand Prix race, before the racers move (main.c) */
void ndsNetRaceTick(void)
{
    if (!s_link || g_numPlayers != 5 || g_raceType != RACE_GP || !peerAlive()) {
        if (g_ndsRemoteSlot >= 0) net_delta_reset_recv(&s_recvState), s_appliedSeq = s_poseSeq;
        g_ndsRemoteSlot = -1, s_racing = 0;
        return;
    }
    if (g_ndsRemoteSlot < 0) net_delta_reset_send(&s_sendState), net_delta_reset_recv(&s_recvState);
    g_ndsRemoteSlot = NET_REMOTE_SLOT;
    s_racing = 1;
    s_lastTickFrame = s_frames;
    sendPose();
    const uint32_t seq = s_poseSeq;
    if (seq != s_appliedSeq) {
        PosePkt pk = s_poseBuf[seq & 1];
        Player *p = &g_playerBase[NET_REMOTE_SLOT];
        p->prevPosX = p->posX, p->prevPosY = p->posY, p->prevPosZ = p->posZ;
        if (net_delta_decode(&s_recvState, pk.body, (int)sizeof pk.body, 1, p)) s_appliedSeq = seq;
    }
}

/* every frame: outside a race the link only has to be kept alive (and say whether this console is in a race setup) */
void ndsNetFrame(void)
{
    s_frames++;
    if (!s_link) return;
    if (s_frames - s_lastTickFrame < 4) return; /* the race tick is running */
    s_racing = 0;
    if (s_inSetup && ((s_lastTickFrame > s_setupStart && s_frames - s_lastTickFrame > 180) || s_frames - s_setupStart > 1500)) s_inSetup = 0;
    if (s_link == 1) sendReady();
}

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
        if (s_link) { iprintf("\x1b[2J\x1b[1;1H"); return; }
        Wifi_Deinit();
        s_rxCmd = s_rxReply = s_lastSeq = s_lastReplySeq = s_gaps = 0;
    }
}
#else
void ndsNetLinkTest(void) {}
void ndsNetSetupChars(void) {}
void ndsNetRaceTick(void) {}
void ndsNetFrame(void) {}
#endif
