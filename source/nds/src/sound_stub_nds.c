/**
 * sound_stub_nds.c — silent audio layer for the Nintendo DS port (phase N0).
 *
 * Provides the sound symbols the shared game references and the DS build
 * replaces (sound/sfx_sdl.c, music_sdl.c, music_rwops.c, adp.c, adx.c). The
 * game runs silent. Phase N2 replaces this with a libnds/maxmod driver.
 *
 * The CD-audio entry points keep the Dreamcast layer's contract
 * (source/dc/src/music_dc.c): OpenCDDevice reports success and sets
 * g_mciDeviceId, GetLogicalCDTrack returns 0 when nothing plays.
 */

extern int g_mciDeviceId;   /* sonicr_globals.h */

/* ---- sound effects ---- */

void InitDirectSound(void)                              { }
void CloseDirectSound(void)                             { }
void LoadSoundEffect(const char *filename, int slot)    { (void)filename; (void)slot; }
void PlaySoundEffect(int soundCmd, int distance, int freqParam)
{
    (void)soundCmd; (void)distance; (void)freqParam;
}
void SFX_SetVolume(int slot, int dsVolume)              { (void)slot; (void)dsVolume; }
void SFX_Stop(int slot)                                 { (void)slot; }

/* ---- music / CD audio ---- */

int  OpenCDDevice(void)                                 { g_mciDeviceId = 1; return 1; }
void CloseCDDevice(void)                                { }
void StopCD(void)                                       { }
int  GetLogicalCDTrack(void)                            { return 0; }
void UpdateCDPlayback(int trackNum)                     { (void)trackNum; }
void Music_SetVolume(int level)                         { (void)level; }
void Music_SetDucked(int ducked)                        { (void)ducked; }
