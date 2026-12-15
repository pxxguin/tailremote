import AppKit
import Foundation
import ServiceManagement

/// Classic launchd fallbacks for builds that SMAppService cannot get approved.
///
/// Self-signed builds have no Apple Team ID, and a Mac that previously ran the official build keeps
/// a background-item record for the official team, so SMAppService reports `.requiresApproval`
/// forever. A plain LaunchAgent / LaunchDaemon plist works without that record.
enum LegacyLaunchd {
    static let loginAgentLabel = "com.pxxguin.tailremote.login"
    static let inputDaemonLabel = "com.pxxguin.tailremote.daemon"

    static var loginAgentURL: URL {
        FileManager.default.homeDirectoryForCurrentUser
            .appending(path: "Library/LaunchAgents/\(loginAgentLabel).plist")
    }

    static var inputDaemonPath: String { "/Library/LaunchDaemons/\(inputDaemonLabel).plist" }

    static var loginAgentInstalled: Bool { FileManager.default.fileExists(atPath: loginAgentURL.path) }
    static var inputDaemonInstalled: Bool { FileManager.default.fileExists(atPath: inputDaemonPath) }

    // MARK: Launch at login (per user, no admin rights)

    static func installLoginAgent() throws {
        let plist: [String: Any] = [
            "Label": loginAgentLabel,
            "ProgramArguments": ["/usr/bin/open", "-a", Bundle.main.bundlePath],
            "RunAtLoad": true,
        ]
        let data = try PropertyListSerialization.data(fromPropertyList: plist, format: .xml, options: 0)
        try FileManager.default.createDirectory(at: loginAgentURL.deletingLastPathComponent(),
                                                withIntermediateDirectories: true)
        try data.write(to: loginAgentURL, options: .atomic)
    }

    static func removeLoginAgent() throws {
        guard loginAgentInstalled else { return }
        try FileManager.default.removeItem(at: loginAgentURL)
    }

    // MARK: Lock-screen input daemon (root, asks for an administrator password)

    @MainActor
    static func installInputDaemon() throws {
        guard let executable = Bundle.main.executablePath else {
            throw PlatformError("TailRemote executable path is unavailable.")
        }
        let plist: [String: Any] = [
            "Label": inputDaemonLabel,
            "ProgramArguments": [executable, "--daemon"],
            "RunAtLoad": true,
            "KeepAlive": true,
        ]
        let data = try PropertyListSerialization.data(fromPropertyList: plist, format: .xml, options: 0)
        let staged = FileManager.default.temporaryDirectory.appending(path: "\(inputDaemonLabel).plist")
        try data.write(to: staged, options: .atomic)
        defer { try? FileManager.default.removeItem(at: staged) }
        try runAsAdministrator(
            "/usr/bin/install -o root -g wheel -m 644 \(shellQuote(staged.path)) \(shellQuote(inputDaemonPath)) && " +
            "(/bin/launchctl bootout system/\(inputDaemonLabel) 2>/dev/null; true) && " +
            "/bin/launchctl bootstrap system \(shellQuote(inputDaemonPath))"
        )
    }

    @MainActor
    static func removeInputDaemon() throws {
        guard inputDaemonInstalled else { return }
        try runAsAdministrator(
            "(/bin/launchctl bootout system/\(inputDaemonLabel) 2>/dev/null; true) && " +
            "/bin/rm -f \(shellQuote(inputDaemonPath))"
        )
    }

    private static func shellQuote(_ value: String) -> String {
        "'" + value.replacingOccurrences(of: "'", with: "'\\''") + "'"
    }

    @MainActor
    private static func runAsAdministrator(_ command: String) throws {
        let escaped = command
            .replacingOccurrences(of: "\\", with: "\\\\")
            .replacingOccurrences(of: "\"", with: "\\\"")
        let source = "do shell script \"\(escaped)\" with administrator privileges"
        var errorInfo: NSDictionary?
        guard let script = NSAppleScript(source: source) else {
            throw PlatformError("Could not prepare the administrator prompt.")
        }
        script.executeAndReturnError(&errorInfo)
        if let errorInfo {
            let message = errorInfo[NSAppleScript.errorMessage] as? String ?? "Administrator command failed."
            throw PlatformError(message)
        }
    }
}
