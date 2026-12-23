import SwiftUI

/// The roll: layout pages stacked top to bottom, objects drawn from their thumbnails.
struct CanvasView: View {
    @Bindable var doc: LayoutDocument
    var zoom: Double                       // screen points per paper point
    @Environment(\.undoManager) private var undo
    @State private var drag: CGSize = .zero
    @State private var dragging = false

    private let pageGap = 24.0

    private func pageTop(_ p: Int) -> Double {
        (0..<p).reduce(0) { $0 + doc.canvasSize(page: $1).height * zoom + pageGap }
    }

    var body: some View {
        let width = (0..<doc.pageCount).map { doc.canvasSize(page: $0).width }.max()! * zoom
        let height = pageTop(doc.pageCount) - pageGap
        ZStack(alignment: .topLeading) {
            ForEach(0..<doc.pageCount, id: \.self) { p in
                paper(p).offset(x: 0, y: pageTop(p))
            }
            ForEach(doc.items) { item in
                object(item)
            }
        }
        .frame(width: width, height: max(height, 1), alignment: .topLeading)
        .padding(32)
        .contentShape(Rectangle())
        .onTapGesture { doc.selection = [] }
    }

    private func paper(_ p: Int) -> some View {
        let size = doc.canvasSize(page: p)
        let tip = doc.tipPt * zoom
        return ZStack(alignment: .topLeading) {
            Rectangle().fill(.white).shadow(radius: 3)
            if doc.showGrid { grid(size) }
            if tip > 0 {   // leading-edge tip space: the printer leaves it blank
                Rectangle().fill(.gray.opacity(0.15))
                    .frame(width: doc.horizontal ? tip : nil, height: doc.horizontal ? nil : tip)
                    .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            }
        }
        .frame(width: size.width * zoom, height: size.height * zoom)
    }

    /// Canon GridManager: lines every `gridMM`, `gridDivisions` sub-lines, drawn only while a line is at least 8 screen
    /// points apart. The grid origin (top left) is not read from drawGrid.
    private func grid(_ size: CGSize) -> some View {
        let step = doc.gridMM * pointsPerMM * zoom
        let sub = step / Double(max(doc.gridDivisions, 1))
        return Canvas { ctx, sz in
            for (spacing, alpha) in [(sub, 0.12), (step, 0.3)] where spacing >= 8 {
                var path = Path()
                var x = 0.0
                while x <= sz.width { path.move(to: CGPoint(x: x, y: 0)); path.addLine(to: CGPoint(x: x, y: sz.height)); x += spacing }
                var y = 0.0
                while y <= sz.height { path.move(to: CGPoint(x: 0, y: y)); path.addLine(to: CGPoint(x: sz.width, y: y)); y += spacing }
                ctx.stroke(path, with: .color(.gray.opacity(alpha)), lineWidth: 0.5)
            }
        }
        .allowsHitTesting(false)
    }

    private func object(_ item: LayoutItem) -> some View {
        let selected = doc.selection.contains(item.id)
        let base = item.source.baseSize
        let r = item.rect
        let offset = selected && dragging ? drag : .zero
        return Image(nsImage: item.source.thumbnail)
            .resizable()
            .frame(width: base.width * item.scale * zoom, height: base.height * item.scale * zoom)
            .rotationEffect(.degrees(Double(item.quarterTurns) * 90))
            .frame(width: r.width * zoom, height: r.height * zoom)
            .overlay(Rectangle().stroke(selected ? Color.accentColor : .gray.opacity(0.4), lineWidth: selected ? 2 : 0.5))
            .position(x: r.midX * zoom + offset.width, y: pageTop(item.page) + r.midY * zoom + offset.height)
            .onTapGesture {
                if NSEvent.modifierFlags.contains(.shift) || NSEvent.modifierFlags.contains(.command) {
                    if selected { doc.selection.remove(item.id) } else { doc.selection.insert(item.id) }
                } else {
                    doc.selection = [item.id]
                }
            }
            .gesture(
                DragGesture(minimumDistance: 2)
                    .onChanged { g in
                        if !selected { doc.selection = [item.id] }
                        dragging = true
                        drag = g.translation
                    }
                    .onEnded { g in
                        dragging = false
                        drag = .zero
                        let d = CGSize(width: g.translation.width / zoom, height: g.translation.height / zoom)
                        doc.perform(undo, "Move") { doc.move(by: d) }
                    }
            )
    }
}
