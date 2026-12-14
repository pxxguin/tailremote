import Darwin
import Foundation
import IOKit.pwr_mgt

/// Wakes sleeping displays on incoming remote connections and prevents idle display sleep while a viewer is connected.
@MainActor
enum PlatformPower {
    private static var displaySleepAssertion: IOPMAssertionID = 0
    private static var hasDisplayAssertion = false

    /// Declares local user activity to wake a dark or sleeping display immediately.
    static func wakeDisplay() {
        var id: IOPMAssertionID = 0
        let result = IOPMAssertionDeclareUserActivity(
            "TailRemote remote desktop session" as CFString,
            kIOPMUserActiveLocal,
            &id
        )
        if result == kIOReturnSuccess {
            IOPMAssertionRelease(id)
        }
    }

    /// Locks the console session, like Control-Command-Q.
    static func lockScreen() {
        typealias LockScreenImmediate = @convention(c) () -> Int32
        let login = "/System/Library/PrivateFrameworks/login.framework/Versions/Current/login"
        if let handle = dlopen(login, RTLD_LAZY), let symbol = dlsym(handle, "SACLockScreenImmediate") {
            _ = unsafeBitCast(symbol, to: LockScreenImmediate.self)()
            return
        }
        // Fallback: sleeping the display locks when a password is required immediately.
        let pmset = Process()
        pmset.executableURL = URL(fileURLWithPath: "/usr/bin/pmset")
        pmset.arguments = ["displaysleepnow"]
        try? pmset.run()
    }

    /// Holds a display-sleep prevention assertion while at least one remote viewer is active.
    static func setSessionActive(_ active: Bool) {
        if active {
            wakeDisplay()
            guard !hasDisplayAssertion else { return }
            var id: IOPMAssertionID = 0
            let result = IOPMAssertionCreateWithName(
                kIOPMAssertionTypePreventUserIdleDisplaySleep as CFString,
                IOPMAssertionLevel(kIOPMAssertionLevelOn),
                "Active TailRemote remote desktop session" as CFString,
                &id
            )
            if result == kIOReturnSuccess {
                displaySleepAssertion = id
                hasDisplayAssertion = true
            }
        } else if hasDisplayAssertion {
            IOPMAssertionRelease(displaySleepAssertion)
            displaySleepAssertion = 0
            hasDisplayAssertion = false
        }
    }
}
