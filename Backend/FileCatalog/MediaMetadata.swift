#if MediaLibrary
import CTKP
import TKPFileMedia
import TKPFileOS
import Foundation
#if os(Linux)
import Glibc
#else
import Darwin
#endif

struct Metadata {
    var fields: TKPMediaMetadataFields = []
    var title: String?
    var artist: String?
    var album: String?
    var albumArtist: String?
    var genre: String?
    var duration: Double = 0
    var width: UInt32 = 0
    var height: UInt32 = 0
    var track: UInt32 = 0
    var disc: UInt32 = 0
    var created: Double = 0
    var modified: Double = 0

    init() {}
    init(_ value: TKPMediaMetadata) {
        fields = value.fields
        title = string(value.title); artist = string(value.artist); album = string(value.album)
        albumArtist = string(value.albumArtist); genre = string(value.genre)
        duration = value.duration; width = value.width; height = value.height
        track = value.track; disc = value.disc; created = value.createdTime; modified = value.modifiedTime
    }

    func abi(_ memory: ReplyMemory) -> TKPMediaMetadata {
        TKPMediaMetadata(size: UInt32(MemoryLayout<TKPMediaMetadata>.size), fields: fields,
                         title: memory.keep(title), artist: memory.keep(artist), album: memory.keep(album),
                         albumArtist: memory.keep(albumArtist), genre: memory.keep(genre), duration: duration,
                         width: width, height: height, track: track, disc: disc, createdTime: created, modifiedTime: modified)
    }
}

func probeMetadata(_ descriptor: Descriptor, kind: TKPMediaKinds) -> Metadata {
    var metadata = Metadata()
    if TKPFileBirthTime(descriptor.fd, &metadata.created) == 0 { metadata.fields.insert(.created) }
    if kind == .photo {
        if let (width, height) = imageDimensions(descriptor) {
            metadata.fields.insert(.dimensions); metadata.width = width; metadata.height = height
        }
    } else {
        var info = TKPFileMediaInfo()
        defer { TKPFileMediaInfoClear(&info) }
        if TKPFileMediaProbe(descriptor.fd, &info) == 0 {
            metadata.title = string(info.title); metadata.artist = string(info.artist)
            metadata.album = string(info.album); metadata.albumArtist = string(info.albumArtist); metadata.genre = string(info.genre)
            if metadata.title != nil { metadata.fields.insert(.title) }
            if metadata.artist != nil { metadata.fields.insert(.artist) }
            if metadata.album != nil { metadata.fields.insert(.album) }
            if metadata.albumArtist != nil { metadata.fields.insert(.albumArtist) }
            if metadata.genre != nil { metadata.fields.insert(.genre) }
            if info.duration >= 0 { metadata.duration = info.duration; metadata.fields.insert(.duration) }
            if info.width > 0 && info.height > 0 { metadata.width = info.width; metadata.height = info.height; metadata.fields.insert(.dimensions) }
            if info.track > 0 { metadata.track = info.track; metadata.fields.insert(.track) }
            if info.disc > 0 { metadata.disc = info.disc; metadata.fields.insert(.disc) }
            if info.artworkLength > 0 { metadata.fields.insert(.artwork) }
        }
    }
    return metadata
}

func canEditTags(_ mime: String?) -> Bool {
    #if MediaTags
    return ["audio/mpeg", "audio/flac", "audio/ogg", "audio/mp4", "audio/wav", "audio/aiff"].contains(mime ?? "")
    #else
    return false
    #endif
}

func mediaKind(_ mime: String?) -> TKPMediaKinds? {
    guard let mime else { return nil }
    if mime.hasPrefix("image/") { return .photo }
    if mime.hasPrefix("video/") { return .video }
    if mime.hasPrefix("audio/") { return .audio }
    return nil
}

/// Decode bounded header data for common image dimensions without a full codec.
func imageDimensions(_ descriptor: Descriptor) -> (UInt32, UInt32)? {
    var data = [UInt8](repeating: 0, count: 256 * 1024)
    let count = data.withUnsafeMutableBytes { pread(descriptor.fd, $0.baseAddress, $0.count, 0) }
    guard count >= 24 else { return nil }
    func big32(_ offset: Int) -> UInt32 {
        UInt32(data[offset]) << 24 | UInt32(data[offset+1]) << 16 | UInt32(data[offset+2]) << 8 | UInt32(data[offset+3])
    }
    if data[0..<8].elementsEqual([137, 80, 78, 71, 13, 10, 26, 10]) && data[12..<16].elementsEqual([73, 72, 68, 82]) {
        let width = big32(16), height = big32(20)
        return width > 0 && height > 0 ? (width, height) : nil
    }
    if data[0] == 0xff && data[1] == 0xd8 {
        var offset = 2
        let startOfFrame: Set<UInt8> = [0xc0, 0xc1, 0xc2, 0xc3, 0xc5, 0xc6, 0xc7, 0xc9, 0xca, 0xcb, 0xcd, 0xce, 0xcf]
        while offset + 4 <= count {
            guard data[offset] == 0xff else { return nil }
            while offset < count && data[offset] == 0xff { offset += 1 }
            guard offset + 3 <= count else { return nil }
            let marker = data[offset]; offset += 1
            if marker == 0xda || marker == 0xd9 { return nil }
            let length = Int(data[offset]) << 8 | Int(data[offset+1])
            guard length >= 2, offset + length <= count else { return nil }
            if startOfFrame.contains(marker), length >= 7 {
                let height = UInt32(data[offset+3]) << 8 | UInt32(data[offset+4])
                let width = UInt32(data[offset+5]) << 8 | UInt32(data[offset+6])
                return width > 0 && height > 0 ? (width, height) : nil
            }
            offset += length
        }
    }
    return nil
}
#endif
