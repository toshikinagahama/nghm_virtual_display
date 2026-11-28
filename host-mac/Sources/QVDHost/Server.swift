import Foundation
import Network

/// TCP server the Quest connects to (through `adb reverse`). One client at a time.
final class QVDServer {
    struct Message {
        let type: QVD.MsgType
        let channel: UInt8
        let payload: Data
    }

    let port: UInt16
    private var listener: NWListener?
    private var connection: NWConnection?
    private let queue = DispatchQueue(label: "qvd.server", qos: .userInteractive)

    // Bytes handed to the connection but not yet sent; used to drop frames instead of building latency.
    private let pendingLock = NSLock()
    private var _pendingBytes = 0
    var pendingBytes: Int { pendingLock.lock(); defer { pendingLock.unlock() }; return _pendingBytes }
    static let maxPendingBytes = 6 * 1024 * 1024

    var onConnect: (() -> Void)?
    var onDisconnect: (() -> Void)?
    var onMessage: ((Message) -> Void)?
    private(set) var isConnected = false

    init(port: UInt16) { self.port = port }

    func start() throws {
        let params = NWParameters.tcp
        params.allowLocalEndpointReuse = true
        if let tcp = params.defaultProtocolStack.transportProtocol as? NWProtocolTCP.Options {
            tcp.noDelay = true
        }
        // Only reachable from this machine; adb reverse forwards the Quest's connection to loopback.
        params.requiredLocalEndpoint = NWEndpoint.hostPort(host: "127.0.0.1", port: NWEndpoint.Port(rawValue: port)!)
        let l = try NWListener(using: params)
        l.newConnectionHandler = { [weak self] c in self?.accept(c) }
        l.stateUpdateHandler = { state in
            if case let .failed(err) = state { log("listener failed: \(err)") }
        }
        l.start(queue: queue)
        listener = l
        log("waiting for Quest on 127.0.0.1:\(port)  (run: adb reverse tcp:\(port) tcp:\(port))")
    }

    private func accept(_ c: NWConnection) {
        if let old = connection {
            log("replacing existing client")
            old.cancel()
        }
        connection = c
        pendingLock.lock(); _pendingBytes = 0; pendingLock.unlock()
        c.stateUpdateHandler = { [weak self, weak c] state in
            guard let self, let c, c === self.connection else { return }
            switch state {
            case .ready:
                self.isConnected = true
                log("Quest connected")
                self.onConnect?()
                self.receiveHeader(c)
            case .failed, .cancelled:
                self.isConnected = false
                self.connection = nil
                log("Quest disconnected")
                self.onDisconnect?()
            default: break
            }
        }
        c.start(queue: queue)
    }

    private func receiveHeader(_ c: NWConnection) {
        c.receive(minimumIncompleteLength: QVD.headerSize, maximumLength: QVD.headerSize) { [weak self] data, _, done, err in
            guard let self else { return }
            guard err == nil, !done, let data, data.count == QVD.headerSize else { c.cancel(); return }
            let magic = data.readLE(UInt16.self, at: 0)
            let len = Int(data.readLE(UInt32.self, at: 4))
            guard magic == QVD.magic, len <= 16 * 1024 * 1024 else {
                log("bad header from client, closing")
                c.cancel()
                return
            }
            let typeRaw = data[data.startIndex + 2]
            let channel = data[data.startIndex + 3]
            if len == 0 {
                self.dispatch(typeRaw, channel, Data())
                self.receiveHeader(c)
            } else {
                c.receive(minimumIncompleteLength: len, maximumLength: len) { [weak self] payload, _, done2, err2 in
                    guard let self else { return }
                    guard err2 == nil, let payload, payload.count == len else { c.cancel(); return }
                    self.dispatch(typeRaw, channel, payload)
                    if done2 { c.cancel() } else { self.receiveHeader(c) }
                }
            }
        }
    }

    private func dispatch(_ typeRaw: UInt8, _ channel: UInt8, _ payload: Data) {
        guard let type = QVD.MsgType(rawValue: typeRaw) else { return }  // unknown types are ignored
        if type == .ping {
            send(.pong, channel: channel, payload: payload)
            return
        }
        onMessage?(Message(type: type, channel: channel, payload: payload))
    }

    /// - Returns: false when no client is connected.
    @discardableResult
    func send(_ type: QVD.MsgType, channel: UInt8 = 0, payload: Data) -> Bool {
        guard let c = connection, isConnected else { return false }
        var msg = QVD.header(type, channel: channel, length: payload.count)
        msg.append(payload)
        let n = msg.count
        pendingLock.lock(); _pendingBytes += n; pendingLock.unlock()
        c.send(content: msg, completion: .contentProcessed { [weak self] _ in
            guard let self else { return }
            self.pendingLock.lock(); self._pendingBytes -= n; self.pendingLock.unlock()
        })
        return true
    }

    func sendJSON(_ type: QVD.MsgType, channel: UInt8 = 0, _ obj: Any) {
        guard let data = try? JSONSerialization.data(withJSONObject: obj) else { return }
        send(type, channel: channel, payload: data)
    }
}
