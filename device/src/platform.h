/* platform.h: device power and network helpers (InkView). UI thread only. */
#ifndef PBM_PLATFORM_H
#define PBM_PLATFORM_H

/* Save the current sleep mode, then turn sleep and auto power-off off. */
void plat_awake_begin(void);

/* Restore the saved sleep mode and turn auto power-off back on. Idempotent;
 * plat_awake_begin also registers it with atexit(). */
void plat_awake_end(void);

/* Call every ~30 s: NetMgrPing() if the firmware exports it (resolved once
 * with dlsym; logged once if missing), then re-assert iv_sleepmode(0). */
void plat_keepalive(void);

/* 1 if QueryNetwork() reports NET_CONNECTED, else 0. */
int plat_net_up(void);

/* WiFiPower(1), then NetConnectSilent(NULL) if libinkview exports it, else
 * NetConnect(NULL). Blocks while the firmware connects. Runs at most once
 * per 30 s. Returns the connect result (0 = ok), or PLAT_NET_SKIPPED when
 * skipped because the last attempt was less than 30 s ago. */
#define PLAT_NET_SKIPPED (-100)
int plat_net_connect(void);

/* The same without the 30 s gate (after a deep-idle wake). */
int plat_net_connect_now(void);

/* NetDisconnect() (if libinkview exports it) and WiFiPower(0); logs. */
void plat_net_off(void);

/* Deep idle: SetHardTimer(on_timer, ms), then iv_sleepmode(1) so the
 * firmware may suspend (it does only with Wi-Fi off). Clear the app's other
 * timers first: they would keep re-asserting iv_sleepmode(0). */
void plat_deep_sleep(int ms, void (*on_timer)(void));

/* End deep idle: iv_sleepmode(0) and clear the hard timer (when woken by
 * something else than it). */
void plat_deep_wake(void (*on_timer)(void));

/* Log the screen/panel values, SetPanelType(PANEL_DISABLED), log again; if a
 * framebuffer offset is left, iv_fullscreen() and log a third time. */
void plat_screen_init(void);
/* Disable the panel again if the firmware turned it back on. */
void plat_screen_check(const char *why);
/* percent 0..100 or -1 if out of range; charging 0/1. */
void plat_battery(int *percent, int *charging);

/* Battery current_now in uA (sysfs), -1 if missing or unreadable. */
long plat_battery_current_ua(void);

#endif
