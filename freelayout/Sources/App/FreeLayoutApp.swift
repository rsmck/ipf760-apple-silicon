import PDFKit
import SwiftUI

/// Receives files from the agent (spooled job tickets) or from Finder (plain PDFs).
final class AppDelegate: NSObject, NSApplicationDelegate {
    let doc = LayoutDocument()

    func application(_ application: NSApplication, open urls: [URL]) {
        for url in urls { receive(url) }
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        // Pick up jobs that arrived while the app was closed.
        for job in Spool.pendingJobs() { receive(job.json) }
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }

    private func receive(_ url: URL) {
        if url.pathExtension == "json" {
            if let (pdf, job) = PrintJobs.receive(ticketURL: url) { doc.add(document: pdf, job: job) }
        } else if let pdf = PDFDocument(url: url) {
            doc.add(document: pdf, job: nil)
        }
        NSApp.activate()
    }
}

@main
struct FreeLayoutApp: App {
    @NSApplicationDelegateAdaptor(AppDelegate.self) private var delegate

    var body: some Scene {
        Window("Free Layout", id: "layout") {
            ContentView(doc: delegate.doc)
                .frame(minWidth: 800, minHeight: 600)
        }
        .commands {
            CommandGroup(replacing: .newItem) {}
        }
    }
}
