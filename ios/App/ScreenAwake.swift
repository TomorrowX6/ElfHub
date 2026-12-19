import Foundation

#if os(iOS)
import Darwin
import UIKit

/// Keeps the screen awake while a game is running.
///
/// `UIApplication.isIdleTimerDisabled` prevents the display from dimming and locking
/// during gameplay. It is always restored to `false` on game exit or app background.
enum HubScreenAwake {
    static let storageKey = "hub.keepScreenOn"

    /// Defaults to ON during gameplay.
    static var isEnabled: Bool {
        guard UserDefaults.standard.object(forKey: storageKey) != nil else { return true }
        return UserDefaults.standard.bool(forKey: storageKey)
    }

    static func setEnabled(_ enabled: Bool) {
        UserDefaults.standard.set(enabled, forKey: storageKey)
    }

    /// Applies the persisted preference when entering a game session.
    @MainActor
    static func beginGame() {
        applyEnabled(isEnabled)
    }

    /// Always restores idle timer to enabled (`isIdleTimerDisabled = false`) on game exit.
    @MainActor
    static func endGame() {
        setenv("SDL_VIDEO_ALLOW_SCREENSAVER", "1", 1)
        SDL_EnableScreenSaver()
        UIApplication.shared.isIdleTimerDisabled = false
    }

    /// Applies a live change made from the in-game menu or lifecycle restore.
    @MainActor
    static func applyEnabled(_ enabled: Bool) {
        setenv("SDL_VIDEO_ALLOW_SCREENSAVER", enabled ? "0" : "1", 1)
        if enabled {
            SDL_DisableScreenSaver()
        } else {
            SDL_EnableScreenSaver()
        }
        UIApplication.shared.isIdleTimerDisabled = enabled
    }

    /// Always allows sleep when backgrounding the app.
    @MainActor
    static func handleAppBackground() {
        UIApplication.shared.isIdleTimerDisabled = false
    }
}
#endif
