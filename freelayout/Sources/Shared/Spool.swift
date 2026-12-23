import Foundation

/// Hand-off folder shared by the CUPS pre-filter `ipf760freelayout`, the agent and the app.
/// The filter writes `job-<id>.pdf`, then `job-<id>.json` (written last, so its presence means the job is complete).
enum Spool {
    static let directory = URL(fileURLWithPath: ProcessInfo.processInfo.environment["IPF760_SPOOL"]
        ?? "/Library/Caches/iPF760Native/FreeLayout", isDirectory: true)

    struct Ticket: Decodable {
        let job: Int
        let user: String
        let title: String
        let printer: String
        let options: String
    }

    /// Jobs waiting for the current user, oldest first.
    static func pendingJobs(forUser user: String = NSUserName()) -> [(ticket: Ticket, pdf: URL, json: URL)] {
        let names = (try? FileManager.default.contentsOfDirectory(atPath: directory.path)) ?? []
        return names
            .filter { $0.hasPrefix("job-") && $0.hasSuffix(".json") }
            .compactMap { name -> (Ticket, URL, URL)? in
                let json = directory.appendingPathComponent(name)
                let pdf = json.deletingPathExtension().appendingPathExtension("pdf")
                guard let data = try? Data(contentsOf: json),
                      let ticket = try? JSONDecoder().decode(Ticket.self, from: data),
                      ticket.user == user,
                      FileManager.default.fileExists(atPath: pdf.path) else { return nil }
                return (ticket, pdf, json)
            }
            .sorted { $0.0.job < $1.0.job }
    }
}
