import Foundation
import Network

/// Minimal HTTP server for the local dashboard: static page, JSON config API and Server-Sent Events.
final class DashboardServer {
    struct Request {
        let method: String
        let path: String
        let body: Data
    }

    private var listener: NWListener?
    private let queue = DispatchQueue(label: "qvd.dashboard")
    private var sseClients: [ObjectIdentifier: NWConnection] = [:]
    var handler: ((Request) -> (status: Int, contentType: String, body: Data))?

    func start(port: UInt16) throws {
        let params = NWParameters.tcp
        params.allowLocalEndpointReuse = true
        params.requiredLocalEndpoint = NWEndpoint.hostPort(host: "127.0.0.1", port: NWEndpoint.Port(rawValue: port)!)
        let l = try NWListener(using: params)
        l.newConnectionHandler = { [weak self] c in
            guard let self else { return }
            c.start(queue: self.queue)
            self.read(c, buffer: Data())
        }
        l.start(queue: queue)
        listener = l
        log("dashboard: http://127.0.0.1:\(port)")
    }

    /// Push one event to every open /events stream.
    func broadcast(_ obj: Any) {
        guard let json = try? JSONSerialization.data(withJSONObject: obj) else { return }
        var msg = Data("data: ".utf8)
        msg.append(json)
        msg.append(Data("\n\n".utf8))
        queue.async {
            for (id, c) in self.sseClients {
                c.send(content: msg, completion: .contentProcessed { [weak self] err in
                    if err != nil { self?.queue.async { self?.sseClients[id] = nil; c.cancel() } }
                })
            }
        }
    }

    private func read(_ c: NWConnection, buffer: Data) {
        c.receive(minimumIncompleteLength: 1, maximumLength: 65536) { [weak self] data, _, done, err in
            guard let self else { return }
            var buf = buffer
            if let data { buf.append(data) }
            if err != nil || (done && buf.isEmpty) { c.cancel(); return }
            guard let headerEnd = buf.range(of: Data("\r\n\r\n".utf8)) else {
                if buf.count > 65536 { c.cancel() } else { self.read(c, buffer: buf) }
                return
            }
            let head = String(decoding: buf[buf.startIndex..<headerEnd.lowerBound], as: UTF8.self)
            let lines = head.components(separatedBy: "\r\n")
            let parts = lines.first?.split(separator: " ") ?? []
            guard parts.count >= 2 else { c.cancel(); return }
            var contentLength = 0
            for line in lines.dropFirst() where line.lowercased().hasPrefix("content-length:") {
                contentLength = Int(line.split(separator: ":")[1].trimmingCharacters(in: .whitespaces)) ?? 0
            }
            let body = buf[headerEnd.upperBound...]
            if body.count < contentLength { self.read(c, buffer: buf); return }
            let req = Request(method: String(parts[0]), path: String(parts[1]), body: Data(body.prefix(contentLength)))
            self.respond(c, req)
        }
    }

    private func respond(_ c: NWConnection, _ req: Request) {
        if req.method == "GET" && req.path == "/events" {
            let head = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\nConnection: keep-alive\r\n\r\n"
            c.send(content: Data(head.utf8), completion: .contentProcessed { _ in })
            sseClients[ObjectIdentifier(c)] = c
            c.stateUpdateHandler = { [weak self, weak c] st in
                guard let c else { return }
                if case .cancelled = st { self?.queue.async { self?.sseClients[ObjectIdentifier(c)] = nil } }
                if case .failed = st { self?.queue.async { self?.sseClients[ObjectIdentifier(c)] = nil } }
            }
            return
        }
        let res: (status: Int, contentType: String, body: Data) = handler?(req) ?? (404, "text/plain", Data("not found".utf8))
        let reason = res.status == 200 ? "OK" : (res.status == 404 ? "Not Found" : "Error")
        var out = Data("HTTP/1.1 \(res.status) \(reason)\r\nContent-Type: \(res.contentType)\r\nContent-Length: \(res.body.count)\r\nConnection: close\r\n\r\n".utf8)
        out.append(res.body)
        c.send(content: out, completion: .contentProcessed { _ in c.cancel() })
    }
}
