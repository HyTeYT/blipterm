// SPDX-License-Identifier: MIT
// blipterm - sci-fi sounds and text animations for any macOS terminal.
//
// Runs your shell inside a pseudo-terminal and listens to what goes by:
//   keyboard -> shell   makes key sounds
//   shell -> screen     makes data chatter, and animates plain lines of text
// Animated lines always end with their original bytes redrawn in place, so the
// screen ends up exactly as the program drew it. All else passes unmodified.
// All sound is synthesized. Nothing typed or displayed is ever stored.

#include <AudioToolbox/AudioToolbox.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <util.h>
#include <wchar.h>

#define VERSION "0.1.0"
#define SR 48000.0f

static double now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }

static uint32_t rnd_next(uint32_t *s) {
    *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5;
    return *s;
}
static float rnd(uint32_t *s) { return (rnd_next(s) >> 8) / 16777216.0f; } // 0..1

// ---------------------------------------------------------------- Synth

typedef enum { S_KEY, S_SPACE, S_ENTER, S_BACKSPACE, S_NAV, S_TAB, S_CTRL,
               S_PASTE, S_DATA, S_LINE, S_FLOOD, S_BOOT, S_DONE, S_COUNT } Sound;
static const char *sound_name[S_COUNT] = { "key", "space", "enter", "backspace",
    "nav", "tab", "ctrl", "paste", "data", "line", "flood", "boot", "done" };

typedef enum { T_BRIDGE, T_REACTOR, T_DROID, T_VOID, T_COUNT } Theme;
static const char *theme_name[T_COUNT] = { "bridge", "reactor", "droid", "void" };
static const char *theme_about[T_COUNT] = {
    "clean starship console, glassy blips",
    "old industrial freighter: relays, hum, heavy clunks",
    "chatty little robot: whistles, warbles, chirps",
    "deep space: soft, slow, lots of echo" };
static int find_name(const char *s, const char *const *names, int n) {
    for (int i = 0; i < n; i++) if (!strcmp(s, names[i])) return i;
    return -1;
}
static int find_theme(const char *s) { return find_name(s, theme_name, T_COUNT); }

typedef struct {
    bool on;
    int delay, attack, age;
    float phase, freq, sweep;             // carrier, per-sample pitch multiplier
    float mphase, ratio, index, idecay;   // FM modulator
    float env, decay, amp, pan, echo;
    float noise, cutoff, low, band;       // noise mix and its band-pass
} Voice;

#define VOICES 64
#define ECHO_LEN 16384
typedef struct {
    Voice v[VOICES];
    float el[ECHO_LEN], er[ECHO_LEN], lpl, lpr;
    int epos, steal;
    uint32_t seed;
    float volume, gain;       // gain scales the sound being triggered
    float feedback, damp;     // echo character, set by the theme
} Synth;

typedef struct { float at, attack, len, f0, f1, amp, ratio, index, noise, cutoff, pan, echo; } Tone;

static void tone(Synth *s, Tone t) {
    int slot = -1;
    for (int i = 0; i < VOICES; i++) if (!s->v[i].on) { slot = i; break; }
    if (slot < 0) { slot = s->steal; s->steal = (s->steal + 1) % VOICES; }
    float n = t.len * SR;                 // len = time to fall 60 dB
    s->v[slot] = (Voice){
        .on = true, .delay = (int)(t.at * SR), .attack = (int)(t.attack * SR) + 24,
        .freq = t.f0, .sweep = t.f1 > 0 ? powf(t.f1 / t.f0, 1 / n) : 1,
        .ratio = t.ratio, .index = t.index, .idecay = powf(0.05f, 1 / n),
        .env = 1, .decay = powf(0.001f, 1 / n), .amp = t.amp * s->gain,
        .pan = t.pan, .echo = t.echo, .noise = t.noise,
        .cutoff = 2 * sinf((float)M_PI * fminf(t.cutoff, 7500) / SR),
    };
}

// Minor pentatonic, so random grains always sound musical together.
static float scale_note(Synth *s, float base, int range) {
    static const int step[5] = { 0, 3, 5, 7, 10 };
    int k = (int)(rnd(&s->seed) * range);
    return base * powf(2, (step[k % 5] + 12 * (k / 5)) / 12.0f);
}

static void trigger_bridge(Synth *s, Sound snd) {
    float r = rnd(&s->seed), p = rnd(&s->seed) * 2 - 1, d = 0.94f + 0.12f * r;
    switch (snd) {
    case S_KEY:
        tone(s, (Tone){ .len=.018f, .f0=100, .noise=1, .cutoff=4200*d, .amp=.55f, .pan=p*.25f });
        tone(s, (Tone){ .len=.060f, .f0=210*d, .f1=120, .amp=.40f, .pan=p*.25f });
        tone(s, (Tone){ .len=.050f, .f0=2350*d, .f1=2050*d, .ratio=1.41f, .index=1.2f, .amp=.10f, .pan=p*.4f, .echo=.35f });
        break;
    case S_SPACE:
        tone(s, (Tone){ .len=.025f, .f0=100, .noise=1, .cutoff=2300*d, .amp=.55f });
        tone(s, (Tone){ .len=.090f, .f0=150*d, .f1=80, .amp=.50f });
        break;
    case S_BACKSPACE:
        tone(s, (Tone){ .len=.018f, .f0=100, .noise=1, .cutoff=3000*d, .amp=.45f });
        tone(s, (Tone){ .len=.080f, .f0=1300*d, .f1=420, .ratio=.5f, .index=1.5f, .amp=.18f, .echo=.3f });
        break;
    case S_ENTER:
        tone(s, (Tone){ .len=.030f, .f0=100, .noise=1, .cutoff=2600, .amp=.6f });
        tone(s, (Tone){ .len=.160f, .f0=130, .f1=48, .amp=.65f });
        tone(s, (Tone){ .at=.012f, .len=.190f, .f0=440, .f1=1320, .ratio=2, .index=1.8f, .amp=.17f, .pan=-.4f, .echo=.6f });
        tone(s, (Tone){ .at=.060f, .len=.240f, .f0=1320, .ratio=1.5f, .index=.8f, .amp=.12f, .pan=.4f, .echo=.7f });
        break;
    case S_NAV:
        tone(s, (Tone){ .len=.012f, .f0=100, .noise=1, .cutoff=5000, .amp=.35f });
        tone(s, (Tone){ .len=.045f, .f0=980*d, .ratio=2, .index=.7f, .amp=.16f, .pan=p*.3f });
        break;
    case S_TAB:
        tone(s, (Tone){ .len=.060f, .f0=1175, .ratio=2, .index=1, .amp=.18f, .pan=-.4f, .echo=.4f });
        tone(s, (Tone){ .at=.045f, .len=.080f, .f0=1760, .ratio=2, .index=1, .amp=.18f, .pan=.4f, .echo=.5f });
        break;
    case S_CTRL:
        tone(s, (Tone){ .len=.260f, .f0=520, .f1=90, .ratio=.51f, .index=4, .amp=.30f, .echo=.5f });
        tone(s, (Tone){ .len=.050f, .f0=100, .noise=1, .cutoff=1500, .amp=.5f });
        break;
    case S_PASTE:
        for (int i = 0; i < 6; i++)
            tone(s, (Tone){ .at=i*.028f, .len=.110f, .f0=587*powf(2, i*5/12.0f/1.6f), .ratio=2,
                            .index=1.4f, .amp=.14f, .pan=i*.3f-.75f, .echo=.6f });
        break;
    case S_DATA:
        tone(s, (Tone){ .len=.030f+.035f*r, .f0=scale_note(s, 880, 10), .ratio=r>.6f?3.01f:1.5f,
                        .index=.6f+1.6f*r, .amp=.10f+.05f*r, .pan=p*.8f, .echo=.35f });
        break;
    case S_LINE:
        tone(s, (Tone){ .len=.010f, .f0=100, .noise=1, .cutoff=6000, .amp=.20f, .pan=p*.5f });
        tone(s, (Tone){ .len=.070f, .f0=scale_note(s, 440, 5), .ratio=2, .index=1.3f, .amp=.14f, .pan=p*.6f, .echo=.45f });
        break;
    case S_FLOOD:   // heavy output: a layer of warble and air beneath the chatter
        tone(s, (Tone){ .attack=.02f, .len=.220f, .f0=scale_note(s, 110, 5), .ratio=1.007f, .index=3, .amp=.16f, .pan=p*.6f, .echo=.3f });
        tone(s, (Tone){ .attack=.02f, .len=.120f, .f0=100, .noise=1, .cutoff=900+2200*r, .amp=.13f, .pan=-p*.7f });
        break;
    case S_BOOT:
        tone(s, (Tone){ .attack=.25f, .len=1.5f, .f0=55, .f1=220, .ratio=1.005f, .index=4, .amp=.32f, .echo=.3f });
        tone(s, (Tone){ .attack=.20f, .len=1.1f, .f0=100, .noise=1, .cutoff=1400, .amp=.15f, .pan=.4f, .echo=.4f });
        for (int i = 0; i < 4; i++) {
            static const float n[4] = { 587.3f, 880, 1174.7f, 1760 };
            tone(s, (Tone){ .at=.38f+i*.085f, .len=.45f, .f0=n[i], .ratio=2, .index=1.2f, .amp=.14f, .pan=i*.4f-.6f, .echo=.8f });
        }
        break;
    case S_DONE:
        for (int i = 0; i < 3; i++) {
            static const float n[3] = { 880, 1318.5f, 1760 };
            tone(s, (Tone){ .at=i*.13f, .len=.70f, .f0=n[i], .ratio=2, .index=1.1f, .amp=.26f, .pan=i*.4f-.4f, .echo=.8f });
        }
        break;
    default: break;
    }
}

// Heavy machinery: relays, transformer hum, amber CRTs.
static void trigger_reactor(Synth *s, Sound snd) {
    float r = rnd(&s->seed), p = rnd(&s->seed) * 2 - 1, d = 0.92f + 0.16f * r;
    switch (snd) {
    case S_KEY:
        tone(s, (Tone){ .len=.030f, .f0=100, .noise=1, .cutoff=1700*d, .amp=.75f, .pan=p*.2f });
        tone(s, (Tone){ .len=.085f, .f0=115*d, .f1=62, .ratio=1.6f, .index=1.5f, .amp=.55f, .pan=p*.2f });
        tone(s, (Tone){ .at=.035f, .len=.012f, .f0=100, .noise=1, .cutoff=3200*d, .amp=.30f, .pan=p*.2f });
        break;
    case S_SPACE:
        tone(s, (Tone){ .len=.045f, .f0=100, .noise=1, .cutoff=1000*d, .amp=.8f });
        tone(s, (Tone){ .len=.130f, .f0=85*d, .f1=45, .ratio=1.6f, .index=1.5f, .amp=.6f });
        break;
    case S_BACKSPACE:
        tone(s, (Tone){ .len=.030f, .f0=100, .noise=1, .cutoff=1300, .amp=.7f });
        tone(s, (Tone){ .len=.090f, .f0=240*d, .f1=90, .ratio=1.01f, .index=4, .amp=.25f });
        break;
    case S_ENTER:
        tone(s, (Tone){ .len=.070f, .f0=100, .noise=1, .cutoff=800, .amp=1.0f, .echo=.3f });
        tone(s, (Tone){ .len=.300f, .f0=95, .f1=34, .ratio=1.4f, .index=2.5f, .amp=.75f, .echo=.2f });
        tone(s, (Tone){ .at=.070f, .len=.160f, .f0=330, .ratio=1, .index=3, .amp=.13f, .echo=.4f });
        break;
    case S_NAV:
        tone(s, (Tone){ .len=.022f, .f0=100, .noise=1, .cutoff=2400*d, .amp=.6f, .pan=p*.3f });
        break;
    case S_TAB:
        for (int i = 0; i < 2; i++) {
            tone(s, (Tone){ .at=i*.06f, .len=.025f, .f0=100, .noise=1, .cutoff=2000, .amp=.6f, .pan=i-.5f });
            tone(s, (Tone){ .at=i*.06f, .len=.070f, .f0=330, .ratio=1, .index=3, .amp=.16f, .pan=i-.5f, .echo=.3f });
        }
        break;
    case S_CTRL:
        for (int i = 0; i < 2; i++)
            tone(s, (Tone){ .at=i*.15f, .len=.220f, .f0=185, .f1=165, .ratio=.503f, .index=6, .amp=.34f, .echo=.3f });
        break;
    case S_PASTE:
        for (int i = 0; i < 7; i++)
            tone(s, (Tone){ .at=i*.035f, .len=.030f, .f0=100, .noise=1, .cutoff=900+i*350, .amp=.6f, .pan=i*.25f-.75f, .echo=.3f });
        break;
    case S_DATA:
        tone(s, (Tone){ .len=.014f+.012f*r, .f0=100, .noise=1, .cutoff=1500+2600*r, .amp=.30f, .pan=p*.6f, .echo=.15f });
        if (r > .55f) tone(s, (Tone){ .len=.045f, .f0=r>.8f?660:495, .ratio=1, .index=2.5f, .amp=.09f, .pan=p*.6f, .echo=.3f });
        break;
    case S_LINE:
        tone(s, (Tone){ .len=.050f, .f0=100, .noise=1, .cutoff=1100*d, .amp=.45f, .pan=p*.4f });
        tone(s, (Tone){ .len=.075f, .f0=140*d, .f1=90, .ratio=1.6f, .index=1, .amp=.28f, .pan=p*.4f });
        break;
    case S_FLOOD:
        tone(s, (Tone){ .attack=.03f, .len=.300f, .f0=58*d, .ratio=1.01f, .index=4, .amp=.32f, .pan=p*.4f });
        tone(s, (Tone){ .attack=.03f, .len=.200f, .f0=100, .noise=1, .cutoff=350+500*r, .amp=.30f, .pan=-p*.5f });
        break;
    case S_BOOT:
        tone(s, (Tone){ .len=.120f, .f0=100, .noise=1, .cutoff=600, .amp=1.0f, .echo=.6f });
        tone(s, (Tone){ .attack=.45f, .len=2.2f, .f0=38, .f1=78, .ratio=2.01f, .index=5, .amp=.55f, .echo=.2f });
        tone(s, (Tone){ .attack=.30f, .len=1.4f, .f0=100, .noise=1, .cutoff=420, .amp=.35f, .echo=.3f });
        for (int i = 0; i < 3; i++)
            tone(s, (Tone){ .at=.55f+i*.16f, .len=.040f, .f0=100, .noise=1, .cutoff=1500+i*400, .amp=.7f, .pan=i*.6f-.6f, .echo=.5f });
        break;
    case S_DONE:
        tone(s, (Tone){ .len=.080f, .f0=100, .noise=1, .cutoff=900, .amp=.7f, .echo=.4f });
        for (int i = 0; i < 2; i++)
            tone(s, (Tone){ .at=.06f+i*.26f, .attack=.01f, .len=.60f, .f0=i?440:330, .ratio=1, .index=2.2f, .amp=.32f, .echo=.6f });
        break;
    default: break;
    }
}

// Everything is a voice: whistles and warbles that slide around.
static void trigger_droid(Synth *s, Sound snd) {
    float r = rnd(&s->seed), p = rnd(&s->seed) * 2 - 1, d = 0.85f + 0.3f * r;
    switch (snd) {
    case S_KEY:
        tone(s, (Tone){ .len=.014f, .f0=100, .noise=1, .cutoff=3800, .amp=.35f, .pan=p*.2f });
        tone(s, (Tone){ .len=.060f, .f0=1250*d, .f1=1250*d*(p>0?1.5f:.7f), .amp=.24f, .pan=p*.3f, .echo=.12f });
        break;
    case S_SPACE:
        tone(s, (Tone){ .len=.080f, .f0=620*d, .f1=430, .ratio=.25f, .index=1, .amp=.32f });
        break;
    case S_BACKSPACE:
        tone(s, (Tone){ .len=.130f, .f0=1500*d, .f1=380, .ratio=.06f, .index=2, .amp=.25f, .echo=.15f });
        break;
    case S_ENTER:
        tone(s, (Tone){ .len=.120f, .f0=650, .f1=1900, .amp=.27f, .echo=.2f });
        tone(s, (Tone){ .at=.085f, .len=.150f, .f0=2300, .f1=1500, .ratio=.03f, .index=3, .amp=.24f, .echo=.3f });
        break;
    case S_NAV:
        tone(s, (Tone){ .len=.045f, .f0=1700*d, .f1=2100*d, .amp=.18f, .pan=p*.3f });
        break;
    case S_TAB:
        tone(s, (Tone){ .len=.080f, .f0=1100, .f1=1650, .amp=.24f, .pan=-.3f, .echo=.2f });
        tone(s, (Tone){ .at=.075f, .len=.100f, .f0=1500, .f1=2500, .amp=.24f, .pan=.3f, .echo=.2f });
        break;
    case S_CTRL:
        tone(s, (Tone){ .len=.420f, .f0=1500, .f1=210, .ratio=.04f, .index=7, .amp=.32f, .echo=.3f });
        break;
    case S_PASTE:
        for (int i = 0; i < 6; i++) {
            float f = 800 + 1700 * rnd(&s->seed);
            tone(s, (Tone){ .at=i*.045f, .len=.075f, .f0=f, .f1=f*(i%2?1.6f:.65f), .amp=.22f, .pan=i*.25f-.6f, .echo=.2f });
        }
        break;
    case S_DATA: {
        float f = 750 + 1900 * r;
        tone(s, (Tone){ .len=.040f+.060f*rnd(&s->seed), .f0=f, .f1=f*(1+.55f*p), .ratio=r>.7f?.05f:0, .index=r>.7f?3:0, .amp=.14f, .pan=p*.6f, .echo=.2f });
        break; }
    case S_LINE:
        tone(s, (Tone){ .len=.100f, .f0=700*d, .f1=1150*d, .ratio=.05f, .index=2, .amp=.17f, .pan=p*.5f, .echo=.2f });
        break;
    case S_FLOOD:
        tone(s, (Tone){ .attack=.02f, .len=.220f, .f0=300+400*r, .f1=500+500*rnd(&s->seed), .ratio=.09f, .index=5, .amp=.13f, .pan=p*.7f, .echo=.2f });
        break;
    case S_BOOT:
        tone(s, (Tone){ .len=.60f, .attack=.05f, .f0=300, .f1=1900, .ratio=.03f, .index=6, .amp=.30f, .echo=.3f });
        for (int i = 0; i < 7; i++) {
            static const float a[7] = { 900, 1700, 1200, 2300, 1500, 1000, 1400 }, b[7] = { 1500, 1100, 2100, 1600, 2500, 1300, 2700 };
            tone(s, (Tone){ .at=.50f+i*.095f, .len=i==6?.30f:.115f, .f0=a[i], .f1=b[i], .amp=.24f, .pan=(i%3-1)*.4f, .echo=.3f });
        }
        break;
    case S_DONE:
        tone(s, (Tone){ .len=.160f, .f0=900, .f1=1500, .amp=.32f, .pan=-.2f, .echo=.3f });
        tone(s, (Tone){ .at=.15f, .len=.160f, .f0=1200, .f1=2000, .amp=.32f, .pan=.2f, .echo=.3f });
        tone(s, (Tone){ .at=.32f, .len=.480f, .f0=1700, .f1=2700, .ratio=.012f, .index=4, .amp=.32f, .echo=.5f });
        break;
    default: break;
    }
}

// Quiet and slow, mostly echo.
static void trigger_void(Synth *s, Sound snd) {
    float r = rnd(&s->seed), p = rnd(&s->seed) * 2 - 1, d = 0.97f + 0.06f * r;
    switch (snd) {
    case S_KEY:
        tone(s, (Tone){ .len=.030f, .f0=100, .noise=1, .cutoff=1300*d, .amp=.35f, .pan=p*.2f });
        tone(s, (Tone){ .attack=.004f, .len=.180f, .f0=scale_note(s, 293.7f, 5), .ratio=1, .index=.4f, .amp=.17f, .pan=p*.5f, .echo=.5f });
        break;
    case S_SPACE:
        tone(s, (Tone){ .attack=.004f, .len=.200f, .f0=110*d, .f1=80, .amp=.42f, .echo=.2f });
        break;
    case S_BACKSPACE:
        tone(s, (Tone){ .attack=.01f, .len=.220f, .f0=392*d, .f1=220, .ratio=1, .index=.5f, .amp=.22f, .echo=.5f });
        break;
    case S_ENTER:
        tone(s, (Tone){ .attack=.004f, .len=.450f, .f0=98, .f1=49, .amp=.55f, .echo=.3f });
        tone(s, (Tone){ .at=.02f, .attack=.03f, .len=.80f, .f0=587.3f, .ratio=1.002f, .index=.8f, .amp=.14f, .pan=-.4f, .echo=.9f });
        tone(s, (Tone){ .at=.10f, .attack=.03f, .len=.90f, .f0=880, .ratio=1.002f, .index=.6f, .amp=.11f, .pan=.4f, .echo=.9f });
        break;
    case S_NAV:
        tone(s, (Tone){ .attack=.004f, .len=.120f, .f0=440*d, .amp=.17f, .pan=p*.4f, .echo=.4f });
        break;
    case S_TAB:
        tone(s, (Tone){ .attack=.005f, .len=.30f, .f0=587.3f, .amp=.17f, .pan=-.5f, .echo=.7f });
        tone(s, (Tone){ .at=.08f, .attack=.005f, .len=.35f, .f0=784, .amp=.15f, .pan=.5f, .echo=.7f });
        break;
    case S_CTRL:
        tone(s, (Tone){ .attack=.01f, .len=.80f, .f0=220, .f1=55, .ratio=1.01f, .index=2, .amp=.38f, .echo=.6f });
        break;
    case S_PASTE:
        for (int i = 0; i < 5; i++)
            tone(s, (Tone){ .at=i*.06f, .attack=.01f, .len=.45f, .f0=scale_note(s, 293.7f*(1+i/3), 5), .ratio=1, .index=.4f, .amp=.13f, .pan=i*.35f-.7f, .echo=.8f });
        break;
    case S_DATA:
        tone(s, (Tone){ .attack=.008f, .len=.14f+.16f*r, .f0=scale_note(s, 587.3f, 10), .ratio=1.001f, .index=.5f, .amp=.065f, .pan=p*.9f, .echo=.7f });
        break;
    case S_LINE:
        tone(s, (Tone){ .attack=.006f, .len=.26f, .f0=scale_note(s, 146.8f, 5), .ratio=1, .index=.5f, .amp=.15f, .pan=p*.5f, .echo=.5f });
        break;
    case S_FLOOD:
        tone(s, (Tone){ .attack=.08f, .len=.55f, .f0=scale_note(s, 73.4f, 5), .ratio=1.004f, .index=1.5f, .amp=.13f, .pan=p*.7f, .echo=.3f });
        break;
    case S_BOOT:
        for (int i = 0; i < 5; i++) {
            static const float n[5] = { 73.4f, 146.8f, 220, 349.2f, 587.3f };
            tone(s, (Tone){ .at=i*.16f, .attack=.40f, .len=2.4f, .f0=n[i], .ratio=1.003f, .index=1, .amp=.24f-.03f*i, .pan=(i%2?.5f:-.5f)*(i>0), .echo=.7f });
        }
        break;
    case S_DONE:
        for (int i = 0; i < 3; i++) {
            static const float n[3] = { 587.3f, 440, 880 };
            tone(s, (Tone){ .at=i*.24f, .attack=.006f, .len=1.5f, .f0=n[i], .ratio=2.76f, .index=.5f, .amp=.27f, .pan=i*.4f-.4f, .echo=.9f });
        }
        break;
    default: break;
    }
}

static void trigger(Synth *s, Sound snd, Theme theme, float gain) {
    static const float feedback[T_COUNT] = { .38f, .20f, .22f, .66f };
    static const float damp[T_COUNT]     = { .35f, .15f, .45f, .22f };
    s->gain = gain;
    s->feedback = feedback[theme];
    s->damp = damp[theme];
    switch (theme) {
    case T_REACTOR: trigger_reactor(s, snd); break;
    case T_DROID:   trigger_droid(s, snd);   break;
    case T_VOID:    trigger_void(s, snd);    break;
    default:        trigger_bridge(s, snd);  break;
    }
}

static void synth_init(Synth *s, float volume) {
    memset(s, 0, sizeof *s);
    s->seed = 0x5EED1234;
    s->volume = volume;
}

static void synth_render(Synth *s, float *L, float *R, int n) {
    const float tau = 2 * (float)M_PI;
    for (int i = 0; i < n; i++) {
        float l = 0, r = 0, sl = 0, sr = 0;
        for (int k = 0; k < VOICES; k++) {
            Voice *v = &s->v[k];
            if (!v->on) continue;
            if (v->delay > 0) { v->delay--; continue; }
            float x;
            if (v->noise > 0) {
                float w = rnd(&s->seed) * 2 - 1;
                v->low += v->cutoff * v->band;
                v->band += v->cutoff * (w - v->low - 0.6f * v->band);
                x = v->band;
            } else {
                x = sinf(tau * v->phase + v->index * sinf(tau * v->mphase));
                v->phase += v->freq / SR;          v->phase -= floorf(v->phase);
                v->mphase += v->freq * v->ratio / SR; v->mphase -= floorf(v->mphase);
                v->freq *= v->sweep;
                v->index *= v->idecay;
            }
            float a = v->env * v->amp;
            if (v->age < v->attack) a *= (float)v->age / v->attack;
            v->age++;
            v->env *= v->decay;
            if (v->env < 0.0005f) v->on = false;
            x *= a;
            float xl = x * (1 - v->pan) * .7f, xr = x * (1 + v->pan) * .7f;
            l += xl; r += xr; sl += xl * v->echo; sr += xr * v->echo;
        }
        // Darkening ping-pong echo gives everything a sense of space.
        float dl = s->el[(s->epos - 5280) & (ECHO_LEN - 1)];
        float dr = s->er[(s->epos - 7680) & (ECHO_LEN - 1)];
        s->lpl += s->damp * (dl - s->lpl) + 1e-20f;
        s->lpr += s->damp * (dr - s->lpr) + 1e-20f;
        s->el[s->epos] = sl + s->feedback * s->lpr;
        s->er[s->epos] = sr + s->feedback * s->lpl;
        s->epos = (s->epos + 1) & (ECHO_LEN - 1);
        L[i] = tanhf((l + s->lpl) * 1.1f) * s->volume;
        R[i] = tanhf((r + s->lpr) * 1.1f) * s->volume;
    }
}

// ---------------------------------------------------------------- Live audio
// Main thread -> lock-free ring -> CoreAudio callback. Device start/stop can
// block, so a helper thread does it and the terminal never waits on audio.

#define RING 256
typedef struct { Sound snd; Theme theme; float gain; double t; } Event;
static Event ring[RING];
static atomic_uint ring_w, ring_r;
static dispatch_semaphore_t audio_wake;
static Synth live;
static FILE *debug_log;
static atomic_bool muted;
static Theme theme = T_BRIDGE;                // main thread only; travels with each event
static _Atomic float volume_now;

static OSStatus audio_cb(void *ctx, AudioUnitRenderActionFlags *fl, const AudioTimeStamp *ts,
                         UInt32 bus, UInt32 n, AudioBufferList *out) {
    unsigned r = atomic_load(&ring_r), w = atomic_load(&ring_w);
    double t = now();
    live.volume = atomic_load(&volume_now);
    for (; r != w; r++) {
        Event e = ring[r % RING];
        // Late sounds (slow device start) feel wrong; drop them.
        if (e.snd == S_BOOT || e.snd == S_DONE || t - e.t < 0.2) trigger(&live, e.snd, e.theme, e.gain);
    }
    atomic_store(&ring_r, r);
    synth_render(&live, out->mBuffers[0].mData, out->mBuffers[1].mData, (int)n);
    return noErr;
}

static AudioUnit audio_open(void) {
    AudioComponentDescription d = { kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput,
                                    kAudioUnitManufacturer_Apple, 0, 0 };
    AudioComponent c = AudioComponentFindNext(NULL, &d);
    AudioUnit u = NULL;
    if (!c || AudioComponentInstanceNew(c, &u)) return NULL;
    AudioStreamBasicDescription f = { SR, kAudioFormatLinearPCM,
        kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved, 4, 1, 4, 2, 32, 0 };
    AURenderCallbackStruct cb = { audio_cb, NULL };
    if (AudioUnitSetProperty(u, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f) ||
        AudioUnitSetProperty(u, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb) ||
        AudioUnitInitialize(u)) {
        AudioComponentInstanceDispose(u);
        return NULL;
    }
    return u;
}

static void *audio_thread(void *arg) {
    AudioUnit u = NULL;
    bool running = false;
    double last = now(), retry = 0;
    for (;;) {
        if (!dispatch_semaphore_wait(audio_wake, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC)))
            last = now();
        if (!running && atomic_load(&ring_r) != atomic_load(&ring_w) && now() > retry) {
            if (!u) u = audio_open();
            running = u && AudioOutputUnitStart(u) == noErr;
            if (!running) retry = now() + 5;
            if (debug_log) fprintf(debug_log, "%.3f audio %s\n", now(), running ? "started" : "unavailable");
        } else if (running && now() - last > 30) {   // let the Mac's audio sleep
            AudioOutputUnitStop(u);
            running = false;
        }
    }
    return NULL;
}

static void play_at(Sound s, double gain) {
    if (gain < .02) return;
    if (debug_log) fprintf(debug_log, "%.3f %s %s %.2f\n", now(), sound_name[s], theme_name[theme], gain);
    if (atomic_load(&muted) || !audio_wake) return;
    unsigned w = atomic_load(&ring_w);
    if (w - atomic_load(&ring_r) >= RING) {
        dispatch_semaphore_signal(audio_wake);
        return;
    }
    ring[w % RING] = (Event){ s, theme, (float)gain, now() };
    atomic_store(&ring_w, w + 1);
    dispatch_semaphore_signal(audio_wake);
}

static void play(Sound s) { play_at(s, 1); }

// ---------------------------------------------------------------- Long commands
// A command is running while the terminal's foreground job isn't the shell, or
// while the shell has its line editor off (it's busy with a loop or function).
// Left alone long enough, its chatter fades to silence and a chime marks the
// end. Touching the keyboard brings the sound back: you're there, no chime.

static double fade_after = 5;       // seconds; 0 = never fade, no chime
static bool op_on;
static double op_start, op_seen, last_touch = -10, submit_at = -10;

static double unattended(double t) { return t - fmax(op_start, last_touch); }

static double output_gain(void) {
    if (!op_on || fade_after <= 0) return 1;
    double q = 1 - (unattended(now()) - fade_after) / fmin(4, fade_after);
    return q >= 1 ? 1 : q <= 0 ? 0 : q * q;
}

// Returns seconds until the next check, or -1 when nothing is running.
static double op_tick(int master, pid_t shell) {
    double t = now();
    if (!op_on && t - submit_at > 3) return -1;
    pid_t fg = tcgetpgrp(master);
    struct termios tio;
    bool editing = tcgetattr(master, &tio) || !(tio.c_lflag & ICANON);
    if ((fg > 0 && fg != shell) || !editing) {
        if (!op_on) { op_on = true; op_start = t; }
        op_seen = t;
    } else if (op_on && t - op_seen > .25) {     // loops hop between jobs; wait it out
        op_on = false;
        if (fade_after > 0 && unattended(op_seen) >= fade_after) play(S_DONE);
    }
    return .05;
}

// ---------------------------------------------------------------- Keyboard

static bool keys_on = true, output_on = true;
static double last_key = -10;       // last key whose echo we expect to see

typedef struct { int st; bool paste, st_esc; char p[32]; int np, skip; double t; } InParser;
enum { GROUND, ESC, CSI, SS3, STRING };
static InParser in = { 0 };

static void hear_input(const uint8_t *b, size_t n) {
    double t = now();
    if (in.st != GROUND && t - in.t > 0.1) in.st = GROUND;   // e.g. Alt+] is not a sequence
    in.t = t;
    Sound hit[4]; int hits = 0, keys = 0;
    bool pasted = false, submit = false;
#define HIT(s) do { keys++; if (hits < 4) hit[hits++] = (s); } while (0)
    for (size_t i = 0; i < n; i++) {
        uint8_t c = b[i];
        if (in.skip > 0) { in.skip--; continue; }
        switch (in.st) {
        case GROUND:
            if (c == 27) { in.st = ESC; break; }
            if (in.paste || (c & 0xC0) == 0x80) break;
            if (c == '\r' || c == '\n') { HIT(S_ENTER); submit = true; }
            else if (c == 127 || c == 8) HIT(S_BACKSPACE);
            else if (c == '\t') HIT(S_TAB);
            else if (c == ' ') HIT(S_SPACE);
            else if (c == 3 || c == 4 || c == 26 || c == 28) { HIT(S_CTRL); submit = true; }
            else if (c < 32) HIT(S_NAV);
            else HIT(S_KEY);
            break;
        case ESC:
            in.np = 0;
            if (c == '[') in.st = CSI;
            else if (c == 'O') in.st = SS3;
            else if (c == ']' || c == 'P' || c == '_' || c == '^') { in.st = STRING; in.st_esc = false; }
            else { in.st = GROUND; if (!in.paste) HIT(c == 127 ? S_BACKSPACE : S_NAV); }
            break;
        case SS3:
            in.st = GROUND;
            HIT(S_NAV);
            break;
        case STRING:                      // terminal's reply to a query: silent
            if (c == 7 || (in.st_esc && c == '\\')) in.st = GROUND;
            in.st_esc = c == 27;
            break;
        case CSI:
            if (c < 0x40) { if (in.np < 31) in.p[in.np++] = (char)c; break; }
            in.st = GROUND;
            in.p[in.np] = 0;
            if (c == '~' && !strcmp(in.p, "200")) { in.paste = pasted = true; break; }
            if (c == '~' && !strcmp(in.p, "201")) { in.paste = false; break; }
            if (c == 'M' && in.np == 0) { in.skip = 3; break; }           // old-style mouse
            if (in.paste || strchr("RcnIOMmyt", c) || in.p[0] == '?' || in.p[0] == '>') break;
            if (c == 'u' && strstr(in.p, ":3")) break;                    // key release
            if (c == 'u' && !strncmp(in.p, "13", 2)) { HIT(S_ENTER); break; }
            HIT(S_NAV);
            break;
        }
    }
    if (in.st == ESC && n == 1) { in.st = GROUND; HIT(S_NAV); }           // Esc key itself
    if (keys > 4) { pasted = true; }                                      // unbracketed paste
    if (keys || pasted) last_key = submit ? -10 : t;
    if (keys || pasted) last_touch = t;
    if (submit || pasted) submit_at = t;
    if (!keys_on) return;
    if (pasted) play(S_PASTE);
    else for (int i = 0; i < hits; i++) play(hit[i]);
}

// ---------------------------------------------------------------- Screen output

static struct { int st; bool st_esc, cr, alt; char p[32]; int np; } out;
static double backlog, next_grain, next_flood, next_repaint;
static int lines_pending;

static void hear_output(const uint8_t *b, size_t n) {
    int glyphs = 0, lines = 0;
    bool repaint = false, was_alt = out.alt;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = b[i];
        switch (out.st) {
        case GROUND:
            if (out.cr && c != '\n' && c != '\r' && c > 32) repaint = true;  // progress bar style
            if (c > 32 || c == '\n') out.cr = false;
            if (c == 27) out.st = ESC;
            else if (c == '\n') lines++;
            else if (c == '\r') out.cr = true;
            else if (c > 32 && c != 127 && (c & 0xC0) != 0x80) glyphs++;
            break;
        case ESC:
            out.np = 0;
            if (c == '[') out.st = CSI;
            else if (c == ']' || c == 'P' || c == '_' || c == '^' || c == 'X') { out.st = STRING; out.st_esc = false; }
            else if (c >= 0x20 && c < 0x30) out.st = SS3;     // charset etc: one more byte
            else out.st = GROUND;
            break;
        case SS3: out.st = GROUND; break;
        case STRING:
            if (c == 7 || (out.st_esc && c == '\\')) out.st = GROUND;
            out.st_esc = c == 27;
            break;
        case CSI:
            if (c == 27) { out.st = ESC; break; }
            if (c < 0x40) { if (out.np < 31) out.p[out.np++] = (char)c; break; }
            out.st = GROUND;
            out.p[out.np] = 0;
            if (strchr("AFHf", c)) repaint = true;
            if (c == 'h' || c == 'l') {
                if (strstr(out.p, "1049") || strstr(out.p, "1047") || !strcmp(out.p, "?47")) out.alt = c == 'h';
                if (strstr(out.p, "2026")) repaint = true;
            }
            break;
        }
    }
    if (!output_on || !glyphs) return;
    if (out.alt || was_alt) { backlog = 0; lines_pending = 0; return; }   // vim, htop...
    double t = now(), since = t - last_key;
    // Characters you type are echoed back as output; the key already made a sound.
    if ((!lines || repaint) && ((since < .08 && glyphs <= 256) || (since < .4 && glyphs <= 2))) return;
    if (repaint) {                                     // spinners: an occasional blip
        if (t < next_repaint) return;
        next_repaint = t + .15;
        backlog = fmin(backlog + 1, 12);
        return;
    }
    backlog = fmin(backlog + 1 + glyphs / 7.0, 12);    // cap = tail of ~1/3 second
    lines_pending = lines_pending + lines > 3 ? 3 : lines_pending + lines;
}

// Plays queued chatter at a bounded rate. Returns seconds until next due, or -1.
static double chatter_tick(void) {
    if (backlog < 1) { backlog = 0; lines_pending = 0; return -1; }
    double t = now();
    if (t < next_grain) return next_grain - t;
    static uint32_t seed = 0xC0FFEE;
    double fill = backlog / 12;
    double gain = output_gain();
    if (lines_pending) { play_at(S_LINE, gain); lines_pending--; }
    else play_at(S_DATA, gain);
    if (fill > .8 && t >= next_flood) { play_at(S_FLOOD, gain); next_flood = t + .11; }
    backlog -= 1;
    next_grain = t + (.055 - .030 * fill) * (.6 + .8 * rnd(&seed));
    return next_grain - t;
}

// ---------------------------------------------------------------- Text animation

static bool write_all(int fd, const uint8_t *b, size_t n) {
    while (n) {
        ssize_t k = write(fd, b, n);
        if (k < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN) { usleep(1000); continue; }
            return false;
        }
        b += k; n -= (size_t)k;
    }
    return true;
}

typedef enum { A_AUTO, A_OFF, A_TYPE, A_DECRYPT, A_SCAN, A_GLITCH, A_FADE, A_COUNT } Anim;
static const char *anim_name[A_COUNT] = { "auto", "off", "type", "decrypt", "scan", "glitch", "fade" };
static const char *anim_about[A_COUNT] = {
    "match the sound theme", "no animation",
    "teletype with a glowing cursor", "scrambled code that resolves into text",
    "a bright beam sweeps the line in", "corrupted signal that locks on",
    "text glows up out of the dark" };
typedef enum { C_AUTO, C_CYAN, C_AMBER, C_GREEN, C_BLUE, C_VIOLET, C_RED, C_COUNT } Color;
static const char *color_name[C_COUNT] = { "auto", "cyan", "amber", "green", "blue", "violet", "red" };
static const uint8_t ramp[C_COUNT][6] = {          // 256-color codes, bright to dark
    { 0 },
    { 195, 123, 51, 44, 30, 23 },  { 230, 221, 214, 172, 130, 94 },
    { 194, 120, 46, 40, 28, 22 },  { 195, 117, 75, 33, 26, 18 },
    { 225, 183, 141, 99, 61, 54 }, { 224, 217, 203, 196, 124, 88 } };
static Anim anim = A_AUTO;
static Color color = C_AUTO;

static Anim anim_now(void) {
    static const Anim match[T_COUNT] = { A_SCAN, A_TYPE, A_DECRYPT, A_FADE };
    return anim == A_AUTO ? match[theme] : anim;
}
static Color color_now(void) {
    static const Color match[T_COUNT] = { C_CYAN, C_AMBER, C_BLUE, C_VIOLET };
    return color == C_AUTO ? match[theme] : color;
}

// Colors and styles in force, as the escape sequences that would recreate them.
typedef struct { char s[256]; int n; bool lost; } TextStyle;
static void style_seq(TextStyle *st, const char *seq, int n) {     // seq = ESC [ ... m
    bool reset = n == 3 || (seq[2] == '0' && (n == 4 || seq[3] == ';'));
    if (reset) { st->n = 0; st->lost = false; }
    if (reset && n <= 4) return;
    if (st->n + n > (int)sizeof st->s) { st->lost = true; return; }
    memcpy(st->s + st->n, seq, (size_t)n);
    st->n += n;
}

// What we know about the real screen: is the cursor at the left edge?
static struct { int st; bool st_esc, at_start; char p[64]; int np; TextStyle style; } scr;

static void track(const uint8_t *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint8_t c = b[i];
        switch (scr.st) {
        case GROUND:
            if (c == 27) scr.st = ESC;
            else if (c == '\r') scr.at_start = true;
            else if (c == '\t' || c >= 32) scr.at_start = false;
            break;
        case ESC:
            scr.np = 0;
            if (c == '[') scr.st = CSI;
            else if (c == ']' || c == 'P' || c == '_' || c == '^' || c == 'X') { scr.st = STRING; scr.st_esc = false; }
            else if (c >= 0x20 && c < 0x30) scr.st = SS3;
            else {
                scr.st = GROUND;
                if (c != '=' && c != '>') { scr.at_start = false; scr.style.lost = true; }
            }
            break;
        case SS3: scr.st = GROUND; break;
        case STRING:
            if (c == 7 || (scr.st_esc && c == '\\')) scr.st = GROUND;
            scr.st_esc = c == 27;
            break;
        case CSI:
            if (scr.np < 60) scr.p[scr.np++] = (char)c;
            else scr.style.lost = true;
            if (c < 0x40) break;
            scr.st = GROUND;
            if (c == 'm' && scr.np < 60 && (scr.np == 1 || (scr.p[0] >= '0' && scr.p[0] <= ';'))) {
                char seq[64] = "\033[";
                memcpy(seq + 2, scr.p, (size_t)scr.np);
                style_seq(&scr.style, seq, scr.np + 2);
            } else if (!strchr("mKhln", c)) scr.at_start = false;
            break;
        }
    }
}

// One line, split into characters and the escape sequences between them.
typedef struct { uint16_t at; uint8_t len, kind; } Item;       // kind: 0 char, 1 blank, 2 style, 3 other
#define LINE_MAX_BYTES 4096
static struct {
    bool on;
    uint8_t raw[LINE_MAX_BYTES]; int raw_n;
    Item item[LINE_MAX_BYTES]; int items, chars;
    TextStyle base;
    Anim fx; Color col;
    double start, dur, next;
    uint32_t seed;
} A = { .seed = 0xDEC0DE };

static bool screen_ok = true;       // false once the terminal has gone away
static void put(const void *b, size_t n) { if (screen_ok && !write_all(1, b, n)) screen_ok = false; }

// Accepts only text whose width on screen is certain. Anything else is left alone.
static bool parse_line(const uint8_t *b, int n, int cols) {
    int raw_n = n, col = 0, ink = 0;
    if (n < 3 || n > LINE_MAX_BYTES || b[n - 1] != '\n' || b[n - 2] != '\r') return false;
    n--;
    while (n && b[n - 1] == '\r') n--;
    A.items = A.chars = 0;
    for (int i = 0; i < n; ) {
        Item it = { (uint16_t)i, 1, 0 };
        uint8_t c = b[i];
        if (c == 27) {
            int j = i + 2;
            if (j >= n || b[i + 1] != '[') return false;
            while (j < n && b[j] >= 0x20 && b[j] < 0x40) j++;
            if (j >= n || j - i > 60 || (b[j] != 'm' && b[j] != 'K')) return false;
            if (b[j] == 'm' && j > i + 2 && (b[i + 2] < '0' || b[i + 2] > ';')) return false;
            it.len = (uint8_t)(j + 1 - i);
            it.kind = b[j] == 'm' ? 2 : 3;
        } else if (c == '\t') { it.kind = 1; col = (col / 8 + 1) * 8; }
        else if (c == ' ') { it.kind = 1; col++; }
        else if (c > 32 && c < 127) { col++; ink++; }
        else if (c >= 0xC2) {
            int len = c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
            wchar_t w = c & (0x7F >> len);
            if (i + len > n) return false;
            for (int k = 1; k < len; k++) {
                if ((b[i + k] & 0xC0) != 0x80) return false;
                w = (w << 6) | (b[i + k] & 0x3F);
            }
            if (wcwidth(w) != 1) return false;
            it.len = (uint8_t)len;
            col++; ink++;
        } else return false;
        if (it.kind < 2) A.chars++;
        A.item[A.items++] = it;
        i += it.len;
    }
    if (ink < 2 || col >= cols) return false;
    memcpy(A.raw, b, (size_t)raw_n);
    A.raw_n = raw_n;
    return true;
}

static void draw_frame(double u) {
    static const char junk[] = "!<>-_/[]{}=+*^?#%&$01234567890ABCDEF";
    static char o[LINE_MAX_BYTES * 24];
    size_t n = 0, cap = sizeof o - 700;
    TextStyle st = A.base;
    int tint = -1, i = 0, len = A.chars;           // tint: -1 = the text's own colors
    double head = A.fx == A_SCAN ? u * (len + 9) : u * len;
#define ADD(p, k) (memcpy(o + n, (p), (size_t)(k)), n += (size_t)(k))
    ADD("\r\033[0m", 5); ADD(st.s, st.n);
    for (int k = 0; k < A.items && n < cap; k++) {
        Item it = A.item[k];
        const char *s = (const char *)A.raw + it.at;
        if (it.kind == 2) { style_seq(&st, s, it.len); if (tint < 0) ADD(s, it.len); continue; }
        if (it.kind == 3) continue;
        int want = -1; bool scramble = false, block = false;
        double x = (double)i / len;
        float r = rnd(&A.seed);
        uint32_t h = (uint32_t)(i + 1) * 2654435761u;
        double fixed = (h >> 16) / 65536.0;        // a steady random number per character
        bool stop = false;
        switch (A.fx) {
        case A_TYPE:
            if (i > head) stop = true;
            else if (head - i < 1) { block = true; want = 1; }
            else if (head - i < 7) want = (int)((head - i) / 2) + 1;
            break;
        case A_SCAN:
            if (i > head) stop = true;
            else if (head - i < 9) want = (int)((head - i) / 1.8);
            break;
        case A_DECRYPT: {
            double settle = .2 + .55 * x + .2 * fixed;
            if (x > u * 4) stop = true;
            else if (u < settle) { scramble = true; want = r < .15f ? 1 : 3 + (r > .6f); }
            else if (u < settle + .1) want = 0;
            break; }
        case A_GLITCH: {
            double bad = (1 - u) * (1 - u);
            if (r < bad * .55) { scramble = true; want = (int)(r * 97) % 5; }
            else if (rnd(&A.seed) < bad * .8) want = (int)(r * 97) % 4;
            break; }
        case A_FADE: {
            int level = 5 - (int)((u * 1.35 - x * .3) * 6);
            want = level > 5 ? 5 : level < 1 ? -1 : level;
            break; }
        default: break;
        }
        if (stop) break;
        i++;
        if (it.kind == 1) { ADD(s, it.len); continue; }
        if (want != tint) {
            ADD("\033[0m", 4);
            if (want < 0) ADD(st.s, st.n);
            else n += (size_t)snprintf(o + n, 16, "\033[38;5;%dm", ramp[A.col][want]);
            tint = want;
        }
        if (block) ADD("\u2588", 3);
        else if (scramble) o[n++] = junk[rnd_next(&A.seed) % (sizeof junk - 1)];
        else ADD(s, it.len);
    }
    put(o, n);
}

static void anim_start(Anim fx, Color c, double dur) {
    A.on = true; A.fx = fx; A.col = c; A.dur = dur;
    A.base = scr.style;
    A.start = A.next = now();
}
static double budget;                              // seconds animation may still add
static void anim_finish(void) {                    // the original line, over the last frame
    if (!A.on) return;
    A.on = false;
    budget -= now() - A.start;                     // what it really took, not what was planned
    put("\r\033[0m", 5);
    put(A.base.s, (size_t)A.base.n);
    put(A.raw, (size_t)A.raw_n);
    track(A.raw, (size_t)A.raw_n);
}

// Output waits here while the line before it is still being animated.
static uint8_t queue[131072];
static size_t q_pos, q_len, q_plain;               // from q_plain on: don't animate
#define BUDGET .8                                  // most seconds animation may add per command
static double budget_t;
static int screen_cols = 80;

static void emit(const uint8_t *b, size_t n) { put(b, n); track(b, n); hear_output(b, n); }

static void flush_output(void) {
    anim_finish();
    if (q_len > q_pos) emit(queue + q_pos, q_len - q_pos);
    q_pos = q_len = q_plain = 0;
}

static void pump(void) {
    while (!A.on && q_pos < q_len) {
        uint8_t *b = queue + q_pos;
        if (q_pos >= q_plain) { flush_output(); return; }
        size_t left = q_plain - q_pos;
        uint8_t *nl = memchr(b, '\n', left);
        size_t n = nl ? (size_t)(nl - b) + 1 : left;
        if (nl && scr.at_start && scr.st == GROUND && !scr.style.lost && anim_now() != A_OFF
            && budget > .012 && parse_line(b, (int)(n > LINE_MAX_BYTES ? 0 : n), screen_cols)) {
            int lines = 0;
            for (size_t i = 0; i < left; i++) lines += b[i] == '\n';
            double dur = fmin(fmin(fmax(A.chars * .007, .09), .32), budget / lines);
            if (dur > .012) {
                q_pos += n;
                hear_output(b, n);                 // sound and motion start together
                anim_start(anim_now(), color_now(), dur);
                return;
            }
            budget = 0;                            // a flood: get out of the way
            flush_output();
            return;
        }
        emit(b, n);
        q_pos += n;
    }
    if (!A.on) q_pos = q_len = q_plain = 0;
}

// Seconds until the next frame, or -1 when nothing is moving.
static double anim_tick(void) {
    while (A.on) {
        double t = now();
        if (t < A.next) return A.next - t;
        double u = (t - A.start) / A.dur;
        if (u < 1) { draw_frame(u); A.next = fmin(t + .016, A.start + A.dur); continue; }
        anim_finish();
        pump();
    }
    return -1;
}

static void show_output(int master, const uint8_t *b, size_t n) {
    double t = now();
    if (t - budget_t > .05) budget = fmin(BUDGET, budget + (t - budget_t) * .15);   // slow drip, but not in a flood
    budget_t = t;
    struct termios tio;
    // Line editors and interactive apps turn canonical mode off: leave them be.
    bool ok = anim_now() != A_OFF && !out.alt && budget > .012 && !tcgetattr(master, &tio)
              && (tio.c_lflag & ICANON);
    if (q_len + n > sizeof queue || q_len - q_pos > 32768) flush_output();
    if (!A.on && !ok) { emit(b, n); return; }
    bool was_ok = q_plain == q_len;
    memcpy(queue + q_len, b, n);
    q_len += n;
    if (ok && was_ok) q_plain = q_len;
    pump();
}

static int demo(void) {
    static const struct { Anim a; Color c; const char *text; } show[] = {
        { A_SCAN, C_CYAN, "scan     Long range sensors online. Sweeping sector seven." },
        { A_TYPE, C_AMBER, "type     REACTOR 2 NOMINAL -- COOLANT PRESSURE 98.2 KPA" },
        { A_DECRYPT, C_GREEN, "decrypt  Incoming transmission. Origin: unknown. Decoding..." },
        { A_GLITCH, C_RED, "glitch   Warning: hull integrity compromised on deck nine" },
        { A_FADE, C_VIOLET, "fade     Drifting past the edge of the charted systems." },
        { A_DECRYPT, C_BLUE, "         Try: blipterm anim NAME, blipterm color NAME" } };
    struct winsize ws;
    int cols = ioctl(1, TIOCGWINSZ, &ws) || !ws.ws_col ? 80 : ws.ws_col;
    for (size_t i = 0; i < sizeof show / sizeof *show; i++) {
        char line[256];
        int n = snprintf(line, sizeof line, "%s\r\n", show[i].text);
        if (!isatty(1) || !parse_line((uint8_t *)line, n, cols)) { put(line, (size_t)n); continue; }
        anim_start(show[i].a, show[i].c, 1.1);
        while (A.on) { anim_tick(); usleep(4000); }
        usleep(250000);
    }
    return 0;
}

// ---------------------------------------------------------------- Settings
// ~/.config/blipterm holds "name value" lines, written by the blipterm commands.

typedef struct { int theme; double volume, fade; int anim, color; } Settings;   // -1 = not set

#define NOT_SET { -1, -1, -1, -1, -1 }

static float volume_gain(double v) {
    v = !(v > 0) ? 0 : v > 100 ? 100 : v;
    return fminf((float)(v / 100 * v / 100 * 1.6), .95f);
}

static bool config_path(char *p, size_t n, const char *suffix) {
    const char *home = getenv("HOME");
    return home && *home && snprintf(p, n, "%s/.config/blipterm%s", home, suffix) < (int)n;
}

static Settings load_settings(void) {
    Settings s = NOT_SET;
    char path[1024], line[128], k[32], v[32];
    FILE *f = config_path(path, sizeof path, "") ? fopen(path, "r") : NULL;
    if (!f) return s;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%31s %31s", k, v) != 2) continue;
        if (!strcmp(k, "theme")) s.theme = find_theme(v);
        else if (!strcmp(k, "volume")) s.volume = atof(v);
        else if (!strcmp(k, "fade")) s.fade = atof(v);
        else if (!strcmp(k, "anim")) s.anim = find_name(v, anim_name, A_COUNT);
        else if (!strcmp(k, "color")) s.color = find_name(v, color_name, C_COUNT);
    }
    fclose(f);
    return s;
}

static bool save_settings(Settings s) {
    char path[1024], tmp[1024], dir[1024];
    if (!config_path(path, sizeof path, "") || !config_path(tmp, sizeof tmp, ".tmp")) return false;
    snprintf(dir, sizeof dir, "%s/.config", getenv("HOME"));
    mkdir(dir, 0755);
    FILE *f = fopen(tmp, "w");
    if (!f) return false;
    if (s.theme >= 0) fprintf(f, "theme %s\n", theme_name[s.theme]);
    if (s.volume >= 0) fprintf(f, "volume %g\n", s.volume);
    if (s.fade >= 0) fprintf(f, "fade %g\n", s.fade);
    if (s.anim >= 0) fprintf(f, "anim %s\n", anim_name[s.anim]);
    if (s.color >= 0) fprintf(f, "color %s\n", color_name[s.color]);
    return !fclose(f) && !rename(tmp, path);
}

static void apply_settings(Settings s) {
    if (s.theme >= 0) theme = (Theme)s.theme;
    if (s.volume >= 0) atomic_store(&volume_now, volume_gain(s.volume));
    if (s.fade >= 0) fade_after = s.fade;
    if (s.anim >= 0) anim = (Anim)s.anim;
    if (s.color >= 0) color = (Color)s.color;
}

static bool parse_number(const char *a, double lo, double hi, double *out) {
    char *end;
    double v = strtod(a, &end);
    if (end == a || *end || !(v >= lo && v <= hi)) return false;
    *out = v;
    return true;
}
static bool parse_fade(const char *a, double *out) {
    if (!strcmp(a, "on")) { *out = 5; return true; }
    if (!strcmp(a, "off")) { *out = 0; return true; }
    return parse_number(a, 0, 86400, out);
}

// blipterm theme|anim|color|volume|fade [value]
static int settings_command(const char *what, const char *val) {
    Settings s = load_settings();
    bool bad = false;
    char msg[128];
    int *pick = NULL, count = 0, cur = 0;
    const char *const *names = NULL, *const *about = NULL;
    if (!strcmp(what, "theme")) { pick = &s.theme; names = theme_name; about = theme_about; count = T_COUNT; }
    if (!strcmp(what, "anim"))  { pick = &s.anim;  names = anim_name;  about = anim_about;  count = A_COUNT; }
    if (!strcmp(what, "color")) { pick = &s.color; names = color_name; count = C_COUNT; }
    if (pick) {
        cur = *pick >= 0 ? *pick : 0;
        if (!val) {
            for (int i = 0; i < count; i++)
                printf("%c %-8s %s\n", i == cur ? '*' : ' ', names[i],
                       about ? about[i] : i == C_AUTO ? "match the sound theme" : "");
            printf("\nSwitch with: blipterm %s NAME   (or: blipterm %s next)\n", what, what);
            return 0;
        }
        *pick = !strcmp(val, "next") ? (cur + 1) % count : find_name(val, names, count);
        bad = *pick < 0;
        if (!bad) snprintf(msg, sizeof msg, "%s: %s", what, names[*pick]);
    } else if (!strcmp(what, "volume")) {
        if (!val) { s.volume >= 0 ? printf("volume: %g\n", s.volume) : printf("volume: default\n"); return 0; }
        bad = !parse_number(val, 0, 100, &s.volume);
        if (!bad) snprintf(msg, sizeof msg, "volume: %g", s.volume);
    } else {
        double f = s.fade >= 0 ? s.fade : fade_after;
        if (val) { bad = !parse_fade(val, &s.fade); f = s.fade; }
        if (!bad && f > 0) snprintf(msg, sizeof msg, "fade: after %g seconds, chime when finished", f);
        else if (!bad) snprintf(msg, sizeof msg, "fade: off");
        if (!val) { puts(msg); return 0; }
    }
    if (bad) { fprintf(stderr, "blipterm: '%s' isn't a valid %s (see blipterm --help)\n", val, what); return 2; }
    if (!save_settings(s)) { fprintf(stderr, "blipterm: couldn't save ~/.config/blipterm\n"); return 1; }
    // Versions before this one would be killed by SIGUSR2, so check for the marker.
    const char *p = getenv("BLIPTERM_PID"), *live = getenv("BLIPTERM_LIVE");
    int pid = p ? atoi(p) : 0, level = live ? atoi(live) : 0;
    bool visual = !strcmp(what, "anim") || !strcmp(what, "color");
    if (pid > 1 && level >= (visual ? 2 : 1)) {
        kill(pid, SIGUSR2);
        usleep(60000);              // so the confirmation below shows off the change
        puts(msg);
    } else {
        puts(msg);
        puts("Saved. Open a new terminal window to use it.");
    }
    return 0;
}

// ---------------------------------------------------------------- Terminal wrapper

static int sig_pipe[2];
static struct termios saved_tio;

static void on_signal(int s) {
    int e = errno;
    uint8_t b = (uint8_t)s;
    (void)!write(sig_pipe[1], &b, 1);
    errno = e;
}

static void sync_size(int master) {
    struct winsize ws;
    if (ioctl(0, TIOCGWINSZ, &ws)) return;
    ioctl(master, TIOCSWINSZ, &ws);
    screen_cols = ws.ws_col;
}

static int run(char **cmd, bool boot) {
    struct winsize ws = { 24, 80, 0, 0 };
    if (!isatty(0) || !isatty(1) || tcgetattr(0, &saved_tio)) {
        fprintf(stderr, "blipterm: needs to run in a terminal\n");
        return 1;
    }
    const char *outer = getenv("BLIPTERM_TTY"), *here = ttyname(0);
    if (outer && here && !strcmp(outer, here)) {
        fprintf(stderr, "blipterm: already running in this terminal\n");
        return 1;
    }
    ioctl(0, TIOCGWINSZ, &ws);
    char pid_s[16];
    snprintf(pid_s, sizeof pid_s, "%d", getpid());

    int master;
    pid_t child = forkpty(&master, NULL, &saved_tio, &ws);     // before any audio setup
    if (child < 0) { perror("blipterm: forkpty"); return 1; }
    if (child == 0) {
        setenv("BLIPTERM_PID", pid_s, 1);
        setenv("BLIPTERM_LIVE", "2", 1);
        const char *tty = ttyname(0);
        if (tty) setenv("BLIPTERM_TTY", tty, 1);
        if (cmd && *cmd) {
            execvp(cmd[0], cmd);
            perror(cmd[0]);
        } else {
            const char *sh = getenv("SHELL");
            if (!sh || !*sh) sh = "/bin/zsh";
            const char *base = strrchr(sh, '/');
            char name[256];
            snprintf(name, sizeof name, "-%s", base ? base + 1 : sh);
            execl(sh, name, (char *)NULL);
            perror(sh);
        }
        _exit(127);
    }

    fcntl(master, F_SETFD, FD_CLOEXEC);
    fcntl(master, F_SETFL, fcntl(master, F_GETFL) | O_NONBLOCK);
    if (pipe(sig_pipe)) { perror("blipterm: pipe"); return 1; }
    for (int i = 0; i < 2; i++) {
        fcntl(sig_pipe[i], F_SETFL, O_NONBLOCK);
        fcntl(sig_pipe[i], F_SETFD, FD_CLOEXEC);
    }
    struct sigaction sa = { .sa_handler = on_signal, .sa_flags = SA_RESTART };
    int sigs[] = { SIGWINCH, SIGCHLD, SIGTERM, SIGHUP, SIGINT, SIGQUIT, SIGUSR1, SIGUSR2 };
    for (size_t i = 0; i < sizeof sigs / sizeof *sigs; i++) sigaction(sigs[i], &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    struct termios raw = saved_tio;
    cfmakeraw(&raw);
    tcsetattr(0, TCSANOW, &raw);
    sync_size(master);

    synth_init(&live, 0);
    audio_wake = dispatch_semaphore_create(0);
    pthread_t th;
    if (pthread_create(&th, NULL, audio_thread, NULL)) audio_wake = NULL;
    if (boot) play(S_BOOT);
    if (cmd) { op_on = true; op_start = now(); budget = BUDGET; }     // the command itself is the job

    static uint8_t inbuf[65536], buf[65536];
    size_t in_len = 0;
    int status = 0, quit_sig = 0;
    bool reaped = false, stdin_open = true;
    double reaped_at = 0;
    for (;;) {
        double frame = anim_tick();              // may queue sounds, so it goes first
        double due = chatter_tick();
        if (frame >= 0 && (due < 0 || frame < due)) due = frame;
        if (!screen_ok) { quit_sig = SIGHUP; break; }
        fd_set rf, wf;
        FD_ZERO(&rf); FD_ZERO(&wf);
        FD_SET(master, &rf);
        FD_SET(sig_pipe[0], &rf);
        if (stdin_open && !reaped && in_len < sizeof inbuf) FD_SET(0, &rf);
        if (in_len) FD_SET(master, &wf);
        double check = cmd ? -1 : op_tick(master, child);
        if (check >= 0 && (due < 0 || check < due)) due = check;
        if (reaped && !A.on) due = .05;
        struct timeval tv = { 0, (int)(fmin(due, .9) * 1e6) + 500 };
        int maxfd = master > sig_pipe[0] ? master : sig_pipe[0];
        int k = select(maxfd + 1, &rf, &wf, NULL, due >= 0 ? &tv : NULL);
        if (k < 0) { if (errno == EINTR) continue; break; }
        if (reaped && ((k == 0 && !A.on) || now() - reaped_at > 1.5)) break;       // fully drained

        if (FD_ISSET(sig_pipe[0], &rf)) {
            uint8_t s;
            while (read(sig_pipe[0], &s, 1) == 1) {
                if (s == SIGWINCH) { flush_output(); sync_size(master); }
                else if (s == SIGUSR1) atomic_store(&muted, !atomic_load(&muted));
                else if (s == SIGUSR2) {
                    Theme old = theme;
                    apply_settings(load_settings());
                    if (theme != old) play(S_BOOT);          // hear what you picked
                } else if (s == SIGCHLD) {
                    if (!reaped && waitpid(child, &status, WNOHANG) == child) { reaped = true; reaped_at = now(); in_len = 0; }
                } else quit_sig = s;
            }
            if (quit_sig) break;
        }
        if (FD_ISSET(0, &rf)) {
            ssize_t n = read(0, inbuf + in_len, sizeof inbuf - in_len);
            if (n > 0) {
                double touched = last_touch, submitted = submit_at;
                hear_input(inbuf + in_len, (size_t)n);
                in_len += (size_t)n;
                if (last_touch != touched) {     // you're typing: no waiting for effects
                    flush_output();
                    budget = submit_at != submitted ? BUDGET : 0;
                    budget_t = now();
                }
            }
            else if (n == 0 || (errno != EINTR && errno != EAGAIN)) stdin_open = false;
        }
        if (in_len) {
            ssize_t n = write(master, inbuf, in_len);
            if (n > 0) { in_len -= (size_t)n; memmove(inbuf, inbuf + n, in_len); }
            else if (n < 0 && errno != EAGAIN && errno != EINTR) in_len = 0;
        }
        if (FD_ISSET(master, &rf)) {
            ssize_t n = read(master, buf, sizeof buf);
            if (n > 0) {
                show_output(master, buf, (size_t)n);
            } else if (n == 0 || (errno != EAGAIN && errno != EINTR)) break;
        }
    }
    while (!quit_sig && screen_ok && A.on) {      // let the last lines finish (bounded by BUDGET)
        double d = anim_tick();
        if (d > 0) usleep((useconds_t)(d * 1e6));
    }
    flush_output();
    if (quit_sig) { kill(child, SIGHUP); close(master); }
    tcsetattr(0, TCSADRAIN, &saved_tio);
    if (quit_sig) return 128 + quit_sig;
    if (cmd && fade_after > 0 && unattended(now()) >= fade_after) {
        play(S_DONE);
        if (!atomic_load(&muted)) usleep(1500000);           // let the chime ring out
    }
    if (!reaped) while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
}

// ---------------------------------------------------------------- Preview file

static int render_demo(const char *path) {
    static Synth s;
    synth_init(&s, atomic_load(&volume_now));
    typedef struct { float t; Sound s; float gain; } Cue;
    static Cue q[2000];
    int n = 0;
    uint32_t seed = 77;
    float t = .1f;
#define CUE(at, snd, g) (q[n++] = (Cue){ (at), (snd), (g) })
    CUE(t, S_BOOT, 1);
    t = 2.4f;
    for (const char *c = "make tset<<<est"; *c; c++) {
        CUE(t, *c == ' ' ? S_SPACE : *c == '<' ? S_BACKSPACE : S_KEY, 1); t += .08f + .08f * rnd(&seed);
    }
    t += .12f; CUE(t, S_ENTER, 1);
    t += .12f;
    for (int i = 0; i < 170; i++) {                     // a long command, fading away
        float g = i < 60 ? 1 : (170 - i) / 110.0f;
        CUE(t, i % 5 ? S_DATA : S_LINE, g * g);
        if (i % 4 == 0) CUE(t, S_FLOOD, g * g);
        t += .017f + .02f * rnd(&seed);
    }
    t += 1.2f; CUE(t, S_DONE, 1);
    t += 1.0f;
    int total = (int)((t + 1.4f) * SR), done = 0;
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return 1; }
    uint32_t bytes = (uint32_t)total * 4, h32; uint16_t h16;
#define W32(x) (h32 = (x), fwrite(&h32, 4, 1, f))
#define W16(x) (h16 = (x), fwrite(&h16, 2, 1, f))
    fwrite("RIFF", 4, 1, f); W32(36 + bytes); fwrite("WAVEfmt ", 8, 1, f); W32(16); W16(1); W16(2);
    W32((uint32_t)SR); W32((uint32_t)SR * 4); W16(4); W16(16); fwrite("data", 4, 1, f); W32(bytes);
    for (int i = 0; done < total; ) {
        while (i < n && q[i].t * SR <= done) { trigger(&s, q[i].s, theme, q[i].gain); i++; }
        float L[64], R[64];
        int m = total - done < 64 ? total - done : 64;
        synth_render(&s, L, R, m);
        for (int j = 0; j < m; j++) {
            int16_t p[2] = { (int16_t)(L[j] * 32767), (int16_t)(R[j] * 32767) };
            fwrite(p, 4, 1, f);
        }
        done += m;
    }
    return fclose(f) ? 1 : 0;
}

// For ~/.zshrc or ~/.bashrc. Skips editors, tmux, SSH and one-off commands.
static int print_init(const char *shell) {
    bool zsh = shell && !strcmp(shell, "zsh");
    if (!zsh && (!shell || strcmp(shell, "bash"))) {
        fprintf(stderr, "usage: blipterm init zsh|bash\n");
        return 2;
    }
    printf("if [[ $- == *i* && -t 0 && -t 1 && -z \"$%s\" && -z \"$BLIPTERM_PID\" && -z \"$BLIPTERM_OFF\" \\\n"
           "      && -z \"$TMUX\" && -z \"$SSH_TTY\" && \"$TERM_PROGRAM\" != vscode && -z \"$TERMINAL_EMULATOR\" ]]; then\n"
           "  exec blipterm\n"
           "fi\n", zsh ? "ZSH_EXECUTION_STRING" : "BASH_EXECUTION_STRING");
    return 0;
}

static const char usage[] =
    "blipterm " VERSION " - sci-fi sounds and text animations for your terminal\n\n"
    "  blipterm [options] [-- command]   start your shell (or a command) with sound\n\n"
    "Settings (remembered; they change the current window right away):\n"
    "  blipterm theme [NAME|next]        list or switch sound sets\n"
    "  blipterm anim [NAME|next]         list or switch text animations (off = none)\n"
    "  blipterm color [NAME|next]        list or switch animation colors\n"
    "  blipterm volume [0-100]           loudness (default 55)\n"
    "  blipterm fade [on|off|SECONDS]    fade out during long commands, chime when\n"
    "                                    they finish (default: after 5 seconds)\n"
    "  blipterm toggle                   mute / unmute this window\n"
    "  blipterm demo                     show every animation\n"
    "  blipterm init zsh|bash            print the code that starts blipterm in new windows\n\n"
    "Options for one session:\n"
    "      --theme NAME     -v, --volume 0-100     --fade on|off|SECONDS\n"
    "      --anim NAME      --color NAME\n"
    "      --no-keys        no typing sounds\n"
    "      --no-output      no sounds for text appearing\n"
    "      --no-boot        skip the power-up sound\n"
    "      --mute           start muted\n"
    "      --render FILE    write a demo of the sounds to a .wav file\n"
    "      --debug FILE     log which sounds fire (never what you type)\n"
    "      --version\n";

int main(int argc, char **argv) {
    setlocale(LC_CTYPE, "UTF-8");                 // for character widths
    if (argc > 1) {
        const char *a = argv[1];
        if (!strcmp(a, "theme") || !strcmp(a, "volume") || !strcmp(a, "fade")
            || !strcmp(a, "anim") || !strcmp(a, "color"))
            return settings_command(a, argc > 2 ? argv[2] : NULL);
        if (!strcmp(a, "demo")) return demo();
        if (!strcmp(a, "init")) return print_init(argc > 2 ? argv[2] : NULL);
        if (!strcmp(a, "--version")) { puts("blipterm " VERSION); return 0; }
        if (!strcmp(a, "toggle")) {
            const char *p = getenv("BLIPTERM_PID");
            int pid = p ? atoi(p) : 0;
            if (pid <= 1 || kill(pid, SIGUSR1)) { fprintf(stderr, "blipterm: not running in this shell\n"); return 1; }
            return 0;
        }
    }
    const char *ev = getenv("BLIPTERM_VOLUME"), *render = NULL;
    atomic_store(&volume_now, volume_gain(ev ? atof(ev) : 55));
    apply_settings(load_settings());
    bool boot = true;
    char **cmd = NULL;
    for (int i = 1; i < argc; i++) {
        char *a = argv[i], *val = i + 1 < argc ? argv[i + 1] : NULL;
        Settings one = NOT_SET;
        if (!strcmp(a, "--")) { if (val) cmd = argv + i + 1; break; }
        else if (!strcmp(a, "--no-keys")) keys_on = false;
        else if (!strcmp(a, "--no-output")) output_on = false;
        else if (!strcmp(a, "--no-boot")) boot = false;
        else if (!strcmp(a, "--mute")) atomic_store(&muted, true);
        else if ((!strcmp(a, "-v") || !strcmp(a, "--volume")) && val && parse_number(val, 0, 100, &one.volume)) { apply_settings(one); i++; }
        else if (!strcmp(a, "--theme") && val && (one.theme = find_theme(val)) >= 0) { apply_settings(one); i++; }
        else if (!strcmp(a, "--anim") && val && (one.anim = find_name(val, anim_name, A_COUNT)) >= 0) { apply_settings(one); i++; }
        else if (!strcmp(a, "--color") && val && (one.color = find_name(val, color_name, C_COUNT)) >= 0) { apply_settings(one); i++; }
        else if (!strcmp(a, "--fade") && val && parse_fade(val, &one.fade)) { apply_settings(one); i++; }
        else if (!strcmp(a, "--render") && val) { render = val; i++; }
        else if (!strcmp(a, "--debug") && val) {
            debug_log = fopen(val, "w");
            if (debug_log) { setvbuf(debug_log, NULL, _IOLBF, 0); fcntl(fileno(debug_log), F_SETFD, FD_CLOEXEC); }
            i++;
        } else {
            bool help = !strcmp(a, "-h") || !strcmp(a, "--help");
            fputs(usage, help ? stdout : stderr);
            return help ? 0 : 2;
        }
    }
    return render ? render_demo(render) : run(cmd, boot);
}
