import AVFoundation
import Darwin
import Foundation

private func connectAudio(_ path: String) throws -> FileHandle {
    var address = sockaddr_un()
    let pathBytes = Array(path.utf8CString)
    guard pathBytes.count <= MemoryLayout.size(ofValue: address.sun_path) else {
        throw POSIXError(.ENAMETOOLONG)
    }
    address.sun_len = UInt8(MemoryLayout<sockaddr_un>.size)
    address.sun_family = sa_family_t(AF_UNIX)
    withUnsafeMutableBytes(of: &address.sun_path) { $0.copyBytes(from: pathBytes.map(UInt8.init(bitPattern:))) }

    let socketFD = socket(AF_UNIX, SOCK_STREAM, 0)
    guard socketFD >= 0 else { throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO) }
    for _ in 0..<100 {
        let result = withUnsafePointer(to: &address) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                connect(socketFD, $0, socklen_t(MemoryLayout<sockaddr_un>.size))
            }
        }
        if result == 0 { return FileHandle(fileDescriptor: socketFD, closeOnDealloc: true) }
        if errno != ENOENT && errno != ECONNREFUSED && errno != EINTR { break }
        Thread.sleep(forTimeInterval: 0.05)
    }
    let error = POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO)
    close(socketFD)
    throw error
}

private final class Playback {
    private let format = AVAudioFormat(standardFormatWithSampleRate: 48_000, channels: 2)!
    private let engine = AVAudioEngine()
    private let player = AVAudioPlayerNode()
    private var offset: Double?
    private var lastSubmission: Double = 0
    private var queuedUntil: Double = 0

    init() throws {
        engine.attach(player)
        engine.connect(player, to: engine.mainMixerNode, format: format)
        try engine.start()
        player.play()
    }

    private func flush() {
        player.stop()
        player.play()
        queuedUntil = 0
    }

    func submit(_ packet: Data, frames: Int, headerBytes: Int) throws {
        if !engine.isRunning {
            try engine.start()
            flush()
        }
        guard frames > 0 else { flush(); return }
        let now = AVAudioTime.seconds(forHostTime: mach_absolute_time())
        let rate = format.sampleRate
        var deadline = max(now + 0.012, queuedUntil)
        if headerBytes == 24 {
            let submission = Double(packet.littleEndian(at: 8, as: UInt64.self)) / 1000
            let presentation = Double(packet.littleEndian(at: 16, as: UInt64.self)) / 1000
            let arrivalOffset = now - submission
            if let offset, submission >= lastSubmission {
                self.offset = min(arrivalOffset, offset + (submission - lastSubmission) * 0.002)
            } else {
                flush()
                offset = arrivalOffset
                deadline = now + 0.012
            }
            lastSubmission = submission
            if presentation > 0 {
                // Allow a display refresh and enough time to queue the next buffer.
                deadline = presentation + (offset ?? arrivalOffset) + 0.028
            }
        }
        let earliest = max(now + 0.003, queuedUntil)
        guard deadline <= now + 0.6, deadline + Double(frames) / rate > earliest else { return }
        let skip = max(0, Int(ceil((earliest - deadline) * rate)))
        let remaining = frames - skip
        guard remaining > 0,
              let buffer = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: AVAudioFrameCount(remaining)),
              let channels = buffer.floatChannelData else { return }
        buffer.frameLength = AVAudioFrameCount(remaining)
        packet.withUnsafeBytes { bytes in
            for frame in 0..<remaining {
                for channel in 0..<2 {
                    let index = headerBytes + (skip + frame) * 4 + channel * 2
                    let sample = Int16(littleEndian: bytes.loadUnaligned(fromByteOffset: index, as: Int16.self))
                    channels[channel][frame] = Float(sample) / 32768
                }
            }
        }
        let start = deadline + Double(skip) / rate
        player.scheduleBuffer(buffer, at: AVAudioTime(hostTime: AVAudioTime.hostTime(forSeconds: start)))
        queuedUntil = start + Double(remaining) / rate
    }
}

private extension Data {
    func littleEndian<T: FixedWidthInteger>(at offset: Int, as type: T.Type) -> T {
        withUnsafeBytes { T(littleEndian: $0.loadUnaligned(fromByteOffset: offset, as: type)) }
    }
}

private func run(_ channel: FileHandle) throws {
    let playback = try Playback()
    var bytes = [UInt8](repeating: 0, count: 8192)
    var pending = Data()
    while true {
        // Read available bytes immediately. Waiting for a full buffer can hold
        // a short audio packet past its presentation deadline.
        let count = bytes.withUnsafeMutableBytes { Darwin.read(channel.fileDescriptor, $0.baseAddress, $0.count) }
        if count == 0 { return }
        if count < 0 {
            if errno == EINTR { continue }
            throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO)
        }
        pending.append(contentsOf: bytes[..<count])
        while pending.count >= 8 {
            let magic = pending.littleEndian(at: 0, as: UInt32.self)
            let frames = Int(pending.littleEndian(at: 4, as: UInt32.self))
            guard magic == 0x314d4350 || magic == 0x324d4350, frames <= 1152 else {
                pending.removeFirst()
                continue
            }
            let headerBytes = magic == 0x324d4350 ? 24 : 8
            let packetBytes = headerBytes + frames * 4
            guard pending.count >= packetBytes else { break }
            try playback.submit(pending, frames: frames, headerBytes: headerBytes)
            pending.removeFirst(packetBytes)
        }
    }
}

guard CommandLine.arguments.count == 2 else { exit(2) }
do {
    try run(connectAudio(CommandLine.arguments[1]))
} catch {
    FileHandle.standardError.write(Data("Solin Cocoa audio: \(error.localizedDescription)\n".utf8))
    exit(1)
}
