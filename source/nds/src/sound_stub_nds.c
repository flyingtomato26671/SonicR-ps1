/**
 * sound_stub_nds.c — silent audio for the Nintendo DS (phase N0b); the driver is phase N4 (libnds/maxmod).
 *
 * The shared sound logic (the sound directory) runs on the oracle's silent mixer (oracle/sdl_fake.c) as on the host twin. What
 * the PlayStation console supplies below it is the SPU / CD-audio layer (source/ps1/audio/sr_sound.h) and the CD
 * pause calls; all empty here.
 */

#include "sonicr_functions.h"

/* ---- CD audio ---- */
void PauseCD(void) {}
void ResumeCD(void) {}
int RunningFromSlowMedia(void) { return 0; }
void sr_cdaHalt(void) {}
void sr_cdaPlay(int track, int loop) { (void)track; (void)loop; }
void sr_cdaVolume(int volume) { (void)volume; }

/* ---- sound effects (the console's SPU voices) ---- */
void sr_sndInit(void) {}
void sr_sndHalt(int slot) { (void)slot; }
void sr_sndPlay(int slot, int loops) { (void)slot; (void)loops; }
void sr_sndPan(int slot, int left, int right) { (void)slot; (void)left; (void)right; }
void sr_sndVolume(int slot, int volume) { (void)slot; (void)volume; }
void sr_sndVoice(int slot, int freqHz, int gain256, int loop) { (void)slot; (void)freqHz; (void)gain256; (void)loop; }
void sr_sndVoiceFreq(int slot, int freqHz) { (void)slot; (void)freqHz; }
void sr_sndVoiceGain(int slot, int gain256) { (void)slot; (void)gain256; }
void sr_sndClipLoad(int clip) { (void)clip; }
void sr_sndClipPlay(void) {}
void sr_sndClipStop(void) {}
long sr_sndWavLen(const char *path) { (void)path; return 0; }

/* ---- memory card (the console's save layer, source/ps1/save/) ---- */
int sr_cardCloseOK(void) { return 1; }
void sr_cardDropCaches(void) {}
