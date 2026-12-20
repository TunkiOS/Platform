#if MediaLibrary
import CTKP
import TKPFileMedia
import Foundation
#if MediaJPEG
import JPEG
#endif
#if os(Linux)
import Glibc
#else
import Darwin
#endif

struct Thumbnail {
    let bytes: Data
    let mime: String
}

func supportsThumbnail(_ mime: String?) -> Bool {
    if mime == "image/jpeg" || mime == "image/png" { return true }
    #if MediaFFmpeg
    return mime?.hasPrefix("video/") == true || mime?.hasPrefix("audio/") == true
    #else
    return false
    #endif
}

func thumbnail(_ asset: CatalogAsset, store: GrantStore, width: UInt32, height: UInt32, work: PendingWork) throws -> Thumbnail {
    guard let mime = asset.file.mime, supportsThumbnail(mime), width > 0, height > 0, width <= 2048, height <= 2048 else {
        throw AccessFailure(.unsupported)
    }
    let grant = try store.authorized(asset.file.reference, access: .read)
    let fd = try grant.openItem(asset.file.reference.url, flags: O_RDONLY)
    if mime.hasPrefix("video/") || mime.hasPrefix("audio/") {
        var pixels: UnsafeMutablePointer<UInt8>?
        var actualWidth: UInt32 = 0, actualHeight: UInt32 = 0
        let status = TKPFileMediaVideoPreview(fd.fd, width, height, &pixels, &actualWidth, &actualHeight)
        defer { free(pixels) }
        guard status == 0, let pixels else { throw AccessFailure(status == 1 ? .unsupported : .ioError) }
        return try nativeRGBPreview(pixels, width: actualWidth, height: actualHeight, work: work)
    }
    guard let (w, h) = imageDimensions(fd), w <= 8192, h <= 8192, UInt64(w) * UInt64(h) <= 16_000_000 else {
        throw AccessFailure(.unsupported)
    }
    let info = try descriptorInfo(fd.fd)
    guard info.st_size > 0, info.st_size <= 32 * 1024 * 1024 else { throw AccessFailure(.unsupported) }
    var bytes = [UInt8](repeating: 0, count: Int(info.st_size))
    var offset = 0
    while offset < bytes.count {
        try work.check()
        let length = bytes.withUnsafeMutableBytes { read(fd.fd, $0.baseAddress!.advanced(by: offset), min($0.count - offset, 64 * 1024)) }
        if length < 0 && errno == EINTR { continue }
        guard length > 0 else { throw failureFromErrno() }
        offset += length
    }
    #if MediaPNG
    if mime == "image/png" {
        var pixels: UnsafeMutablePointer<UInt8>?
        var actualWidth: UInt32 = 0, actualHeight: UInt32 = 0
        let status = bytes.withUnsafeBytes { buffer in
            TKPFileMediaPNGPreview(buffer.baseAddress, buffer.count, width, height, &pixels, &actualWidth, &actualHeight)
        }
        defer { free(pixels) }
        guard status == 0, let pixels else { throw AccessFailure(.ioError) }
        return try nativeRGBPreview(pixels, width: actualWidth, height: actualHeight, work: work)
    }
    #endif
    if w <= width && h <= height { return Thumbnail(bytes: Data(bytes), mime: mime) }
    #if MediaJPEG
    if mime == "image/jpeg" {
        let image: JPEG.Data.Rectangular<JPEG.Common> = try .decompress(stream: &bytes)
        let pixels: [JPEG.RGB] = image.unpack(as: JPEG.RGB.self)
        let scale = min(Double(width) / Double(image.width), Double(height) / Double(image.height))
        let targetWidth = max(1, Int(Double(image.width) * scale))
        let targetHeight = max(1, Int(Double(image.height) * scale))
        guard pixels.count == image.width * image.height else { throw AccessFailure(.ioError) }
        return Thumbnail(bytes: try bmp(width: targetWidth, height: targetHeight, work: work) { x, y in
            let pixel = pixels[y * image.height / targetHeight * image.width + x * image.width / targetWidth]
            return (pixel.r, pixel.g, pixel.b)
        }, mime: "image/bmp")
    }
    #endif
    throw AccessFailure(.unsupported)
}

private func nativeRGBPreview(_ pixels: UnsafePointer<UInt8>, width: UInt32, height: UInt32, work: PendingWork) throws -> Thumbnail {
    guard width > 0, height > 0, width <= 2048, height <= 2048 else { throw AccessFailure(.ioError) }
    let bytes = try bmp(width: Int(width), height: Int(height), work: work) { x, y in
        let offset = (y * Int(width) + x) * 3
        return (pixels[offset], pixels[offset+1], pixels[offset+2])
    }
    return Thumbnail(bytes: bytes, mime: "image/bmp")
}

// Generate an uncompressed, bounded 24-bit BMP without a second codec dependency.
func bmp(width: Int, height: Int, work: PendingWork, pixel: (Int, Int) -> (UInt8, UInt8, UInt8)) throws -> Data {
    let stride = (width * 3 + 3) & ~3
    var data = Data(repeating: 0, count: 54 + height * stride)
    func write32(_ value: UInt32, at offset: Int) {
        for byte in 0..<4 { data[offset + byte] = UInt8(truncatingIfNeeded: value >> (byte * 8)) }
    }
    data[0] = 66; data[1] = 77
    write32(UInt32(data.count), at: 2); write32(54, at: 10); write32(40, at: 14)
    write32(UInt32(width), at: 18); write32(UInt32(height), at: 22)
    data[26] = 1; data[28] = 24
    write32(UInt32(height * stride), at: 34)
    for y in 0..<height {
        try work.check()
        let row = 54 + (height - 1 - y) * stride
        for x in 0..<width {
            let (r, g, b) = pixel(x, y)
            let offset = row + x * 3
            data[offset] = b; data[offset + 1] = g; data[offset + 2] = r
        }
    }
    return data
}
#endif
