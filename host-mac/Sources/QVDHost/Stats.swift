import Darwin
import Foundation
import IOKit

/// Per-display counters, reset every second into a snapshot.
final class DisplayStats {
    private let lock = NSLock()
    private var captured = 0, encoded = 0, sent = 0, dropped = 0, keyframes = 0
    private var bytes = 0
    private var encodeUsSum: UInt64 = 0
    private var latencyUsSum: UInt64 = 0, latencyCount = 0, latencyMaxUs: UInt64 = 0
    private var decodeUsSum: UInt64 = 0
    private(set) var snapshot: [String: Any] = [:]

    func onCapture() { lock.lock(); captured += 1; lock.unlock() }
    func onEncode(_ f: EncodedFrame) {
        lock.lock(); encoded += 1; encodeUsSum += f.encodeUs; if f.isKeyframe { keyframes += 1 }; lock.unlock()
    }
    func onSent(bytes n: Int) { lock.lock(); sent += 1; bytes += n; lock.unlock() }
    func onDrop() { lock.lock(); dropped += 1; lock.unlock() }
    /// Quest acknowledged a frame: end-to-end latency measured entirely on the host clock.
    func onAck(captureUs: UInt64, decodeUs: UInt32) {
        let now = Clock.nowUs()
        guard now >= captureUs else { return }
        let lat = now - captureUs
        lock.lock()
        latencyUsSum += lat; latencyCount += 1; latencyMaxUs = max(latencyMaxUs, lat); decodeUsSum += UInt64(decodeUs)
        lock.unlock()
    }

    func roll(seconds: Double) {
        lock.lock(); defer { lock.unlock() }
        snapshot = [
            "captureFps": Double(captured) / seconds,
            "encodeFps": Double(encoded) / seconds,
            "sendFps": Double(sent) / seconds,
            "encodeMs": encoded > 0 ? Double(encodeUsSum) / Double(encoded) / 1000 : 0,
            "mbps": Double(bytes) * 8 / seconds / 1_000_000,
            "dropped": dropped,
            "keyframes": keyframes,
            "latencyMs": latencyCount > 0 ? Double(latencyUsSum) / Double(latencyCount) / 1000 : NSNull(),
            "latencyMaxMs": latencyCount > 0 ? Double(latencyMaxUs) / 1000 : NSNull(),
            "decodeMs": latencyCount > 0 ? Double(decodeUsSum) / Double(latencyCount) / 1000 : NSNull(),
        ]
        captured = 0; encoded = 0; sent = 0; dropped = 0; keyframes = 0; bytes = 0
        encodeUsSum = 0; latencyUsSum = 0; latencyCount = 0; latencyMaxUs = 0; decodeUsSum = 0
    }
}

/// Host-wide CPU / GPU / process load.
final class SystemMonitor {
    private var prevTicks: [UInt32]?
    private var prevProcCPU: Double = 0
    private var prevWall = Date()

    func sample() -> [String: Any] {
        var out: [String: Any] = [:]
        out["cpuPct"] = systemCPU()
        out["processCpuPct"] = processCPU()
        if let gpu = gpuUtilization() { out["gpuPct"] = gpu }
        out["cores"] = ProcessInfo.processInfo.activeProcessorCount
        return out
    }

    private func systemCPU() -> Double {
        var info: processor_info_array_t?
        var count: mach_msg_type_number_t = 0
        var ncpu: natural_t = 0
        guard host_processor_info(mach_host_self(), PROCESSOR_CPU_LOAD_INFO, &ncpu, &info, &count) == KERN_SUCCESS,
              let info else { return 0 }
        defer { vm_deallocate(mach_task_self_, vm_address_t(bitPattern: info), vm_size_t(Int(count) * MemoryLayout<integer_t>.stride)) }
        let ticks = (0..<Int(count)).map { UInt32(bitPattern: info[$0]) }
        defer { prevTicks = ticks }
        guard let prev = prevTicks, prev.count == ticks.count else { return 0 }
        var busy: UInt64 = 0, total: UInt64 = 0
        for c in 0..<Int(ncpu) {
            let b = c * Int(CPU_STATE_MAX)
            let d = (0..<Int(CPU_STATE_MAX)).map { UInt64(ticks[b + $0] &- prev[b + $0]) }
            busy += d[Int(CPU_STATE_USER)] + d[Int(CPU_STATE_SYSTEM)] + d[Int(CPU_STATE_NICE)]
            total += d.reduce(0, +)
        }
        return total > 0 ? Double(busy) / Double(total) * 100 : 0
    }

    private func processCPU() -> Double {
        var ru = rusage()
        getrusage(RUSAGE_SELF, &ru)
        let cpu = Double(ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) + Double(ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1e6
        let now = Date()
        let wall = now.timeIntervalSince(prevWall)
        defer { prevProcCPU = cpu; prevWall = now }
        return wall > 0 && prevProcCPU > 0 ? (cpu - prevProcCPU) / wall * 100 : 0
    }

    /// "Device Utilization %" reported by the GPU driver (Apple Silicon and most Intel/AMD GPUs).
    private func gpuUtilization() -> Double? {
        var iter: io_iterator_t = 0
        guard IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOAccelerator"), &iter) == KERN_SUCCESS else { return nil }
        defer { IOObjectRelease(iter) }
        var result: Double?
        while case let entry = IOIteratorNext(iter), entry != 0 {
            defer { IOObjectRelease(entry) }
            guard let stats = IORegistryEntryCreateCFProperty(entry, "PerformanceStatistics" as CFString, kCFAllocatorDefault, 0)?
                .takeRetainedValue() as? [String: Any] else { continue }
            if let u = stats["Device Utilization %"] as? NSNumber { result = max(result ?? 0, u.doubleValue) }
        }
        return result
    }
}
