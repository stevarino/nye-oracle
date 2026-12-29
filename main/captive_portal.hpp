#pragma once

namespace oracle {

enum class UpstreamResult {
    kOnline,        // Direct internet confirmed (HTTP 204)
    kPortalAgreed,  // Captive portal detected, auto-accepted, and internet confirmed
    kPortalFailed,  // Captive portal detected but could not be auto-accepted
    kNoInternet,    // Probe failed (no DNS / unreachable / no upstream)
};

// Probes upstream internet connectivity; if a captive portal intercepts the probe,
// attempts to follow redirects, submit agreement forms / click accept links,
// and re-verifies upstream connectivity.
UpstreamResult check_and_agree_captive_portal();

} // namespace oracle
