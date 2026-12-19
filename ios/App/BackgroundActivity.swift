import Foundation
#if os(iOS)
import BackgroundTasks
import UIKit
import UserNotifications
#endif

/// Keeps a user-started download or extraction alive after the app leaves the foreground.
/// Uses `UIApplication.beginBackgroundTask` on iOS 15+ and optionally registers a
/// `BGContinuedProcessingTask` on iOS 26+.
final class BackgroundActivity: @unchecked Sendable {
    enum Outcome: Sendable {
        case succeeded
        case failed(String)
        case paused
    }

    static let taskPrefix = "io.github.elfhub.download."

    private let title: String
    private let onExpire: @Sendable () -> Void
    private let lock = NSLock()
    private var ended = false
    private var didExpire = false
    private var resumable = false
    private var fraction: Double?
    private var detail = ""
    private var lastPush = Date.distantPast
#if os(iOS)
    private var legacyTask = UIBackgroundTaskIdentifier.invalid
    private var continuedTask: AnyObject?
#endif

    /// Set once the system reclaimed background execution time.
    var expired: Bool {
        lock.lock()
        defer { lock.unlock() }
        return didExpire
    }

    /// True when expiration came from the legacy background grace period ending cleanly.
    var autoResumes: Bool {
        lock.lock()
        defer { lock.unlock() }
        return didExpire && resumable
    }

    @MainActor
    static var appActive: Bool {
#if os(iOS)
        UIApplication.shared.applicationState == .active
#else
        true
#endif
    }

    init(title: String, onExpire: @escaping @Sendable () -> Void) {
        self.title = title
        self.onExpire = onExpire
#if os(iOS)
        Task { @MainActor [weak self] in
            self?.beginOnMain()
        }
#endif
    }

    func update(fraction: Double?, detail: String) {
        lock.lock()
        if let fraction {
            self.fraction = min(1.0, max(0.0, fraction))
        }
        self.detail = detail.split(separator: "\n").first.map(String.init) ?? ""
        let now = Date()
        let shouldPush = !ended && now.timeIntervalSince(lastPush) >= 0.5
        if shouldPush {
            lastPush = now
        }
        lock.unlock()
#if os(iOS)
        if shouldPush {
            Task { @MainActor [weak self] in
                self?.pushProgressOnMain()
            }
        }
#endif
    }

    func end(_ outcome: Outcome) {
        lock.lock()
        guard !ended else {
            lock.unlock()
            return
        }
        ended = true
        lock.unlock()
#if os(iOS)
        Task { @MainActor [weak self] in
            self?.finishOnMain(outcome)
        }
#endif
    }

    private func expire(resumable: Bool) {
        lock.lock()
        guard !ended && !didExpire else {
            lock.unlock()
            return
        }
        didExpire = true
        self.resumable = resumable
        lock.unlock()
        onExpire()
    }

#if os(iOS)
    @MainActor
    private func beginOnMain() {
        lock.lock()
        let alreadyEnded = ended
        lock.unlock()
        guard !alreadyEnded else { return }

        let taskID = UIApplication.shared.beginBackgroundTask(withName: title) { [weak self] in
            guard let self else { return }
            self.lock.lock()
            let hasContinued = self.continuedTask != nil
            self.lock.unlock()
            if !hasContinued {
                self.expire(resumable: true)
            }
            Task { @MainActor [weak self] in
                self?.endLegacyTaskOnMain()
            }
        }

        lock.lock()
        if ended {
            lock.unlock()
            if taskID != .invalid {
                UIApplication.shared.endBackgroundTask(taskID)
            }
            return
        }
        legacyTask = taskID
        lock.unlock()

#if compiler(>=6.2)
        if #available(iOS 26.0, *) {
            submitContinuedTask()
        }
#endif
        UNUserNotificationCenter.current().requestAuthorization(options: [.alert, .sound]) { _, _ in }
    }

#if compiler(>=6.2)
    @available(iOS 26.0, *)
    private func submitContinuedTask() {
        let identifier = Self.taskPrefix + UUID().uuidString
        let registered = BGTaskScheduler.shared.register(forTaskWithIdentifier: identifier, using: .main) { [weak self] task in
            guard let task = task as? BGContinuedProcessingTask, let self else {
                task.setTaskCompleted(success: false)
                return
            }
            self.attach(task)
        }
        guard registered else { return }
        let request = BGContinuedProcessingTaskRequest(
            identifier: identifier,
            title: title,
            subtitle: hubText("bg.download_preparing")
        )
        request.strategy = .fail
        try? BGTaskScheduler.shared.submit(request)
    }

    @available(iOS 26.0, *)
    private func attach(_ task: BGContinuedProcessingTask) {
        lock.lock()
        if ended {
            let didExpire = self.didExpire
            lock.unlock()
            task.setTaskCompleted(success: !didExpire)
            return
        }
        task.progress.totalUnitCount = 1000
        task.expirationHandler = { [weak self] in
            self?.expire(resumable: false)
        }
        continuedTask = task
        lock.unlock()
        Task { @MainActor [weak self] in
            self?.pushProgressOnMain()
        }
    }
#endif

    @MainActor
    private func pushProgressOnMain() {
#if compiler(>=6.2)
        guard #available(iOS 26.0, *) else { return }
        lock.lock()
        let task = continuedTask as? BGContinuedProcessingTask
        let fraction = self.fraction
        let detail = self.detail
        let finished = self.ended
        lock.unlock()
        guard !finished, let task else { return }
        if let fraction {
            task.progress.completedUnitCount = Int64(fraction * 1000)
        }
        task.updateTitle(title, subtitle: detail)
#endif
    }

    @MainActor
    private func finishOnMain(_ outcome: Outcome) {
        lock.lock()
        let continued = continuedTask
        continuedTask = nil
        lock.unlock()
#if compiler(>=6.2)
        if #available(iOS 26.0, *), let task = continued as? BGContinuedProcessingTask {
            if case .succeeded = outcome {
                task.progress.completedUnitCount = task.progress.totalUnitCount
                task.setTaskCompleted(success: true)
            } else {
                task.setTaskCompleted(success: false)
            }
        }
#else
        _ = continued
#endif
        if UIApplication.shared.applicationState != .active {
            notify(outcome)
        }
        endLegacyTaskOnMain()
    }

    @MainActor
    private func endLegacyTaskOnMain() {
        lock.lock()
        let taskID = legacyTask
        legacyTask = .invalid
        lock.unlock()
        guard taskID != .invalid else { return }
        UIApplication.shared.endBackgroundTask(taskID)
    }

    private func notify(_ outcome: Outcome) {
        let content = UNMutableNotificationContent()
        switch outcome {
        case .succeeded:
            content.title = hubText("bg.download_done")
            content.body = title
        case .failed(let message):
            content.title = hubText("bg.download_failed")
            content.body = "\(title)\n\(message)"
        case .paused:
            content.title = hubText("bg.download_paused")
            content.body = hubText("bg.download_paused_body", title)
        }
        content.sound = .default
        let request = UNNotificationRequest(
            identifier: Self.taskPrefix + "result",
            content: content,
            trigger: nil
        )
        UNUserNotificationCenter.current().add(request)
    }
#endif
}
