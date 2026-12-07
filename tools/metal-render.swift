import CryptoKit
import Foundation
import IOKit
import Metal

private let side = 96
private let rowBytes = side * 4
private let blitRowBytes = (rowBytes + 255) & ~255
private let requestBytes = 32
private let requestMagic = Data("SGT1".utf8)
private let replyMagic = Data("SGF1".utf8)
private let pixelFormat: MTLPixelFormat = .bgra8Unorm

private struct RendererError: LocalizedError {
    let message: String

    init(_ message: String) {
        self.message = message
    }

    var errorDescription: String? { message }
}

private let shader = """
#include <metal_stdlib>
using namespace metal;

struct Vertex {
    float4 position [[position]];
    float3 color;
};

vertex Vertex triangle_vertex(uint index [[vertex_id]],
                              constant float2 *positions [[buffer(0)]]) {
    const float3 colors[] = {float3(1, 0, 0), float3(0, 1, 0), float3(0, 0, 1)};
    return {float4(positions[index], 0, 1), colors[index]};
}

fragment float4 triangle_fragment(Vertex input [[stage_in]]) {
    return float4(input.color, 1);
}
struct QuadVertex {
    float4 position [[position]];
    float2 uv;
};

struct Quad {
    float4 rectangle;
    float4 options;
};

vertex QuadVertex quad_vertex(uint index [[vertex_id]], constant Quad &quad [[buffer(0)]]) {
    const float2 corners[] = {float2(0, 0), float2(0, 1), float2(1, 0), float2(1, 1)};
    float2 uv = corners[index];
    return {float4(quad.rectangle.xy + uv * quad.rectangle.zw, 0, 1), uv};
}

constexpr sampler nearest_sample(coord::normalized, address::clamp_to_edge, filter::nearest);

fragment float4 quad_rgb(QuadVertex input [[stage_in]], constant Quad &quad [[buffer(0)]],
                         texture2d<float> image [[texture(0)]]) {
    float4 color = image.sample(nearest_sample, input.uv);
    color.a = (quad.options.y != 0 ? 1 : color.a) * quad.options.x;
    return color;
}

fragment float4 quad_yuv(QuadVertex input [[stage_in]], constant Quad &quad [[buffer(0)]],
                         texture2d<float> luma [[texture(0)]],
                         texture2d<float> cb [[texture(1)]], texture2d<float> cr [[texture(2)]]) {
    uint2 xy = min(uint2(input.uv * float2(luma.get_width(), luma.get_height())),
                  uint2(luma.get_width() - 1, luma.get_height() - 1));
    float y = luma.read(xy).r;
    float u = cb.read(xy / 2).r - 128.0 / 255.0;
    float v = cr.read(xy / 2).r - 128.0 / 255.0;
    if (quad.options.y == 0) {
        y = (y - 16.0 / 255.0) * (255.0 / 219.0);
        u *= 255.0 / 224.0;
        v *= 255.0 / 224.0;
    }
    return float4(clamp(float3(y + 1.402 * v, y - 0.344136 * u - 0.714136 * v,
                               y + 1.772 * u), 0.0, 1.0), quad.options.x);
}
"""

private let textureMagic = Data("SGX1".utf8)
private let textureReplyMagic = Data("SGR1".utf8)
private let maximumSide = 4096
private let maximumLayers = 64
private let maximumTextureBytes = 256 * 1024 * 1024

private func read(_ count: Int, from input: FileHandle, allowEOF: Bool = false) throws -> Data? {
    var data = Data()
    data.reserveCapacity(count)
    while data.count < count {
        guard let chunk = try input.read(upToCount: count - data.count), !chunk.isEmpty else {
            if allowEOF && data.isEmpty { return nil }
            throw RendererError("Truncated render request")
        }
        data.append(chunk)
    }
    return data
}

private extension Data {
    func word(_ index: Int) -> UInt32 {
        withUnsafeBytes { bytes in
            UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: index * 4, as: UInt32.self))
        }
    }

    mutating func appendWord(_ value: UInt32) {
        var littleEndian = value.littleEndian
        Swift.withUnsafeBytes(of: &littleEndian) { append(contentsOf: $0) }
    }
}

private enum TextureFormat: UInt32 {
    case bgra = 1, rgba, yuv420, yuv420Full, xrgb

    var packedFormat: MTLPixelFormat? {
        switch self {
        case .bgra, .xrgb: return .bgra8Unorm
        case .rgba: return .rgba8Unorm
        case .yuv420, .yuv420Full: return nil
        }
    }

    func bytes(width: Int, height: Int) -> Int {
        if packedFormat != nil { return width * height * 4 }
        return width * height + 2 * ((width + 1) / 2) * ((height + 1) / 2)
    }
}

private struct ImageTexture {
    let format: TextureFormat
    let planes: [MTLTexture]
    var width: Int { planes[0].width }
    var height: Int { planes[0].height }
    var bytes: Int { format.bytes(width: width, height: height) }
}

private struct Quad {
    var rectangle: SIMD4<Float>
    var options: SIMD4<Float>
}

private final class Renderer {
    let device: MTLDevice
    let registryClass: String
    let queue: MTLCommandQueue
    let pipeline: MTLRenderPipelineState
    let texture: MTLTexture
    let readback: MTLBuffer
    let rgbPipeline: MTLRenderPipelineState
    let yuvPipeline: MTLRenderPipelineState
    let session = UUID().uuidString
    var uploads = 0
    var images: [UInt32: ImageTexture] = [:]
    var output: MTLTexture?
    var outputReadback: MTLBuffer?

    init() throws {
        guard let device = MTLCreateSystemDefaultDevice() else {
            throw RendererError("No macOS Metal device")
        }

        // Match Metal's device to the physical Apple GPU driver in IORegistry.
        // Virtual and software devices cannot satisfy this check.
        let service = IOServiceGetMatchingService(
            kIOMainPortDefault, IORegistryEntryIDMatching(device.registryID))
        guard service != IO_OBJECT_NULL else {
            throw RendererError("No IORegistry service for Metal device \(device.name)")
        }
        defer { IOObjectRelease(service) }
        guard IOObjectConformsTo(service, "IOAccelerator") != 0,
              let className = IOObjectCopyClass(service)?.takeRetainedValue() as String?,
              className.hasPrefix("AGXAccelerator") else {
            throw RendererError("Metal device \(device.name) has no physical Apple GPU driver")
        }
        self.device = device
        registryClass = className

        let library = try device.makeLibrary(source: shader, options: nil)
        let pipelineDescriptor = MTLRenderPipelineDescriptor()
        pipelineDescriptor.vertexFunction = library.makeFunction(name: "triangle_vertex")
        pipelineDescriptor.fragmentFunction = library.makeFunction(name: "triangle_fragment")
        pipelineDescriptor.colorAttachments[0].pixelFormat = pixelFormat
        pipeline = try device.makeRenderPipelineState(descriptor: pipelineDescriptor)

        pipelineDescriptor.vertexFunction = library.makeFunction(name: "quad_vertex")
        pipelineDescriptor.fragmentFunction = library.makeFunction(name: "quad_rgb")
        let blend = pipelineDescriptor.colorAttachments[0]!
        blend.isBlendingEnabled = true
        blend.sourceRGBBlendFactor = .sourceAlpha
        blend.destinationRGBBlendFactor = .oneMinusSourceAlpha
        blend.sourceAlphaBlendFactor = .one
        blend.destinationAlphaBlendFactor = .oneMinusSourceAlpha
        rgbPipeline = try device.makeRenderPipelineState(descriptor: pipelineDescriptor)
        pipelineDescriptor.fragmentFunction = library.makeFunction(name: "quad_yuv")
        yuvPipeline = try device.makeRenderPipelineState(descriptor: pipelineDescriptor)

        let textureDescriptor = MTLTextureDescriptor.texture2DDescriptor(
            pixelFormat: pixelFormat, width: side, height: side, mipmapped: false)
        textureDescriptor.storageMode = .private
        textureDescriptor.usage = .renderTarget
        guard let texture = device.makeTexture(descriptor: textureDescriptor),
              let readback = device.makeBuffer(length: blitRowBytes * side, options: .storageModeShared),
              let queue = device.makeCommandQueue() else {
            throw RendererError("Could not allocate Metal rendering resources")
        }
        self.texture = texture
        self.readback = readback
        self.queue = queue
    }

    func log(_ event: String, fields: [String: Any] = [:]) throws {
        var record = fields
        record["event"] = event
        record["device"] = device.name
        record["session"] = session
        record["registry_id"] = "0x" + String(device.registryID, radix: 16)
        record["registry_class"] = registryClass
        var line = try JSONSerialization.data(withJSONObject: record, options: .sortedKeys)
        line.append(10)
        try FileHandle.standardError.write(contentsOf: line)
    }

    func renderTriangle(_ request: Data) throws -> Data {
        let (frameID, vertices) = request.withUnsafeBytes { bytes in
            let frameID = UInt32(littleEndian: bytes.loadUnaligned(fromByteOffset: 4, as: UInt32.self))
            let vertices = (0..<3).map { vertex in
                let offset = 8 + vertex * 8
                let x = Int32(littleEndian: bytes.loadUnaligned(fromByteOffset: offset, as: Int32.self))
                let y = Int32(littleEndian: bytes.loadUnaligned(fromByteOffset: offset + 4, as: Int32.self))
                return SIMD2<Float>(Float(x) / 65536, Float(y) / 65536)
            }
            return (frameID, vertices)
        }

        let pass = MTLRenderPassDescriptor()
        let attachment = pass.colorAttachments[0]!
        attachment.texture = texture
        attachment.loadAction = .clear
        attachment.storeAction = .store
        attachment.clearColor = MTLClearColor(red: 11 / 255, green: 17 / 255, blue: 29 / 255, alpha: 1)

        guard let commands = queue.makeCommandBuffer(),
              let draw = commands.makeRenderCommandEncoder(descriptor: pass) else {
            throw RendererError("Could not create Metal render encoder")
        }
        draw.setRenderPipelineState(pipeline)
        vertices.withUnsafeBytes { bytes in
            draw.setVertexBytes(bytes.baseAddress!, length: bytes.count, index: 0)
        }
        draw.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: vertices.count)
        draw.endEncoding()

        guard let blit = commands.makeBlitCommandEncoder() else {
            throw RendererError("Could not create Metal readback encoder")
        }
        blit.copy(from: texture, sourceSlice: 0, sourceLevel: 0, sourceOrigin: MTLOrigin(),
                  sourceSize: MTLSize(width: side, height: side, depth: 1), to: readback,
                  destinationOffset: 0, destinationBytesPerRow: blitRowBytes,
                  destinationBytesPerImage: blitRowBytes * side)
        blit.endEncoding()
        commands.commit()
        commands.waitUntilCompleted()
        guard commands.status == .completed else {
            throw RendererError(commands.error?.localizedDescription ?? "Metal commands did not complete")
        }
        let gpuStart = commands.gpuStartTime
        let gpuEnd = commands.gpuEndTime
        guard gpuStart > 0, gpuEnd.isFinite, gpuEnd > gpuStart else {
            throw RendererError("Metal commands did not report valid GPU timestamps")
        }

        var pixels = Data(count: side * rowBytes)
        pixels.withUnsafeMutableBytes { destination in
            let source = readback.contents()
            for row in 0..<side {
                destination.baseAddress!.advanced(by: row * rowBytes).copyMemory(
                    from: source.advanced(by: row * blitRowBytes), byteCount: rowBytes)
            }
        }
        if CommandLine.arguments.contains("--trace-frames") {
            let hash = SHA256.hash(data: pixels).map { String(format: "%02x", $0) }.joined()
            try log("metal-frame", fields: [
                "frame_id": frameID,
                "gpu_status": "completed",
                "gpu_start_seconds": gpuStart,
                "gpu_end_seconds": gpuEnd,
                "sha256": hash,
            ])
        }

        var response = replyMagic
        var littleEndianID = frameID.littleEndian
        withUnsafeBytes(of: &littleEndianID) { response.append(contentsOf: $0) }
        response.append(pixels)
        return response
    }
    private func plane(_ format: MTLPixelFormat, _ width: Int, _ height: Int) throws -> MTLTexture {
        let descriptor = MTLTextureDescriptor.texture2DDescriptor(
            pixelFormat: format, width: width, height: height, mipmapped: false)
        descriptor.storageMode = .shared
        descriptor.usage = .shaderRead
        guard let texture = device.makeTexture(descriptor: descriptor) else {
            throw RendererError("Could not allocate a Metal image plane")
        }
        return texture
    }

    private func upload(_ id: UInt32, _ format: TextureFormat, _ width: Int,
                        _ height: Int, _ pixels: Data) throws {
        let bytes = format.bytes(width: width, height: height)
        let retained = images.values.reduce(0) { $0 + $1.bytes } - (images[id]?.bytes ?? 0)
        guard (images.count < maximumLayers || images[id] != nil),
              retained + bytes <= maximumTextureBytes else {
            throw RendererError("Session texture limit exceeded")
        }
        let image: ImageTexture
        if let existing = images[id], existing.format == format,
           existing.width == width, existing.height == height {
            image = existing
        } else if let packed = format.packedFormat {
            image = ImageTexture(format: format, planes: [try plane(packed, width, height)])
        } else {
            let cw = (width + 1) / 2
            let ch = (height + 1) / 2
            image = ImageTexture(format: format, planes: [
                try plane(.r8Unorm, width, height), try plane(.r8Unorm, cw, ch),
                try plane(.r8Unorm, cw, ch),
            ])
        }

        if !pixels.isEmpty {
            pixels.withUnsafeBytes { source in
                var offset = 0
                for texture in image.planes {
                    let row = texture.width * (format.packedFormat == nil ? 1 : 4)
                    texture.replace(region: MTLRegionMake2D(0, 0, texture.width, texture.height),
                                    mipmapLevel: 0, withBytes: source.baseAddress!.advanced(by: offset),
                                    bytesPerRow: row)
                    offset += row * texture.height
                }
            }
        }
        images[id] = image
    }

    private func drawTextures(_ id: UInt32, _ width: Int, _ height: Int, _ count: Int,
                              _ needsReadback: Bool, _ layers: Data) throws -> (Data, UInt32) {
        if output?.width != width || output?.height != height {
            let descriptor = MTLTextureDescriptor.texture2DDescriptor(
                pixelFormat: pixelFormat, width: width, height: height, mipmapped: false)
            descriptor.storageMode = .private
            descriptor.usage = .renderTarget
            output = device.makeTexture(descriptor: descriptor)
        }
        let rowBytes = width * 4
        let blitRowBytes = (rowBytes + 255) & ~255
        let readbackSize = blitRowBytes * height
        if needsReadback && (outputReadback?.length ?? 0) < readbackSize {
            outputReadback = device.makeBuffer(length: readbackSize, options: .storageModeShared)
        }
        guard let output, let commands = queue.makeCommandBuffer(),
              !needsReadback || outputReadback != nil else {
            throw RendererError("Could not allocate a Metal frame")
        }
        let pass = MTLRenderPassDescriptor()
        let attachment = pass.colorAttachments[0]!
        attachment.texture = output
        attachment.loadAction = .clear
        attachment.storeAction = needsReadback ? .store : .dontCare
        attachment.clearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 1)

        guard let draw = commands.makeRenderCommandEncoder(descriptor: pass) else {
            throw RendererError("Could not create Metal texture encoder")
        }
        // Validate the full layer list before drawing. Texture IDs are scoped to this worker.
        for layer in 0..<count {
            let offset = layer * 6
            guard images[layers.word(offset)] != nil,
                  (1...UInt32(maximumSide)).contains(layers.word(offset + 3)),
                  (1...UInt32(maximumSide)).contains(layers.word(offset + 4)),
                  layers.word(offset + 5) <= 255 else {
                draw.endEncoding()
                throw RendererError("Invalid Metal layer")
            }
        }
        for layer in 0..<count {
            let offset = layer * 6
            let image = images[layers.word(offset)]!
            let x = Float(Int32(bitPattern: layers.word(offset + 1)))
            let y = Float(Int32(bitPattern: layers.word(offset + 2)))
            let w = Float(layers.word(offset + 3))
            let h = Float(layers.word(offset + 4))
            let alpha = Float(layers.word(offset + 5)) / 255
            if alpha == 0 || x >= Float(width) || y >= Float(height) || x + w <= 0 || y + h <= 0 {
                continue
            }
            let packed = image.format.packedFormat != nil
            let option: Float = image.format == .yuv420Full || image.format == .xrgb ? 1 : 0
            var quad = Quad(rectangle: SIMD4(2 * x / Float(width) - 1, 1 - 2 * y / Float(height),
                                              2 * w / Float(width), -2 * h / Float(height)),
                            options: SIMD4(alpha, option, 0, 0))
            draw.setRenderPipelineState(packed ? rgbPipeline : yuvPipeline)
            draw.setVertexBytes(&quad, length: MemoryLayout<Quad>.stride, index: 0)
            draw.setFragmentBytes(&quad, length: MemoryLayout<Quad>.stride, index: 0)
            for (index, plane) in image.planes.enumerated() {
                draw.setFragmentTexture(plane, index: index)
            }
            draw.drawPrimitives(type: .triangleStrip, vertexStart: 0, vertexCount: 4)
        }
        draw.endEncoding()
        let readback = needsReadback ? outputReadback : nil
        if let readback {
            guard let blit = commands.makeBlitCommandEncoder() else {
                throw RendererError("Could not create Metal texture readback encoder")
            }
            blit.copy(from: output, sourceSlice: 0, sourceLevel: 0, sourceOrigin: MTLOrigin(),
                      sourceSize: MTLSize(width: width, height: height, depth: 1), to: readback,
                      destinationOffset: 0, destinationBytesPerRow: blitRowBytes,
                      destinationBytesPerImage: readbackSize)
            blit.endEncoding()
        }
        commands.commit()
        commands.waitUntilCompleted()
        guard commands.status == .completed else {
            throw RendererError(commands.error?.localizedDescription ?? "Metal texture commands did not complete")
        }
        let start = commands.gpuStartTime
        let end = commands.gpuEndTime
        guard start > 0, end.isFinite, end > start else {
            throw RendererError("Metal texture commands did not report valid GPU timestamps")
        }
        let nanoseconds = UInt32(min((end - start) * 1_000_000_000, Double(UInt32.max)))
        var pixels = Data()
        if let readback {
            let source = readback.contents()
            if rowBytes == blitRowBytes {
                pixels = Data(bytes: source, count: rowBytes * height)
            } else {
                pixels = Data(count: rowBytes * height)
                pixels.withUnsafeMutableBytes { destination in
                    for row in 0..<height {
                        destination.baseAddress!.advanced(by: row * rowBytes).copyMemory(
                            from: source.advanced(by: row * blitRowBytes), byteCount: rowBytes)
                    }
                }
            }
        }
        if CommandLine.arguments.contains("--trace-frames") {
            let hash = SHA256.hash(data: pixels).map { String(format: "%02x", $0) }.joined()
            let textures = (0..<count).map { layers.word($0 * 6) }
            let formats = Set(textures.map { images[$0]!.format.rawValue })
            try log("metal-texture-frame", fields: [
                "frame_id": id, "width": width, "height": height, "layers": count,
                "formats": formats.sorted(), "textures": textures, "uploads": uploads,
                "gpu_status": "completed", "gpu_start_seconds": start, "gpu_end_seconds": end,
                "sha256": hash,
            ])
        }
        return (pixels, nanoseconds)
    }

    func textureRequest(_ request: Data, from input: FileHandle, to output: FileHandle) throws {
        let operation = request.word(1)
        let id = request.word(2)
        let bytes = Int(request.word(3))
        let width = Int(request.word(4))
        let height = Int(request.word(5))
        let formatOrLayers = request.word(6)
        let flags = request.word(7)
        let x = Int(request.word(8))
        let y = Int(request.word(9))
        let hasValidSize = (1...maximumSide).contains(width) && (1...maximumSide).contains(height)
        var pixels = Data()
        var nanoseconds: UInt32 = 0
        switch operation {
        case 1, 4:
            guard hasValidSize, let format = TextureFormat(rawValue: formatOrLayers),
                  operation == 1 ? bytes == format.bytes(width: width, height: height)
                  : bytes == 0 && format.packedFormat != nil else {
                throw RendererError("Invalid Metal texture upload")
            }
            try upload(id, format, width, height, try read(bytes, from: input)!)
            if operation == 1 {
                uploads += 1
            } else if CommandLine.arguments.contains("--trace-frames") {
                try log("metal-texture-created", fields: [
                    "texture": id, "width": width, "height": height, "format": format.rawValue,
                ])
            }
        case 2:
            let count = Int(formatOrLayers)
            guard hasValidSize, count <= maximumLayers, bytes == count * 24, flags <= 1 else {
                throw RendererError("Invalid Metal composition")
            }
            let layers = try read(bytes, from: input)!
            (pixels, nanoseconds) = try drawTextures(id, width, height, count, flags == 1, layers)
        case 3:
            guard bytes == 0 else { throw RendererError("Invalid Metal texture deletion") }
            images.removeValue(forKey: id)
        case 5:
            guard hasValidSize, let image = images[id], image.format.rawValue == formatOrLayers,
                  image.format.packedFormat != nil, x + width <= image.width,
                  y + height <= image.height, bytes == width * height * 4 else {
                throw RendererError("Invalid Metal texture update")
            }
            let patch = try read(bytes, from: input)!
            patch.withUnsafeBytes { source in
                image.planes[0].replace(region: MTLRegionMake2D(x, y, width, height), mipmapLevel: 0,
                                        withBytes: source.baseAddress!, bytesPerRow: width * 4)
            }
        default:
            throw RendererError("Unknown Metal texture operation")
        }

        var reply = textureReplyMagic
        reply.appendWord(id)
        reply.appendWord(UInt32(pixels.count))
        reply.appendWord(0)
        reply.appendWord(nanoseconds)
        try output.write(contentsOf: reply)
        if !pixels.isEmpty { try output.write(contentsOf: pixels) }
    }

}

do {
    let renderer = try Renderer()
    try renderer.log("metal-device")
    let input = FileHandle.standardInput
    let output = FileHandle.standardOutput
    while try autoreleasepool(invoking: {
        guard let magic = try read(4, from: input, allowEOF: true) else { return false }
        if magic == requestMagic {
            let request = magic + (try read(requestBytes - 4, from: input)!)
            try output.write(contentsOf: renderer.renderTriangle(request))
        } else if magic == textureMagic {
            let request = magic + (try read(36, from: input)!)
            try renderer.textureRequest(request, from: input, to: output)
        } else {
            throw RendererError("Invalid render request magic")
        }
        return true
    }) {}
} catch {
    FileHandle.standardError.write(Data("metal-render: \(error.localizedDescription)\n".utf8))
    exit(EXIT_FAILURE)
}
