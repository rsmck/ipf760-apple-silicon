import SwiftUI

/// Roll, arrangement and selection settings.
struct InspectorView: View {
    @Bindable var doc: LayoutDocument
    @Environment(\.undoManager) private var undo

    /// The PPD's CNRollWidth choices.
    private let rolls = rollWidths.map { ("\($0.key.replacingOccurrences(of: "_", with: " ")) (\(Int($0.mm.rounded())) mm)", $0.mm) }

    var body: some View {
        Form {
            Section("Printer") {
                TextField("Queue", text: Binding(get: { doc.printer ?? "" },
                                                 set: { doc.printer = $0.isEmpty ? nil : $0 }),
                          prompt: Text("set by the first job"))
                Stepper("Copies: \(doc.copies)", value: $doc.copies, in: 1...999)
            }
            Section("Roll Paper") {
                Picker("Width", selection: $doc.rollWidthMM) {
                    ForEach(rolls, id: \.1) { Text($0.0).tag($0.1) }
                    if !rolls.contains(where: { $0.1 == doc.rollWidthMM }) {
                        Text("\(doc.rollWidthMM, specifier: "%.1f") mm").tag(doc.rollWidthMM)
                    }
                }
                TextField("Width (mm)", value: $doc.rollWidthMM, format: .number.precision(.fractionLength(0...1)))
                Picker("Paper Orientation", selection: $doc.orientation) {
                    ForEach(LayoutOrientation.allCases) { Text($0.rawValue).tag($0) }
                }
                Toggle("Auto length", isOn: $doc.autoLength)
                if !doc.autoLength {
                    TextField("Length (mm)", value: $doc.lengthMM, format: .number)
                        .onSubmit { doc.lengthMM = min(max(doc.lengthMM, LayoutDocument.minLengthMM), LayoutDocument.maxLengthMM) }
                }
                Text("Length: \(doc.lengthPt(page: 0) / pointsPerMM, specifier: "%.0f") mm, \(doc.pageCount) page(s)")
                    .foregroundStyle(.secondary)
            }
            Section("Auto Arrange") {
                Picker("Order", selection: $doc.order) {
                    ForEach(ArrangeOrder.allCases) { Text($0.rawValue).tag($0) }
                }
                .disabled(doc.autoLength)
                TextField("Spacing (mm)", value: $doc.spacingMM, format: .number)
                    .onSubmit { doc.spacingMM = min(max(doc.spacingMM, 0), 100) }
                Toggle("Print object frames", isOn: $doc.printFrames)
                if doc.printFrames {
                    Picker("Frame style", selection: $doc.frameStyle) {
                        ForEach(FrameStyle.allCases) { Text($0.rawValue).tag($0) }
                    }
                }
                Toggle("Show grid", isOn: $doc.showGrid)
            }
            Section("Selection") {
                if let k = doc.selectedIndices.first {
                    let item = doc.items[k]
                    Text("\(item.size.width / pointsPerMM, specifier: "%.1f") × \(item.size.height / pointsPerMM, specifier: "%.1f") mm")
                    LabeledContent("Scale") {
                        TextField("Scale", value: Binding(
                            get: { doc.items[k].scale * 100 },
                            set: { v in doc.perform(undo, "Scale") { doc.setScale(v) } }
                        ), format: .number.precision(.fractionLength(0)))
                        .frame(width: 60)
                        Text("%")
                    }
                    Text("\(doc.selection.count) object(s) selected").foregroundStyle(.secondary)
                } else {
                    Text("Nothing selected").foregroundStyle(.secondary)
                }
            }
        }
        .formStyle(.grouped)
    }
}
