import SwiftUI

struct ContentView: View {
    @Bindable var doc: LayoutDocument
    @Environment(\.undoManager) private var undo
    @State private var zoom = 0.25
    @State private var message: String?

    var body: some View {
        HSplitView {
            GeometryReader { geo in
                ScrollView([.horizontal, .vertical]) {
                    CanvasView(doc: doc, zoom: zoom)
                }
                .background(Color(nsColor: .underPageBackgroundColor))
                .overlay(alignment: .bottomTrailing) { zoomControl(fitWidth: geo.size.width) }
            }
            .frame(minWidth: 500)
            .focusable()
            .focusEffectDisabled()   // the focus ring drew a blue line down the canvas edge
            .onKeyPress(keys: [.leftArrow, .rightArrow, .upArrow, .downArrow]) { press in
                nudge(press.key)
                return .handled
            }
            .onDeleteCommand { doc.perform(undo, "Delete") { doc.deleteSelection() } }

            InspectorView(doc: doc)
                .frame(minWidth: 240, idealWidth: 260, maxWidth: 320)
        }
        .toolbar { toolbar }
        .alert("Free Layout", isPresented: Binding(get: { message != nil }, set: { if !$0 { message = nil } })) {
            Button("OK") { message = nil }
        } message: { Text(message ?? "") }
        .navigationTitle(doc.printer.map { "Free Layout – \($0)" } ?? "Free Layout")
    }

    private func nudge(_ key: KeyEquivalent) {
        let step = NSEvent.modifierFlags.contains(.shift) ? 10 * pointsPerMM : pointsPerMM
        let d: CGSize
        switch key {
        case .leftArrow: d = CGSize(width: -step, height: 0)
        case .rightArrow: d = CGSize(width: step, height: 0)
        case .upArrow: d = CGSize(width: 0, height: -step)
        default: d = CGSize(width: 0, height: step)
        }
        doc.perform(undo, "Move") { doc.move(by: d) }
    }

    /// Zoom lives on the canvas, like Preview, rather than in the toolbar.
    private func zoomControl(fitWidth: Double) -> some View {
        HStack(spacing: 8) {
            Button { zoom = max(0.05, zoom / 1.25) } label: { Image(systemName: "minus.magnifyingglass") }
            Text("\(Int((zoom * 100).rounded())) %").monospacedDigit().frame(width: 48)
            Button { zoom = min(2, zoom * 1.25) } label: { Image(systemName: "plus.magnifyingglass") }
            Button("Fit Width") { zoom = max(0.05, (fitWidth - 64) / doc.canvasSize(page: 0).width) }
        }
        .buttonStyle(.borderless)
        .padding(.horizontal, 10)
        .padding(.vertical, 6)
        .background(.regularMaterial, in: Capsule())
        .padding(12)
    }

    // Three groups, so macOS keeps each set of controls in its own capsule.
    @ToolbarContentBuilder private var toolbar: some ToolbarContent {
        ToolbarItemGroup {
            Button { doc.perform(undo, "Auto Arrange") { doc.autoArrange() } } label: {
                Label("Auto Arrange", systemImage: "rectangle.3.group")
            }
        }
        ToolbarItemGroup {
            Button { doc.perform(undo, "Rotate Left") { doc.rotateSelection(clockwise: false) } } label: {
                Label("Rotate Left", systemImage: "rotate.left")
            }.disabled(doc.selection.count != 1)
            Button { doc.perform(undo, "Rotate Right") { doc.rotateSelection(clockwise: true) } } label: {
                Label("Rotate Right", systemImage: "rotate.right")
            }.disabled(doc.selection.count != 1)
            Menu {
                Button("Align Left") { doc.perform(undo, "Align") { doc.align(.left) } }
                Button("Align Centre Horizontally") { doc.perform(undo, "Align") { doc.align(.centerX) } }
                Button("Align Right") { doc.perform(undo, "Align") { doc.align(.right) } }
                Divider()
                Button("Align Top") { doc.perform(undo, "Align") { doc.align(.top) } }
                Button("Align Centre Vertically") { doc.perform(undo, "Align") { doc.align(.centerY) } }
                Button("Align Bottom") { doc.perform(undo, "Align") { doc.align(.bottom) } }
                Divider()
                Button("Bring to Front") { doc.perform(undo, "Bring to Front") { doc.bringToFront() } }
                Button("Bring Forward") { doc.perform(undo, "Bring Forward") { doc.bringForward() } }
                Button("Send Backward") { doc.perform(undo, "Send Backward") { doc.sendBackward() } }
                Button("Send to Back") { doc.perform(undo, "Send to Back") { doc.sendToBack() } }
            } label: {
                Label("Arrange", systemImage: "align.horizontal.left")
            }.disabled(doc.selection.isEmpty)
            Menu {
                Button("Select All") { doc.selectAll() }.keyboardShortcut("a")
                Button("Cut") { doc.perform(undo, "Cut") { doc.cutSelection() } }.keyboardShortcut("x").disabled(doc.selection.isEmpty)
                Button("Copy") { doc.copySelection() }.keyboardShortcut("c").disabled(doc.selection.isEmpty)
                Button("Paste") { doc.perform(undo, "Paste") { doc.paste() } }.keyboardShortcut("v").disabled(doc.clipboard.isEmpty)
            } label: {
                Label("Edit", systemImage: "doc.on.clipboard")
            }
            Button(role: .destructive) { doc.perform(undo, "Delete") { doc.deleteSelection() } } label: {
                Label("Delete", systemImage: "trash")
            }.disabled(doc.selection.isEmpty)
        }
        ToolbarItemGroup {
            Button { print() } label: { Label("Print", systemImage: "printer") }
                .disabled(doc.items.isEmpty || doc.printer == nil)
                .keyboardShortcut("p")
        }
    }

    private func print() {
        do {
            let out = try PrintJobs.submit(doc)
            message = "Sent to \(doc.printer ?? "printer"). \(out)"
        } catch {
            message = error.localizedDescription
        }
    }
}
