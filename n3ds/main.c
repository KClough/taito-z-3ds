/* Taito Z games on the New 3DS: both 68000s (recompiled), the Z80 and the picture on the main core, the YM2610's
 * samples on core 2. BSD-3-Clause, see LICENSE. Built once per game (TZ_GAME); the game's MAME set goes in
 * sdmc:/3ds/taitoz/ (chasehq.zip, nightstr.zip, sci.zip).
 * Test runs: <game>-test.txt there: "frames <n>", "shot <n>", "pace" (real time, else flat out), "play" (coin, start,
 * gas and steering by script), "skip <n>" (draw nothing before), "stereo <percent>" (the slider), "flip <n>" (2D and
 * 3D in turn). Log: <game>-log.txt. */
#include "tz.h"
#include "input.h"
#include "video_3ds.h"
#include <3ds.h>
#include <stdarg.h>
#include <citro3d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

u32 __stacksize__ = 1 << 20;
#define DIR "sdmc:/3ds/taitoz/"
#define RATE 32000
#define SCREEN_HZ (268111856.0 / 4481136.0)      /* 59.83 */
extern u64 tz_recomp_interp_count[2];
static const char *gname;

/* The log never touches the SD card from the game's threads: lines go to a RAM buffer, a writer thread at the
   lowest priority appends it about once a second (card stalls land there only), the rest at quit. The file is not
   made big up front: on a large card finding new space takes seconds. */
static FILE *lg;
#define LOGBUF (64 * 1024)
static char logbuf[2][LOGBUF]; static int lognow, logn; static LightLock loglock; static Thread logth; static volatile bool logquit;
static void log_put(const char *b)
{
    if (!lg) return;
    int n = strlen(b);
    LightLock_Lock(&loglock);
    if (logn + n <= LOGBUF) { memcpy(logbuf[lognow] + logn, b, n); logn += n; }     /* (full: the line is lost, never a wait) */
    LightLock_Unlock(&loglock);
}
static void log_swap_write(void)
{
    LightLock_Lock(&loglock); int k = lognow, n = logn; lognow ^= 1; logn = 0; LightLock_Unlock(&loglock);
    if (n) { fwrite(logbuf[k], 1, n, lg); fflush(lg); }
}
static void log_writer(void *arg) { (void)arg; for (int t = 0; !logquit; t++) { svcSleepThread(100000000LL); if (t % 10 == 9) log_swap_write(); } }
static void log_start(const char *path)
{
    lg = fopen(path, "w"); if (!lg) return;
    LightLock_Init(&loglock);
    logth = threadCreate(log_writer, NULL, 16 * 1024, 0x3f, 2, false);
    if (!logth) logth = threadCreate(log_writer, NULL, 16 * 1024, 0x3f, 0, false);      /* (old 3DS) */
}
static void log_end(void)
{
    if (!lg) return;
    logquit = true;
    if (logth && R_FAILED(threadJoin(logth, 500000000LL))) { lg = NULL; return; }     /* (stuck in a card write: leave the file) */
    if (logth) threadFree(logth);
    log_swap_write(); fclose(lg); lg = NULL;
}
static void say(const char *f, ...) { va_list a; va_start(a, f); char b[400]; vsnprintf(b, sizeof b, f, a); va_end(a); log_put(b); }
static double ms(u64 t) { return (double)t / CPU_TICKS_PER_MSEC; }

/* ---------------- sound: the frame's YM2610 writes made into samples on core 2, a frame behind ---------------- */
#define NBUF 10
#define BUFLEN 1024
#define AHEAD 3
static LightSemaphore go, done; static Thread th; static volatile bool stop; static bool dsp, busy;
static ndspWaveBuf wb[NBUF]; static s16 *wdata; static int wat; static volatile u64 snd_ticks; static volatile int gaps, peak;
static void push(bool silent)
{
    ndspWaveBuf *w = &wb[wat]; s16 *o = wdata + wat * BUFLEN * 2;
    if (w->status == NDSP_WBUF_QUEUED || w->status == NDSP_WBUF_PLAYING) return;
    int n = silent ? 0 : tz_sound_pull(o, BUFLEN); if (silent) memset(o, 0, (n = 534) * 4);
    if (!n) return;
    for (int i = 0; i < n * 2; i += 16) if (abs(o[i]) > peak) peak = abs(o[i]);
    memset(w, 0, sizeof *w); w->data_vaddr = o; w->nsamples = n; DSP_FlushDataCache(o, n * 4); ndspChnWaveBufAdd(0, w); wat = (wat + 1) % NBUF;
}
static void sound_frame(void)
{
    tz_mix_frame();
    if (!dsp) { static s16 sink[BUFLEN * 2]; while (tz_sound_pull(sink, BUFLEN) > 0) ; return; }
    int q = 0; for (int i = 0; i < NBUF; i++) q += wb[i].status == NDSP_WBUF_QUEUED || wb[i].status == NDSP_WBUF_PLAYING;
    if (!q) { gaps++; for (int i = 0; i < AHEAD; i++) push(true); }
    if (q < NBUF - 2) push(false);
    float r = (q - AHEAD) * 0.004f; if (r > 0.012f) r = 0.012f; if (r < -0.012f) r = -0.012f;
    ndspChnSetRate(0, RATE * (1 + r));
}
static void worker(void *p) { (void)p; for (;;) { LightSemaphore_Acquire(&go, 1); if (stop) return; u64 t = svcGetSystemTick(); sound_frame(); snd_ticks += svcGetSystemTick() - t; LightSemaphore_Release(&done, 1); } }
static void snd_start(void) { busy = true; LightSemaphore_Release(&go, 1); }
static void snd_wait(void) { if (busy) LightSemaphore_Acquire(&done, 1); busy = false; }
static void snd_open(void)
{
    if (R_SUCCEEDED(ndspInit())) {
        dsp = true; wdata = linearAlloc(NBUF * BUFLEN * 4);
        ndspSetOutputMode(NDSP_OUTPUT_STEREO); ndspChnReset(0); ndspChnSetInterp(0, NDSP_INTERP_LINEAR); ndspChnSetRate(0, RATE); ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
    } else say("no sound: dspfirm.cdc is missing\n");
    LightSemaphore_Init(&go, 0, 4); LightSemaphore_Init(&done, 0, 4);
    th = threadCreate(worker, NULL, 128 * 1024, 0x28, 2, false);
    if (!th) say("no thread on core 2: is this a New 3DS?\n");
}

/* ---------------- the picture: made as vblank starts; the mixer must be done with its frame before the next ends ---------------- */
static u64 pic_ticks;
static void line_cb(tz_machine *m, int line)
{
    if (line != -1) return;
    snd_wait();
    u64 t = svcGetSystemTick(); tzv_vblank(m); pic_ticks += svcGetSystemTick() - t;
}

/* ---------------- tests ---------------- */
extern u64 (*tz_prof_clock)(void); extern u64 tz_prof[4], tzv_part[6];
static u64 tick(void) { return svcGetSystemTick(); }
static struct { bool on, pace, play, prof; int frames, skip, nshots, shots[64], stereo, flip; } test;
static void load_test(void)
{
    char p[64]; snprintf(p, sizeof p, DIR "%s-test.txt", gname);
    FILE *f = fopen(p, "r"); if (!f) return; test.on = true; char w[32]; int n;
    while (fscanf(f, "%31s", w) == 1) {
        if (!strcmp(w, "pace")) test.pace = true; else if (!strcmp(w, "play")) test.play = true; else if (!strcmp(w, "prof")) test.prof = true;
        else if (fscanf(f, "%d", &n) == 1) { if (!strcmp(w, "frames")) test.frames = n; else if (!strcmp(w, "skip")) test.skip = n; else if (!strcmp(w, "flip")) test.flip = n; else if (!strcmp(w, "stereo")) test.stereo = n; else if (!strcmp(w, "shot") && test.nshots < 64) test.shots[test.nshots++] = n; }
    }
    fclose(f);
}
static void shot(int n)
{
    for (int i = 0; i < 3; i++) gspWaitForVBlank();
    for (int e = 0; e < (tzv.view ? 2 : 1); e++) {         /* the right eye's: <game>-shot<n>r.ppm */
        const u8 *fb = gfxGetFramebuffer(GFX_TOP, e ? GFX_RIGHT : GFX_LEFT, NULL, NULL); GSPGPU_InvalidateDataCache(fb, 240 * 400 * 3);
        char b[64]; snprintf(b, sizeof b, DIR "%s-shot%d%s.ppm", gname, n, e ? "r" : ""); FILE *f = fopen(b, "wb"); if (!f) return;
        u8 *o = malloc(400 * 240 * 3);
        for (int y = 0; y < 240; y++) for (int x = 0; x < 400; x++) { const u8 *p = fb + (x * 240 + 239 - y) * 3; u8 *q = o + (y * 400 + x) * 3; q[0] = p[2]; q[1] = p[1]; q[2] = p[0]; }
        fprintf(f, "P6\n400 240\n255\n"); fwrite(o, 1, 400 * 240 * 3, f); fclose(f); free(o);
    }
}
static u32 hash(tz_machine *m) { u32 h = 2166136261u; const u32 *p = (const u32 *)m->ram_a; for (int i = 0; i < 0x4000; i++) h = (h ^ p[i]) * 16777619u; p = (const u32 *)m->ram_b; for (int i = 0; i < 0x1000; i++) h = (h ^ p[i]) * 16777619u; return h; }
static unsigned rng = 1234;
static unsigned rnd(void) { rng = rng * 1103515245 + 12345; return (rng >> 16) & 0x7fff; }
static void script(tz_controls *c, int f)          /* the same inputs as the Mac host's --play */
{
    memset(c, 0, sizeof *c);
    int t = f % 3600;
    c->coin = t >= 600 && t < 606;
    c->start = t >= 700 && t < 706;
    if (f > 700) {
        c->gas = (f / 7) % 13 != 0;
        c->steer = (float)((int)(rnd() % 3) - 1) * 0.0f + ((f / 90) % 4 == 1 ? -0.6f : (f / 90) % 4 == 3 ? 0.6f : 0);
        c->turbo = (f % 600) == 300;
        c->low_gear = (f % 1200) < 200;
        c->fire = (f / 4) & 1;
        c->stick_x = (f / 120) % 3 == 0 ? -0.5f : (f / 120) % 3 == 1 ? 0.5f : 0;
        c->stick_y = (f / 200) % 2 ? 0.4f : -0.4f;
    }
}

/* ---------------- playing ---------------- */
static tz_controls ctl; static bool low_gear = true; static int coin_t = -1; static void help(void);
static void controls(void)
{
    hidScanInput(); u32 k = hidKeysHeld(), d = hidKeysDown(); circlePosition cp; hidCircleRead(&cp);
    memset(&ctl, 0, sizeof ctl);
    int x = cp.dx, y = cp.dy; if (abs(x) < 12) x = 0; else x -= x > 0 ? 12 : -12; if (abs(y) < 12) y = 0; else y -= y > 0 ? 12 : -12;
    float sx = x / 130.0f, sy = y / 130.0f; if (sx > 1) sx = 1; if (sx < -1) sx = -1; if (sy > 1) sy = 1; if (sy < -1) sy = -1;
    if (TZ_GAME == TZ_NIGHTSTR) {
        ctl.stick_x = sx; ctl.stick_y = sy;
        if (k & KEY_DLEFT) ctl.stick_x = -1; if (k & KEY_DRIGHT) ctl.stick_x = 1; if (k & KEY_DUP) ctl.stick_y = 1; if (k & KEY_DDOWN) ctl.stick_y = -1;
        ctl.fire = k & (KEY_A | KEY_R | KEY_ZR); ctl.fire2 = k & (KEY_B | KEY_L | KEY_ZL);
    } else {
        ctl.steer = sx * (0.45f + 0.55f * fabsf(sx));          /* finer near the middle */
        if (k & KEY_DLEFT) ctl.steer = -1; if (k & KEY_DRIGHT) ctl.steer = 1;
        ctl.gas = k & (KEY_A | KEY_ZR); ctl.brake = k & (KEY_B | KEY_ZL);
        if (d & KEY_L) { low_gear = !low_gear; }
        ctl.low_gear = low_gear;
        if (TZ_GAME == TZ_SCI) { ctl.fire = k & (KEY_Y | KEY_X); ctl.turbo = k & KEY_R; }
        else ctl.turbo = k & (KEY_R | KEY_X | KEY_Y);
    }
    /* START: a coin, then start */
    if (d & KEY_START) coin_t = 0;
    if (coin_t >= 0) { ctl.coin = coin_t < 6; ctl.start = coin_t >= 30 && coin_t < 40; if (++coin_t > 40) coin_t = -1; }
    if (k & KEY_SELECT) ctl.coin = true;
    tzv_slider = osGet3DSliderState();
    if (TZ_GAME != TZ_NIGHTSTR && (d & (KEY_DUP | KEY_DDOWN))) { tzv_strength += d & KEY_DUP ? 0.1f : -0.1f; if (tzv_strength < 0.2f) tzv_strength = 0.2f; if (tzv_strength > 2) tzv_strength = 2; help(); }
}
static void help(void)
{
    static const char *title[3] = { "CHASE H.Q.", "NIGHT STRIKER", "S.C.I." };
    printf("\x1b[2J\x1b[2;4H%s\n\n", title[TZ_GAME]);
    if (TZ_GAME == TZ_NIGHTSTR) printf("   Circle Pad   fly\n   A or R       fire\n   B or L       fire 2\n   START        coin and start\n   SELECT       coin\n\n   START+SELECT quit\n");
    else printf("   Circle Pad   steer\n   A or ZR      gas\n   B or ZL      brake\n   L            gear (low / high)\n   R%s       turbo\n%s   START        coin and start\n   SELECT       coin\n\n   Up / Down    3D depth: %d %%\n   START+SELECT quit\n",
        TZ_GAME == TZ_SCI ? "      " : ", X, Y", TZ_GAME == TZ_SCI ? "   X or Y       fire\n" : "", (int)(tzv_strength * 100 + 0.5f));
}

int main(void)
{
    gfxInitDefault(); consoleInit(GFX_BOTTOM, NULL); osSetSpeedupEnable(true);
    gname = tz_game_name(TZ_GAME);
    char p[96]; snprintf(p, sizeof p, DIR "%s-log.txt", gname); log_start(p); load_test();
    printf("\x1b[2;4H%s\n\n   Reading the ROMs...\n", gname);
    tz_roms *r = malloc(sizeof *r); tz_machine *m = malloc(sizeof *m); char err[256] = "out of memory";
    bool n3 = false; APT_CheckNew3DS(&n3);
    snprintf(p, sizeof p, DIR "%s.zip", gname);
    if (!r || !m || !tz_load_roms(r, TZ_GAME, p, err, sizeof err)) {
        say("STOPPED %s\n", err); printf("\n   %s\n\n   Put %s.zip (the MAME set) in\n   sdmc:/3ds/taitoz/\n\n   START: quit\n", err, gname);
        while (aptMainLoop()) { hidScanInput(); if (hidKeysDown() & KEY_START) break; gspWaitForVBlank(); }
        log_end(); gfxExit(); return 1;
    }
    memset(m, 0, sizeof *m);
    tz_machine_init(m, r);
    snprintf(p, sizeof p, DIR "%s-depth.txt", gname);
    if (!test.on) { FILE *f = fopen(p, "r"); int dd; if (f) { if (fscanf(f, "%d", &dd) == 1 && dd >= 20 && dd <= 200) tzv_strength = dd / 100.0f; fclose(f); } }
    tzv_open(); tz_sound_set_rate(RATE, RATE / SCREEN_HZ); tz_machine_reset(m); snd_open();
    tz_set_line_callback(line_cb);
    if (test.nshots) gfxSetDoubleBuffering(GFX_TOP, false);
    say("new3ds %d, linear free %u KB\nframe | game picture sound | worst speed drawn gaps | sprites quads batches built cells road lost fill | hash interp\n", n3, (unsigned)linearSpaceFree() / 1024);
    help();
    tzv_slider = test.stereo / 100.0f;
    if (test.prof) tz_prof_clock = tick;
    u32 due = C3D_FrameCounter(0); u64 t0 = svcGetSystemTick(), run = 0, worst = 0, snd = 0, pic = 0; int drawn = 0, late = 0, built = 0, cells = 0, maxb = 0, maxq = 0; double fill = 0; const int every = 300;
    for (int f = 1; aptMainLoop(); f++) {
        if (test.on && test.play) script(&ctl, f - 1);      /* the Mac host counts from 0: its picture n is ours n + 1 */
        else if (!test.on) { controls(); if ((hidKeysHeld() & (KEY_START | KEY_SELECT)) == (KEY_START | KEY_SELECT)) break; }
        else { hidScanInput(); if ((hidKeysHeld() & (KEY_START | KEY_SELECT)) == (KEY_START | KEY_SELECT)) break; }
        if (test.on && test.frames && f > test.frames) break;
        if (test.flip) tzv_slider = f / test.flip % 2 ? 1 : 0;
        tzv_gear = TZ_GAME != TZ_NIGHTSTR ? ctl.low_gear : -1;
        tz_input_apply(m, &ctl);
        tzv_skip = late > 0 || f < test.skip; drawn += !tzv_skip;
        tzv_dump = NULL; for (int i = 0; i < test.nshots; i++) if (test.shots[i] == f) tzv_dump = say;
        u64 t = svcGetSystemTick(), p0 = pic_ticks;
        tz_run_frame(m); snd_wait(); snd_start();
        u64 t2 = svcGetSystemTick(); run += t2 - t - (pic_ticks - p0); if (t2 - t > worst) worst = t2 - t;
        built += tzv.built; cells += tzv.cells; if (tzv.batches > maxb) maxb = tzv.batches; if (tzv.quads > maxq) maxq = tzv.quads; fill += tzv.fill;
        for (int i = 0; i < test.nshots; i++) if (test.shots[i] == f) { snd_wait(); shot(f); }
        if (!test.on || test.pace) {       /* one game frame a screen refresh: 0.4 % slower than the arcade */
            due++; s32 ahead = (s32)(due - C3D_FrameCounter(0));
            while (ahead > 0) { gspWaitForVBlank(); ahead = (s32)(due - C3D_FrameCounter(0)); }
            late = ahead < 0 ? -ahead : 0; if (late > 6) { due = C3D_FrameCounter(0); late = 0; }
            if (late && tzv_skip && (f & 3) == 0) late = 0;          /* never without any picture */
        }
        if (f % every == 0) {
            u64 now = svcGetSystemTick(); double wall = ms(now - t0);
            say("%5d | %6.2f %6.2f %6.2f | %6.2f %5.1f%% %3d %d | %d %d %d %.1f %.0f %d %d %.2f | %08x %llu gpu %.2f view %d\n", f, ms(run) / every, ms(pic_ticks - pic) / (drawn ? drawn : 1), ms(snd_ticks - snd) / every, ms(worst), 100 * every * 1000 / SCREEN_HZ / wall, drawn, gaps,
                tzv.sprites, maxq, maxb, (double)built / every, (double)cells / every, tzv.roadlines, tzv.lost, fill / (drawn ? drawn : 1), (unsigned)hash(m), (unsigned long long)(tz_recomp_interp_count[0] + tz_recomp_interp_count[1]), C3D_GetDrawingTime(), tzv.view);
            if (test.prof) { say("      main %.2f sub %.2f z80+ym %.2f | colours+cells %.2f road %.2f layers %.2f sprites %.2f submit %.2f wait %.2f\n", ms(tz_prof[0]) / every, ms(tz_prof[1]) / every, ms(tz_prof[2]) / every,
                ms(tzv_part[0]) / every, ms(tzv_part[1]) / every, ms(tzv_part[2]) / every, ms(tzv_part[3]) / every, ms(tzv_part[4]) / every, ms(tzv.wait) / every); memset(tz_prof, 0, sizeof tz_prof); memset(tzv_part, 0, sizeof tzv_part); tzv.wait = 0; }
            t0 = svcGetSystemTick(); run = worst = 0; snd = snd_ticks; pic = pic_ticks; drawn = built = cells = maxb = maxq = 0; fill = 0;
        }
    }
    say("DONE peak %d\n", peak);
    snprintf(p, sizeof p, DIR "%s-depth.txt", gname);
    if (!test.on) { FILE *f = fopen(p, "w"); if (f) { fprintf(f, "%d\n", (int)(tzv_strength * 100 + 0.5f)); fclose(f); } }
    /* closing: never wait without a limit (when HOME closes a suspended app, things that wait for a vblank never end) */
    stop = true; LightSemaphore_Release(&go, 1); threadJoin(th, 500000000LL); if (dsp) { ndspChnWaveBufClear(0); ndspExit(); }
    tzv_close(); log_end(); gfxExit(); return 0;
}
