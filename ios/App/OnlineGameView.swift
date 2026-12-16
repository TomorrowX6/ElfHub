import SwiftUI

struct OnlineDisclaimerSheet: View {
    let onAgree: () -> Void
    @Environment(\.dismiss) private var dismiss

    private var terms: OnlineTerms {
        OnlineTerms.load()
    }

    var body: some View {
        NavigationView {
            ScrollView {
                VStack(alignment: .leading, spacing: 16) {
                    Text(terms.msg)
                        .font(.footnote)
                        .foregroundColor(HubTheme.primaryText)
                        .frame(maxWidth: .infinity, alignment: .leading)
                }
                .padding()
            }
            .background(HubTheme.background.ignoresSafeArea())
            .navigationTitle(terms.title)
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button(hubText("common.cancel")) { dismiss() }
                }
                ToolbarItem(placement: .confirmationAction) {
                    Button(terms.agree) {
                        onAgree()
                        dismiss()
                    }
                    .font(.headline)
                }
            }
        }
        .navigationViewStyle(.stack)
    }
}

struct OnlineInstallCard: View {
    let entry: ElfCatalogEntry
    @ObservedObject var onlineCatalog: OnlineCatalogStore
    let onInstalled: () -> Void

    private var isActiveGame: Bool {
        onlineCatalog.activeGameID == entry.id
    }

    private var catalogItem: OnlineCatalogItem? {
        onlineCatalog.item(for: entry.id)
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                Label(hubText("online.install_title"), systemImage: "icloud.and.arrow.down")
                    .font(.headline)
                Spacer()
                if let sz = catalogItem?.baseBytes, sz > 0 {
                    Text(HubPaths.formatBytes(sz))
                        .font(.caption.bold())
                        .padding(.horizontal, 8)
                        .padding(.vertical, 4)
                        .background(HubTheme.primaryChipBackground, in: Capsule())
                        .foregroundColor(HubTheme.primaryChip)
                }
            }

            if isActiveGame {
                activeProgressView
            } else {
                Button {
                    onlineCatalog.startInstall(gameID: entry.id, onCompleted: onInstalled)
                } label: {
                    Text(hubText("online.download_and_install"))
                        .font(.headline)
                        .foregroundColor(HubTheme.onPrimary)
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 12)
                        .background(HubTheme.primary, in: RoundedRectangle(cornerRadius: 12))
                }
                .disabled(onlineCatalog.activeGameID != nil)
            }
        }
        .hubCard()
    }

    @ViewBuilder
    private var activeProgressView: some View {
        switch onlineCatalog.phase {
        case .fetchingManifest:
            HStack(spacing: 10) {
                ProgressView()
                Text(hubText("online.fetching_manifest")).font(.subheadline)
            }
        case .downloading(let idx, let count, let file, let done, let total, let speed):
            VStack(alignment: .leading, spacing: 8) {
                ProgressView(value: total > 0 ? Double(done) / Double(total) : 0)
                Text("\(idx)/\(count) · \(file)")
                    .font(.caption)
                    .lineLimit(1)
                HStack {
                    Text("\(HubPaths.formatBytes(done)) / \(HubPaths.formatBytes(total))")
                    Spacer()
                    Text("\(HubPaths.formatBytes(speed))/s")
                }
                .font(.caption2)
                .foregroundColor(HubTheme.secondary)

                HStack(spacing: 12) {
                    Button(hubText("online.pause")) {
                        onlineCatalog.pauseInstall()
                    }
                    .buttonStyle(.bordered)
                    Button(hubText("common.cancel"), role: .destructive) {
                        onlineCatalog.cancelInstall()
                    }
                    .buttonStyle(.bordered)
                }
            }
        case .verifying(let file):
            HStack(spacing: 10) {
                ProgressView()
                Text(hubText("online.verifying", file)).font(.subheadline)
            }
        case .extracting(let file, let done, let total):
            VStack(alignment: .leading, spacing: 8) {
                ProgressView(value: total > 0 ? min(1.0, Double(done) / Double(total)) : 0)
                Text(hubText("online.extracting", file))
                    .font(.caption)
                    .lineLimit(1)
            }
        case .paused(let done, let total):
            VStack(alignment: .leading, spacing: 8) {
                if total > 0 {
                    ProgressView(value: Double(done) / Double(total))
                }
                Text(hubText("online.paused"))
                    .font(.subheadline)
                    .foregroundColor(HubTheme.warning)
                HStack(spacing: 12) {
                    Button(hubText("online.resume")) {
                        onlineCatalog.startInstall(gameID: entry.id, onCompleted: onInstalled)
                    }
                    .buttonStyle(.borderedProminent)
                    Button(hubText("common.cancel"), role: .destructive) {
                        onlineCatalog.cancelInstall()
                    }
                    .buttonStyle(.bordered)
                }
            }
        case .completed:
            Label(hubText("online.completed"), systemImage: "checkmark.circle.fill")
                .foregroundColor(HubTheme.success)
        case .failed(let msg):
            VStack(alignment: .leading, spacing: 8) {
                Text(msg).font(.footnote).foregroundColor(HubTheme.danger)
                HStack(spacing: 12) {
                    Button(hubText("online.retry")) {
                        onlineCatalog.startInstall(gameID: entry.id, onCompleted: onInstalled)
                    }
                    .buttonStyle(.borderedProminent)
                    Button(hubText("common.cancel"), role: .destructive) {
                        onlineCatalog.cancelInstall()
                    }
                    .buttonStyle(.bordered)
                }
            }
        case .idle:
            EmptyView()
        }
    }
}
