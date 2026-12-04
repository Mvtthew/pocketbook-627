/* platform.c: device power and network helpers (InkView). UI thread only.
 * Call order follows spike/spike.c, which ran on the PB627. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

#include <inkview.h>

#include "log.h"
#include "platform.h"
#include "shared.h"   /* mono_now */

#define NET_CONNECT_MIN_GAP 30.0   /* seconds */

static int saved_sleepmode = -1;
static int awake;            /* plat_awake_begin ran, plat_awake_end not yet */
static int atexit_done;

static int ping_resolved;
static int (*netmgr_ping)(void);   /* real signature unknown; no args */

static int connect_resolved;
static int (*net_connect_silent)(const char *);
static double last_connect = -1e9;

static int disconnect_resolved;
static int (*net_disconnect)(void);

static void awake_atexit(void)
{
    plat_awake_end();   /* no-op if EVT_EXIT already restored the settings */
}

void plat_awake_begin(void)
{
    if (!atexit_done) {
        atexit_done = 1;
        atexit(awake_atexit);   /* covers exit() without EVT_EXIT */
    }
    awake = 1;
    saved_sleepmode = GetSleepmode();
    iv_sleepmode(0);
    SetAutoPowerOff(0);
    LOGI("awake: sleepmode was %d, now 0; auto power-off off", saved_sleepmode);
}

void plat_awake_end(void)
{
    if (!awake)
        return;
    awake = 0;
    if (saved_sleepmode >= 0)
        iv_sleepmode(saved_sleepmode);
    SetAutoPowerOff(1);
    LOGI("awake end: sleepmode restored to %d, auto power-off on", saved_sleepmode);
}

void plat_keepalive(void)
{
    if (!ping_resolved) {
        ping_resolved = 1;
        netmgr_ping = (int (*)(void))dlsym(RTLD_DEFAULT, "NetMgrPing");
        if (netmgr_ping)
            LOGI("keepalive: NetMgrPing found");
        else
            LOGW("keepalive: NetMgrPing not exported, skipping it");
    }
    if (netmgr_ping) {
        int r = netmgr_ping();
        LOGD("keepalive: NetMgrPing=%d", r);
    }
    iv_sleepmode(0);
}

int plat_net_up(void)
{
    return (QueryNetwork() & NET_CONNECTED) != 0;
}

static int net_connect(int gated)
{
    double now = mono_now();
    if (gated && now - last_connect < NET_CONNECT_MIN_GAP) {
        LOGD("net connect: skipped, last try %.0f s ago", now - last_connect);
        return PLAT_NET_SKIPPED;
    }
    last_connect = now;

    if (!connect_resolved) {
        connect_resolved = 1;
        /* Declared in the 6.5 SDK header; looked up at run time so an older
         * libinkview without it cannot stop the app from loading. */
        net_connect_silent = (int (*)(const char *))dlsym(RTLD_DEFAULT, "NetConnectSilent");
        LOGI("net connect: using %s", net_connect_silent ? "NetConnectSilent" : "NetConnect");
    }

    int wp = WiFiPower(1);
    int rc = net_connect_silent ? net_connect_silent(NULL) : NetConnect(NULL);
    LOGI("net connect: WiFiPower(1)=%d %s(NULL)=%d QueryNetwork=0x%x (%.1f s)", wp,
         net_connect_silent ? "NetConnectSilent" : "NetConnect", rc, QueryNetwork(),
         mono_now() - now);
    return rc;
}

int plat_net_connect(void)
{
    return net_connect(1);
}

int plat_net_connect_now(void)
{
    return net_connect(0);
}

void plat_net_off(void)
{
    if (!disconnect_resolved) {
        disconnect_resolved = 1;
        net_disconnect = (int (*)(void))dlsym(RTLD_DEFAULT, "NetDisconnect");
        if (!net_disconnect)
            LOGW("net off: NetDisconnect not exported, only WiFiPower(0)");
    }
    double t0 = mono_now();
    int nd = net_disconnect ? net_disconnect() : -99;
    int wp = WiFiPower(0);
    LOGI("net off: NetDisconnect=%d WiFiPower(0)=%d QueryNetwork=0x%x (%.1f s)", nd, wp,
         QueryNetwork(), mono_now() - t0);
}

/* ---- deep idle ---------------------------------------------------------- */

void plat_deep_sleep(int ms, void (*on_timer)(void))
{
    SetHardTimer("pbm_deep", on_timer, ms);
    iv_sleepmode(1);
}

void plat_deep_wake(void (*on_timer)(void))
{
    iv_sleepmode(0);
    ClearTimer(on_timer);
}

/* ---- screen / panel ---------------------------------------------------- */

static void screen_log(const char *when)
{
    icanvas *c = GetCanvas();
    LOGI("screen %s: %dx%d orient=%d panel type=%d height=%d fb_offset=%d "
         "canvas=%dx%d scanline=%d depth=%d", when, ScreenWidth(), ScreenHeight(),
         GetOrientation(), GetPanelType(), PanelHeight(), PanelHeightFBOffset(),
         c ? c->width : -1, c ? c->height : -1, c ? c->scanline : -1, c ? c->depth : -1);
}

void plat_screen_init(void)
{
    screen_log("before");
    int h0 = ScreenHeight();
    SetPanelType(PANEL_DISABLED);
    screen_log("after");
    int off = PanelHeightFBOffset();
    if (off != 0) {
        LOGW("screen: fb_offset=%d after PANEL_DISABLED (height %d -> %d), trying iv_fullscreen()",
             off, h0, ScreenHeight());
        iv_fullscreen();
        screen_log("fullscreen");
    } else {
        LOGI("screen: fb_offset=0 after PANEL_DISABLED (height %d -> %d)", h0, ScreenHeight());
    }
}

void plat_screen_check(const char *why)
{
    int t = GetPanelType();
    if (t != PANEL_DISABLED) {
        LOGW("panel came back (%s, type=%d), disabling", why ? why : "?", t);
        SetPanelType(PANEL_DISABLED);
        screen_log("re-disabled");
    }
}

/* ---- battery ----------------------------------------------------------- */

long plat_battery_current_ua(void)
{
    FILE *f = fopen("/sys/class/power_supply/battery/current_now", "r");
    if (!f)
        return -1;
    long v = -1;
    if (fscanf(f, "%ld", &v) != 1)
        v = -1;
    fclose(f);
    return v;
}

void plat_battery(int *percent, int *charging)
{
    int p = GetBatteryPower();
    if (percent)
        *percent = (p >= 0 && p <= 100) ? p : -1;
    if (charging)
        *charging = IsCharging() != 0;
}
