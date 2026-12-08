#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum WifiFilemanState {
    WIFI_FM_OFF = 0,
    WIFI_FM_CONNECTING_STA,
    WIFI_FM_RUNNING_STA,
    WIFI_FM_RUNNING_AP,
    WIFI_FM_ERROR,
};

struct WifiFilemanStatus {
    WifiFilemanState state;
    char             modeStr[16];
    char             ssid[33];
    char             passHint[33];
    char             ipStr[20];
    char             lastAction[41];
    uint32_t         revision;
};

/* Start on-demand Wi-Fi + HTTP file manager (Core 0 only).
 * If forceAp is false and STA credentials exist in NVS ("c64wifi") or /sdcard/c64/wifi.txt,
 * attempts STA first with a 10 s timeout before falling back to SoftAP ("C64-VGA32"). */
bool wifi_fileman_start(const char * defaultDir, bool forceAp);

/* Stop HTTP server and deinitialize Wi-Fi cleanly (zero emulation overhead afterwards). */
void wifi_fileman_stop(void);

bool wifi_fileman_is_active(void);

/* Poll STA connection progress / 10 s AP fallback (call periodically while Wi-Fi screen is open). */
void wifi_fileman_poll(void);

/* Copy current status snapshot safely for OSD rendering. */
void wifi_fileman_get_status(WifiFilemanStatus * out);

#ifdef __cplusplus
}
#endif
