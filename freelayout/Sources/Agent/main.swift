import AppKit

/// FreeLayoutAgent: runs in the user's session (LaunchAgent), like Canon's iPF Preview Daemon.
/// Every 2 seconds it looks for Free Layout jobs of this user and opens them in the app,
/// which takes the files out of the spool folder.
let appURL = Bundle.main.bundleURL   // the agent lives in "iPF760 Free Layout.app/Contents/MacOS"
var handed = Set<Int>()

func poll() {
    for job in Spool.pendingJobs() where !handed.contains(job.ticket.job) {
        handed.insert(job.ticket.job)
        let config = NSWorkspace.OpenConfiguration()
        config.activates = true
        NSWorkspace.shared.open([job.json], withApplicationAt: appURL, configuration: config) { _, error in
            if let error {
                NSLog("FreeLayoutAgent: cannot open job %d: %@", job.ticket.job, error.localizedDescription)
                DispatchQueue.main.async { handed.remove(job.ticket.job) }
            }
        }
    }
}

let timer = Timer(timeInterval: 2, repeats: true) { _ in poll() }
RunLoop.main.add(timer, forMode: .default)
poll()
RunLoop.main.run()
