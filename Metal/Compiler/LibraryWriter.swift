// A .metallib: a header of four sections, then the list of functions, their
// public and private metadata, and their bitcode. metal2vulkan checks that
// each function's ranges are its own, that its hash is of its bitcode, and that
// its bitcode has no other entry point.

enum LibraryWriter {
    static func library(_ entries: [(entry: ShaderEntry, bitcode: [UInt8])]) -> [UInt8] {
        var functions = little(UInt32(entries.count)), publicData: [UInt8] = [], privateData: [UInt8] = [], modules: [UInt8] = []
        for (entry, bitcode) in entries {
            let bitcode = wrapped(bitcode), hash = sha256(bitcode)
            let stage: UInt8 = switch entry.stage { case .vertex: 0; case .fragment: 1; case .kernel: 2 }
            var tags = tag("NAME", Array(entry.name.utf8) + [0]) + tag("TYPE", [stage]) + tag("HASH", hash)
            tags += tag("MDSZ", little(UInt64(bitcode.count)))
            tags += tag("OFFT", little(UInt64(publicData.count)) + little(UInt64(privateData.count)) + little(UInt64(modules.count)))
            // AIR 2.6, Metal 3.1.
            tags += tag("VERS", [2, 6, 3, 1].flatMap { little(UInt16($0)) }) + Array("ENDT".utf8)
            functions += little(UInt32(tags.count + 4)) + tags
            let empty = little(UInt32(4)) + Array("ENDT".utf8)
            publicData += empty
            privateData += empty
            modules += bitcode
        }
        let extended = Array("ENDT".utf8)
        // An executable library for macOS 14, container version 2.7.
        var out = Array("MTLB".utf8) + little(UInt16(0x8001)) + little(UInt16(2)) + little(UInt16(7)) + [0, 0x81]
        out += little(UInt16(14)) + little(UInt16(0))
        let header = 0x58
        let sections = [functions.count, publicData.count, privateData.count, modules.count]
        out += little(UInt64(header + sections.reduce(0, +) + extended.count))
        var offset = header
        for (number, size) in sections.enumerated() {
            // The size of the list of functions leaves out its count.
            out += little(UInt64(offset)) + little(UInt64(number == 0 ? size - 4 : size))
            offset += size + (number == 0 ? extended.count : 0)
        }
        return out + functions + extended + publicData + privateData + modules
    }

    /// Bitcode in its wrapper: a magic number, version, offset, size and
    /// processor, padded to 16 bytes.
    private static func wrapped(_ bitcode: [UInt8]) -> [UInt8] {
        if bitcode.starts(with: [0xde, 0xc0, 0x17, 0x0b]) { return bitcode }
        var out = little(UInt32(0x0b17_c0de)) + little(UInt32(0)) + little(UInt32(20)) + little(UInt32(bitcode.count)) + little(UInt32.max)
        out += bitcode
        while out.count % 16 != 0 { out.append(0) }
        return out
    }

    private static func little(_ value: some FixedWidthInteger) -> [UInt8] { withUnsafeBytes(of: value.littleEndian) { Array($0) } }

    private static func tag(_ name: String, _ bytes: [UInt8]) -> [UInt8] { Array(name.utf8) + little(UInt16(bytes.count)) + bytes }

    static func sha256(_ message: [UInt8]) -> [UInt8] {
        // The fractions of the cube roots of the first 64 primes, and of the
        // square roots of the first 8.
        let k: [UInt32] = [
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
            0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
            0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
            0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
            0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
            0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
        ]
        var state: [UInt32] = [0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19]
        var padded = message + [0x80]
        padded += [UInt8](repeating: 0, count: (120 - padded.count % 64) % 64)
        padded += withUnsafeBytes(of: (UInt64(message.count) * 8).bigEndian) { Array($0) }
        func turn(_ x: UInt32, _ n: UInt32) -> UInt32 { x >> n | x << (32 - n) }
        var w = [UInt32](repeating: 0, count: 64)
        for block in stride(from: 0, to: padded.count, by: 64) {
            for i in 0..<16 { w[i] = padded[(block + i * 4)..<(block + i * 4 + 4)].reduce(0) { $0 << 8 | UInt32($1) } }
            for i in 16..<64 {
                let a = w[i - 15], b = w[i - 2]
                w[i] = w[i - 16] &+ (turn(a, 7) ^ turn(a, 18) ^ a >> 3) &+ w[i - 7] &+ (turn(b, 17) ^ turn(b, 19) ^ b >> 10)
            }
            var s = state
            for i in 0..<64 {
                let e = s[4], a = s[0]
                let one = s[7] &+ (turn(e, 6) ^ turn(e, 11) ^ turn(e, 25)) &+ (e & s[5] ^ ~e & s[6]) &+ k[i] &+ w[i]
                let two = (turn(a, 2) ^ turn(a, 13) ^ turn(a, 22)) &+ (a & s[1] ^ a & s[2] ^ s[1] & s[2])
                s = [one &+ two, a, s[1], s[2], s[3] &+ one, e, s[5], s[6]]
            }
            for i in 0..<8 { state[i] = state[i] &+ s[i] }
        }
        return state.flatMap { word in withUnsafeBytes(of: word.bigEndian) { Array($0) } }
    }
}
