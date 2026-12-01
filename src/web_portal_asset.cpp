// The portal page built into the firmware (ADR 0006). Firmware only: the
// header is generated into the build directory by portal/embed_portal.py
// (PlatformIO pre-script) from the committed portal/build/index.html.

#include "web_portal.h"

#include "web_portal_gz.h"  // WEB_PORTAL_GZ_DATA, _GZ_LEN, _HTML_LEN, _HTML_SHA256

static const web_portal_asset_t kAsset = {
    WEB_PORTAL_GZ_DATA,
    WEB_PORTAL_GZ_LEN,
    WEB_PORTAL_HTML_LEN,
    WEB_PORTAL_HTML_SHA256,
};

const web_portal_asset_t* web_portal_asset(void) { return &kAsset; }
