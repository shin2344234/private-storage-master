#pragma once

//
// When CrimsonModMenu.asi is loaded, the mod registers a settings page with it and
// every change writes straight through to the existing psm::Settings (and thus to
// PrivateStorageMaster.ini, which stays the source of truth). When it is not loaded,
// both functions are no-ops and the mod behaves exactly as before.
//
// Runtime detection of CrimsonModMenu.asi inside Initialize() determines whether
// the integration activates; when the host is absent both functions do nothing.

namespace psm::cmm
{
    // Call once, after Settings::Load(). Detects CrimsonModMenu.asi and registers
    void Initialize();

    // Unregisters from CMM. Safe to call at any time, also when never connected.
    void Shutdown(bool processExiting = false);
}
