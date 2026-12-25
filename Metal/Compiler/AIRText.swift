// Makes the LLVM assembly clang writes for a rewritten source into AIR, the
// form metal2vulkan reads, in two steps with clang's optimizer between:
//
// - link: writes each entry point, whose arguments are Metal's (a value for
//   each field of stage_in, a pointer for each resource). It stores them
//   where the glue function takes them from, and calls it. Everything else
//   becomes local and always inlined, so the optimizer leaves one function
//   an entry point.
// - finish: gives pointers their address spaces, spells calls and
//   conversions as AIR does, drops what AIR has no form of, and writes the
//   metadata that says what each argument is.

struct AIRText {
    let entries: [ShaderEntry]
    let structures: [String: [ShaderValue]]
    /// For each entry, the numbers of its table.
    private var tables: [[Int]] = []

    init(entries: [ShaderEntry], structures: [String: [ShaderValue]]) {
        self.entries = entries
        self.structures = structures
    }

    // MARK: Values

    private struct Row {
        var offset: Int, code: Int, count: Int, size: Int, alignment: Int
        var lanes: Int { code % 16 }

        /// The element's name in LLVM, by the codes of MetalHeader's shape.
        var element: String? {
            switch code / 16 {
            case 1: "float"
            case 2: "half"
            case 3, 4: "i32"
            case 5, 6: "i16"
            case 7, 8: "i8"
            case 9: "i1"
            default: nil
            }
        }

        var type: String? {
            guard let element else { return nil }
            let value = lanes == 1 ? element : "<\(lanes) x \(element)>"
            return count == 0 ? value : "[\(count) x \(value)]"
        }

        /// As a mangled C++ name has it, which is how fields without a
        /// user() name are matched between stages.
        var mangled: String {
            let element = [1: "f", 2: "Dh", 3: "i", 4: "j", 5: "s", 6: "t", 7: "c", 8: "h", 9: "b"][code / 16] ?? "v"
            return lanes == 1 ? element : "Dv\(lanes)_\(element)"
        }

        var isInteger: Bool { code / 16 >= 3 }
    }

    /// An entry's table, taken apart.
    private struct Layout {
        /// For each parameter: a row for each field of stage_in, the row of a
        /// value, or a buffer's extent and the fields of what it holds.
        var parameters: [[Row]] = []
        var outputs: [Row] = []
    }

    private func layout(_ number: Int) throws -> Layout {
        var numbers = tables[number][1...]
        func row() throws -> Row {
            guard numbers.count >= SourceRewriter.columns else { throw ShaderSourceError(message: "a table is too short") }
            let n = Array(numbers.prefix(SourceRewriter.columns))
            numbers = numbers.dropFirst(SourceRewriter.columns)
            return Row(offset: n[0], code: n[1], count: n[2], size: n[3], alignment: n[4])
        }
        func fields(_ type: String, _ depth: Int = 0) -> Int {
            guard depth < 8, let fields = structures[type] else { return 0 }
            return fields.reduce(0) { $0 + 1 + self.fieldCount($1.type, depth + 1) }
        }
        let entry = entries[number]
        var out = Layout()
        for parameter in entry.parameters {
            switch parameter.kind {
            case .stageIn: out.parameters.append(try parameter.fields.map { _ in try row() })
            case .value: out.parameters.append([try row()])
            case .buffer: out.parameters.append(try (0..<(1 + fields(parameter.value.type))).map { _ in try row() })
            case .texture, .sampler: out.parameters.append([])
            }
        }
        out.outputs = try entry.outputs.map { _ in try row() }
        return out
    }

    private func fieldCount(_ type: String, _ depth: Int) -> Int {
        guard depth < 8, let fields = structures[type] else { return 0 }
        return fields.reduce(0) { $0 + 1 + fieldCount($1.type, depth + 1) }
    }

    // MARK: Linking

    mutating func link(_ text: String) throws -> String {
        var out: [String] = []
        tables = Array(repeating: [], count: entries.count)
        for line in text.split(separator: "\n", omittingEmptySubsequences: false) {
            if line.hasPrefix("@" + SourceRewriter.table) {
                let tokens = Self.tokenize(line)
                guard let number = Int(tokens[0].dropFirst(1 + SourceRewriter.table.count)), number < entries.count,
                      let start = tokens.firstIndex(of: "constant"), tokens[start + 1] == "[" else { continue }
                // [n x i32] [i32 1, i32 0, ...]
                tables[number] = tokens[(start + 6)...].split(separator: "i32").compactMap { $0.first.flatMap { Int($0) } }
                continue
            }
            var line = String(line).replacingAll(" spir_func", "")
            if line.hasPrefix("define ") {
                line = Self.inlined(line)
            } else if line.hasPrefix("attributes ") {
                line = line.replacingAll(" noinline", "").replacingAll(" optnone", "")
            }
            out.append(line)
        }
        for number in entries.indices {
            guard !tables[number].isEmpty else { throw ShaderSourceError(message: "\(entries[number].name) has no table") }
            out.append(try wrapper(number))
        }
        return out.joined(separator: "\n")
    }

    private static func inlined(_ line: String) -> String {
        var line = line
        for linkage in [" dso_local", " linkonce_odr", " weak_odr", " internal", " hidden", " noinline", " local_unnamed_addr", " unnamed_addr"] {
            line = line.replacingAll(linkage, "")
        }
        var words = line.dropFirst("define ".count).split(separator: " ", omittingEmptySubsequences: false).map(String.init)
        words.removeAll { $0 == "comdat" || $0.hasPrefix("comdat(") }
        if let attributes = words.lastIndex(where: { $0.hasPrefix("#") }) { words.insert("alwaysinline", at: attributes) }
        return "define internal " + words.joined(separator: " ")
    }

    private static let handles = [ShaderEntry.Kind.texture: "ptr addrspace(1)", .sampler: "ptr addrspace(2)"]

    private func outputType(_ number: Int, _ rows: [Row]) throws -> String {
        let entry = entries[number]
        if rows.isEmpty { return "void" }
        let types = try zip(rows, entry.outputs).map { row, value in
            guard let type = row.type else { throw ShaderSourceError(message: "\(entry.name): \(value.name) has a type that is not supported") }
            return type
        }
        return entry.resultIsStructure ? "<{ \(types.joined(separator: ", ")) }>" : types[0]
    }

    /// The entry point: its arguments go to memory, the glue reads them, and
    /// the optimizer removes both.
    private func wrapper(_ number: Int) throws -> String {
        let entry = entries[number], layout = try layout(number)
        var arguments: [String] = [], body: [String] = [], call: [String] = []
        func memory(_ name: String, _ rows: [Row]) -> String {
            let size = rows.map { $0.offset + max($0.size, 1) }.max() ?? 1
            return "%\(name) = alloca [\((size + 15) / 16 * 16) x i8], align 16"
        }
        for (position, (parameter, rows)) in zip(entry.parameters, layout.parameters).enumerated() {
            switch parameter.kind {
            case .stageIn, .value:
                body.append(memory("m\(position)", rows))
                for (field, row) in rows.enumerated() {
                    guard let type = row.type, row.count == 0 else {
                        throw ShaderSourceError(message: "\(entry.name): an input of \(parameter.value.name) has a type that is not supported")
                    }
                    let name = "%i\(position).\(field)"
                    arguments.append("\(type) \(name)")
                    body.append("%p\(position).\(field) = getelementptr inbounds i8, ptr %m\(position), i64 \(row.offset)")
                    if type == "i1" {
                        body.append("%z\(position).\(field) = zext i1 \(name) to i8")
                        body.append("store i8 %z\(position).\(field), ptr %p\(position).\(field), align 1")
                    } else {
                        body.append("store \(type) \(name), ptr %p\(position).\(field), align \(row.alignment)")
                    }
                }
                call.append("ptr %m\(position)")
            case .buffer:
                arguments.append("ptr addrspace(\(parameter.space)) %b\(position)")
                body.append("%c\(position) = addrspacecast ptr addrspace(\(parameter.space)) %b\(position) to ptr")
                call.append("ptr %c\(position)")
            case .texture, .sampler:
                arguments.append("\(Self.handles[parameter.kind]!) %h\(position)")
                call.append("\(Self.handles[parameter.kind]!) %h\(position)")
            }
        }
        let result = try outputType(number, layout.outputs)
        if result != "void" { body.append(memory("out", layout.outputs)); call.append("ptr %out") }
        body.append("call void @\(SourceRewriter.glue)\(number)(\(call.joined(separator: ", ")))")
        if result == "void" {
            body.append("ret void")
        } else {
            var last = "undef"
            for (field, row) in layout.outputs.enumerated() {
                guard let type = row.type, type != "i1" else { throw ShaderSourceError(message: "\(entry.name): an output is a bool") }
                body.append("%q\(field) = getelementptr inbounds i8, ptr %out, i64 \(row.offset)")
                body.append("%o\(field) = load \(type), ptr %q\(field), align \(row.alignment)")
                if entry.resultIsStructure {
                    body.append("%r\(field) = insertvalue \(result) \(last), \(type) %o\(field), \(field)")
                    last = "%r\(field)"
                } else {
                    last = "%o\(field)"
                }
            }
            body.append("ret \(result) \(last)")
        }
        return "define \(result) @\(entry.name)(\(arguments.joined(separator: ", "))) {\n\(body.joined(separator: "\n"))\n}"
    }

    // MARK: Tokens of assembly

    static func tokenize(_ line: some StringProtocol) -> [String] {
        let bytes = Array(line.utf8)
        var out: [String] = [], at = 0
        let marks = Set("()[]{}<>,=*".utf8)
        while at < bytes.count {
            let c = bytes[at]
            if c == 32 || c == 9 { at += 1; continue }
            if c == 59 { break }
            let start = at
            if marks.contains(c) {
                at += 1
            } else {
                while at < bytes.count, bytes[at] != 32, !marks.contains(bytes[at]) {
                    if bytes[at] == 34 {
                        at += 1
                        while at < bytes.count, bytes[at] != 34 { at += 1 }
                    }
                    at += 1
                }
            }
            out.append(String(decoding: bytes[start..<min(at, bytes.count)], as: UTF8.self))
        }
        return out
    }

    /// Where the type at `start` ends, or nil when none starts there.
    private static func type(_ tokens: [String], _ start: Int) -> Int? {
        guard start < tokens.count else { return nil }
        let token = tokens[start]
        if token == "ptr" {
            return start + 1 < tokens.count && tokens[start + 1] == "addrspace" ? start + 5 : start + 1
        }
        if ["<", "[", "{"].contains(token) { return balanced(tokens, start) }
        if ["float", "half", "double", "void"].contains(token) || token.hasPrefix("%") { return start + 1 }
        if token.hasPrefix("i"), Int(token.dropFirst()) != nil { return start + 1 }
        return nil
    }

    private static func balanced(_ tokens: [String], _ start: Int) -> Int {
        var depth = 0
        for at in start..<tokens.count {
            if ["(", "[", "{", "<"].contains(tokens[at]) { depth += 1 } else if [")", "]", "}", ">"].contains(tokens[at]) {
                depth -= 1
                if depth == 0 { return at + 1 }
            }
        }
        return tokens.count
    }

    private static func split(_ tokens: ArraySlice<String>) -> [[String]] {
        var out: [[String]] = [[]], depth = 0
        for token in tokens {
            if ["(", "[", "{", "<"].contains(token) { depth += 1 } else if [")", "]", "}", ">"].contains(token) { depth -= 1 }
            if token == ",", depth == 0 { out.append([]) } else { out[out.count - 1].append(token) }
        }
        return out.filter { !$0.isEmpty }
    }

    /// An argument without what it promises: its type, then its value.
    private static func bare(_ tokens: [String]) -> (type: [String], value: [String]) {
        guard var at = type(tokens, 0) else { return ([], tokens) }
        let kind = Array(tokens[..<at])
        while at < tokens.count {
            let token = tokens[at]
            guard let first = token.utf8.first, first >= 97 && first <= 122,
                  !["null", "undef", "poison", "true", "false", "zeroinitializer", "getelementptr", "splat", "addrspacecast", "none"].contains(token) else { break }
            at += token == "align" && at + 1 < tokens.count && tokens[at + 1] != "(" ? 2 : 1
            if at < tokens.count, tokens[at] == "(" { at = balanced(tokens, at) }
        }
        return (kind, Array(tokens[at...]))
    }

    /// float as f32, <4 x i32> as v4i32.
    private static func suffix(_ type: [String]) -> String {
        let names = ["float": "f32", "half": "f16", "double": "f64"]
        if type.first == "<", type.count == 5 { return "v\(type[1])" + (names[type[3]] ?? type[3]) }
        return type.first.map { names[$0] ?? $0 } ?? ""
    }

    // MARK: Finishing

    private struct Global {
        var line: [String]
        var space: Int
        var isSampler: Bool
    }

    /// Promises newer than the readers of AIR, which it does without.
    private static let dropped: Set<String> = ["nneg", "disjoint", "samesign", "nusw"]

    /// Those of arguments that carry a value in parentheses.
    private static let promises: Set<String> = ["dereferenceable", "dereferenceable_or_null", "captures", "range", "nofpclass", "initializes"]

    private static let flags: Set<String> = ["fast", "nnan", "ninf", "nsz", "arcp", "contract", "afn", "reassoc"]

    /// LLVM's own operations, as AIR's.
    private static let intrinsics = ["llvm.abs": "air.abs.s", "llvm.ctlz": "air.clz", "llvm.cttz": "air.ctz", "llvm.bitreverse": "air.reverse_bits",
                                     "llvm.floor": "air.floor", "llvm.ceil": "air.ceil", "llvm.trunc": "air.trunc"]

    /// A module for each entry point, as a library holds them apart.
    func finish(_ text: String) throws -> [String] {
        let lines = text.split(separator: "\n")
        var globals: [String: Global] = [:], order: [String] = [], types: [String] = []
        for line in lines where line.hasPrefix("@") || line.hasPrefix("%") {
            if line.hasPrefix("%") { types.append(String(line)); continue }
            if let (name, global) = try Self.global(Self.tokenize(line)) {
                globals[name] = global
                order.append(name)
            }
        }
        var modules = [String?](repeating: nil, count: entries.count)
        var at = 0
        while at < lines.count {
            guard lines[at].hasPrefix("define ") else { at += 1; continue }
            var end = at + 1
            while end < lines.count, lines[end] != "}" { end += 1 }
            let header = Self.tokenize(lines[at])
            guard let open = header.indices.first(where: { $0 > 0 && header[$0] == "(" && header[$0 - 1].hasPrefix("@") }) else { throw ShaderSourceError(message: "cannot read a function's assembly") }
            // The table's and the glue's functions may survive; entries are what is asked for.
            let name = String(header[open - 1].dropFirst())
            if let number = entries.firstIndex(where: { $0.name == name }) {
                var used: Set<String> = [], declarations: [String: String] = [:]
                let body = lines[(at + 1)..<end].map { Self.tokenize($0) }.filter { !$0.isEmpty }
                let function = try function(name, header, body, globals, &used, &declarations)
                var out = lines.filter { $0.hasPrefix("target ") }.map(String.init) + types
                for name in order where used.contains(name) { out.append(globals[name]!.line.joined(separator: " ")) }
                out.append(function)
                out += declarations.sorted { $0.key < $1.key }.map(\.value)
                out.append(try metadata(number, samplers: order.filter { used.contains($0) && globals[$0]!.isSampler }))
                modules[number] = out.joined(separator: "\n") + "\n"
            }
            at = end + 1
        }
        return try zip(modules, entries).map { module, entry in
            guard let module else { throw ShaderSourceError(message: "\(entry.name) is missing from the assembly") }
            return module
        }
    }

    /// A constant goes to the constant address space, and a variable marked
    /// as threadgroup memory to that.
    private static func global(_ tokens: [String]) throws -> (String, Global)? {
        guard tokens.count > 3, tokens[1] == "=", !tokens[0].hasPrefix("@llvm."),
              let word = tokens.firstIndex(where: { $0 == "constant" || $0 == "global" }), let end = type(tokens, word + 1) else { return nil }
        let parts = split(tokens[end...])
        guard let initial = parts.first else { return nil }
        let isThreadgroup = tokens.contains { $0.contains(SourceRewriter.threadgroup) }
        guard tokens[word] == "constant" || isThreadgroup else {
            throw ShaderSourceError(message: "a variable outside any function is not constant: \(tokens[0])")
        }
        let space = isThreadgroup ? 3 : 2
        var line = [tokens[0], "=", "internal", "addrspace", "(", String(space), ")", isThreadgroup ? "global" : "constant"]
        line += tokens[(word + 1)..<end]
        line += isThreadgroup ? ["undef"] : initial
        if let align = parts.last, align.first == "align" { line += [","] + align }
        return (tokens[0], Global(line: line, space: space, isSampler: tokens[0].contains(SourceRewriter.state)))
    }

    private func function(_ name: String, _ header: [String], _ body: [[String]], _ globals: [String: Global],
                          _ used: inout Set<String>, _ declarations: inout [String: String]) throws -> String {
        let open = header.indices.first { $0 > 0 && header[$0] == "(" && header[$0 - 1].hasPrefix("@") }!, close = Self.balanced(header, open)
        /// %5 as %v5: dropped lines would leave gaps in the numbers.
        func named(_ token: String) -> String {
            guard token.hasPrefix("%"), let first = token.utf8.dropFirst().first, first >= 48 && first <= 57 else { return token }
            return "%v" + token.dropFirst()
        }
        var arguments: [String] = [], types: [String] = [], unnamed = 0
        for (position, tokens) in Self.split(header[(open + 1)..<(close - 1)]).enumerated() {
            let (type, value) = Self.bare(tokens)
            types.append(type.joined(separator: " "))
            // The first block takes the number after the arguments'.
            if value.first.map({ named($0) != $0 }) ?? true { unnamed += 1 }
            arguments.append(types[position] + " " + named(value.first ?? "%\(position)"))
        }
        var start = 1
        while start < open - 1, Self.type(header, start) == nil {
            start += 1
            if header[start] == "(" { start = Self.balanced(header, start) }
        }
        guard let end = Self.type(header, start) else { throw ShaderSourceError(message: "\(name): cannot read its result") }
        let result = header[start..<end].joined(separator: " ")

        // Lines without metadata, attributes and lifetimes.
        var lines: [[String]] = []
        if let first = body.first, !(first.count == 1 && first[0].hasSuffix(":")) { lines.append(["v\(unnamed):"]) }
        for tokens in body {
            var tokens = tokens.map(named)
            if tokens.count == 1, tokens[0].hasSuffix(":") {
                if let first = tokens[0].utf8.first, first >= 48 && first <= 57 { tokens[0] = "v" + tokens[0] }
                lines.append(tokens)
                continue
            }
            if let comma = tokens.indices.first(where: { tokens[$0] == "," && $0 + 1 < tokens.count && tokens[$0 + 1].hasPrefix("!") }) {
                tokens = Array(tokens[..<comma])
            }
            tokens.removeAll { Self.dropped.contains($0) || $0.hasPrefix("#") }
            while let at = tokens.firstIndex(where: { Self.promises.contains($0) }) {
                tokens.removeSubrange(at..<(at + 1 < tokens.count && tokens[at + 1] == "(" ? Self.balanced(tokens, at + 1) : at + 1))
            }
            if tokens.contains("getelementptr") || tokens.contains("trunc") { tokens.removeAll { $0 == "nuw" || $0 == "nsw" } }
            if tokens.contains(where: { $0.hasPrefix("@llvm.lifetime.") || $0.hasPrefix("@llvm.assume") || $0.hasPrefix("@llvm.experimental.noalias") }) { continue }
            lines.append(tokens)
        }

        // Pointers: what each comes from says its address space.
        var spaces = globals.mapValues(\.space), alias: [String: String] = [:]
        for tokens in lines where tokens.count > 3 && tokens[2] == "addrspacecast" {
            let from = Self.split(tokens[3...])[0]
            guard let space = from.firstIndex(of: "("), let value = from.firstIndex(of: "to") else { continue }
            alias[tokens[0]] = from[value - 1]
            spaces[from[value - 1]] = Int(from[space + 1])
        }
        lines.removeAll { $0.count > 2 && alias[$0[0]] != nil && $0[2] == "addrspacecast" }
        lines = lines.map { $0.map { alias[$0] ?? $0 } }
        // A pointer in memory was put there by the program that bound the
        // buffer, so it is to device memory.
        for tokens in lines where tokens.count > 3 && tokens[1] == "=" && (tokens[2] == "load" && tokens[3] == "ptr" || tokens[2] == "inttoptr") {
            spaces[tokens[0]] = 1
        }
        var changed = true
        while changed {
            changed = false
            for tokens in lines where tokens.count > 3 && tokens[1] == "=" && ["getelementptr", "phi", "select", "freeze"].contains(tokens[2]) && spaces[tokens[0]] == nil {
                guard let pointer = tokens.firstIndex(of: "ptr") else { continue }
                let sources = tokens[2] == "getelementptr" ? Self.split(tokens[pointer...])[0] : Array(tokens[pointer...])
                let found = Set(sources.compactMap { spaces[$0] })
                // The optimizer sees one kind of memory, and so may read two
                // kinds through one pointer.
                if found.count > 1 { throw ShaderSourceError(message: "\(name): one pointer is to memory of two address spaces") }
                if let space = found.first {
                    spaces[tokens[0]] = space
                    changed = true
                }
            }
        }
        for at in lines.indices {
            var out: [String] = []
            let tokens = lines[at], result = tokens.count > 2 && tokens[1] == "=" && tokens[2] != "call" ? spaces[tokens[0]] : nil
            for (position, token) in tokens.enumerated() {
                out.append(token)
                if token.hasPrefix("@"), globals[token] != nil { used.insert(token) }
                guard token == "ptr", position + 1 >= tokens.count || tokens[position + 1] != "addrspace" else { continue }
                // The value may be a constant expression over a global.
                let value = tokens[(position + 1)...].prefix { $0 != "," && $0 != ")" }
                let inner = value.contains("getelementptr") ? tokens[(position + 1)...].first { $0.hasPrefix("@") } : nil
                // What is loaded and where from are apart.
                let own = tokens.count > 2 && tokens[2] == "load" && position != 3 ? nil : result
                if let space = (inner.flatMap { spaces[$0] } ?? value.lazy.compactMap { spaces[$0] }.first ?? own), space != 0 {
                    out += ["addrspace", "(", String(space), ")"]
                }
            }
            lines[at] = out
        }

        lines = try lines.flatMap { try Self.instruction($0, &declarations) }
        return "define \(result) @\(name)(\(arguments.joined(separator: ", "))) {\n" + lines.map { $0.joined(separator: " ") }.joined(separator: "\n") + "\n}"
    }

    /// One instruction, as AIR has it.
    private static func instruction(_ tokens: [String], _ declarations: inout [String: String]) throws -> [[String]] {
        let start = tokens.count > 2 && tokens[1] == "=" ? 2 : 0
        guard start < tokens.count else { return [tokens] }
        // Out of range, C++ leaves these undefined and Metal clamps.
        if tokens[start] == "fptoui" || tokens[start] == "fptosi" {
            var at = start + 1
            while at < tokens.count, flags.contains(tokens[at]) { at += 1 }
            guard let end = type(tokens, at), let to = tokens.lastIndex(of: "to") else { return [tokens] }
            let from = Array(tokens[at..<end]), into = Array(tokens[(to + 1)...])
            if suffix(into).hasSuffix("i1") { return [tokens] }
            let name = "@air.convert.\(tokens[start] == "fptoui" ? "u" : "s").\(suffix(into)).f.\(suffix(from))"
            declarations[name] = "declare \(into.joined(separator: " ")) \(name)(\(from.joined(separator: " ")))"
            return [Array(tokens[..<start]) + ["call"] + into + [name, "("] + tokens[at..<to] + [")"]]
        }
        guard let call = tokens[start...].prefix(2).firstIndex(of: "call") else { return [tokens] }
        guard let callee = tokens[call...].firstIndex(where: { $0.hasPrefix("@") }), callee + 1 < tokens.count, tokens[callee + 1] == "(" else {
            throw ShaderSourceError(message: "a call through a pointer is not supported")
        }
        var fast: [String] = [], at = call + 1
        while at < callee, type(tokens, at) == nil {
            if flags.contains(tokens[at]) { fast.append(tokens[at]) }
            at += 1
            if tokens[at] == "(" { at = balanced(tokens, at) }
        }
        guard let end = type(tokens, at), end <= callee else { throw ShaderSourceError(message: "cannot read a call's assembly") }
        var result = Array(tokens[at..<end]), name = String(tokens[callee].dropFirst())
        var arguments = split(tokens[(callee + 2)..<(balanced(tokens, callee + 1) - 1)]).map(bare)

        if name.hasPrefix("llvm.is.fpclass."), arguments.count == 2, let mask = arguments[1].value.first.flatMap({ Int($0) }), start == 2 {
            return classTest(tokens[0], arguments[0].type, arguments[0].value, mask)
        }
        if name.hasPrefix("llvm.mem") {
            // Named by the address spaces of their pointers.
            let pointers = arguments.prefix(name.hasPrefix("llvm.memset") ? 1 : 2).map { $0.type.count > 1 ? "p\($0.type[3])" : "p0" }
            let operation = name.split(separator: ".")[1]
            name = "llvm.\(operation).\(pointers.joined(separator: ".")).i64"
        } else if name.hasPrefix("llvm."), let dot = name.utf8.lastIndex(of: 46), let own = intrinsics[String(name[..<dot])] {
            name = own + name[dot...]
            // The flag of ctlz and cttz stays, as AIR's have it.
            if own != "air.clz" && own != "air.ctz" { arguments = Array(arguments.prefix(1)) }
        } else if name.hasPrefix("air.atomic.space.") {
            let space = arguments[0].type.count > 1 ? arguments[0].type[3] : "0"
            guard space == "1" || space == "3" else { throw ShaderSourceError(message: "an atomic is in neither device nor threadgroup memory") }
            name = name.replacingAll(".space.", space == "1" ? ".global." : ".local.")
            // The scope: 2 is the device's, 1 the threadgroup's.
            arguments[name.contains(".cmpxchg.") ? 5 : arguments.count - 2].value = [space == "1" ? "2" : "1"]
        }
        guard name.hasPrefix("air.") || name.hasPrefix("llvm.") else { throw ShaderSourceError(message: "\(name) is called and not defined") }

        // Texture reads also say whether the texel is resident.
        let texel = ["air.sample_", "air.read_", "air.gather_"].contains { name.hasPrefix($0) }
        let value = result
        if texel { result = ["{"] + value + [",", "i8", "}"] }
        let signature = arguments.map { $0.type.joined(separator: " ") }.joined(separator: ", ")
        declarations["@" + name] = "declare \(result.joined(separator: " ")) @\(name)(\(signature))"
        let list = arguments.map { ($0.type + $0.value).joined(separator: " ") }.joined(separator: ", ")
        let target = result + ["@\(name)(\(list))"]
        if texel, start == 2 {
            let whole = "%t." + tokens[0].dropFirst()
            return [[whole, "=", "call"] + target, [tokens[0], "=", "extractvalue"] + result + [whole, ",", "0"]]
        }
        return [Array(tokens[..<start]) + ["call"] + fast + target]
    }

    /// llvm.is.fpclass, which the optimizer makes of tests on a number's bits
    /// and AIR has not: those tests again. The bits of `mask` are signalling
    /// and quiet NaN, then from -infinity to +infinity each of infinity,
    /// normal, subnormal and zero.
    private static func classTest(_ result: String, _ type: [String], _ value: [String], _ mask: Int) -> [[String]] {
        let isHalf = type.contains("half"), element = isHalf ? "i16" : "i32", lanes = type.first == "<" ? Int(type[1]) : nil
        let integer = lanes.map { "<\($0) x \(element)>" } ?? element, truth = lanes.map { "<\($0) x i1>" } ?? "i1"
        func constant(_ value: Int) -> String {
            lanes.map { "<" + Array(repeating: "\(element) \(value)", count: $0).joined(separator: ", ") + ">" } ?? String(value)
        }
        let sign = isHalf ? 0x8000 : 0x8000_0000, infinity = isHalf ? 0x7c00 : 0x7f80_0000, normal = isHalf ? 0x400 : 0x80_0000
        let quiet = infinity + normal / 2
        // Ranges of the bits of each class of positive number, by its bit.
        let ranges = [(6, 0, 0), (7, 1, normal - 1), (8, normal, infinity - 1), (9, infinity, infinity), (0, infinity + 1, quiet - 1), (1, quiet, sign - 1)]
        var chosen: [(low: Int, high: Int)] = []
        for negative in [false, true] {
            for (bit, low, high) in ranges where mask >> (negative && bit > 1 ? 11 - bit : bit) & 1 != 0 {
                let base = negative ? sign : 0
                if let last = chosen.last, last.high + 1 == low + base { chosen[chosen.count - 1].high = high + base } else { chosen.append((low + base, high + base)) }
            }
        }
        let name = String(result.dropFirst()), bits = "%bits.\(name)"
        var out = ["\(bits) = bitcast \(type.joined(separator: " ")) \(value.joined(separator: " ")) to \(integer)"]
        var last = (lanes == nil ? "false" : "zeroinitializer")
        for (number, range) in chosen.enumerated() {
            out.append("%from.\(name).\(number) = sub \(integer) \(bits), \(constant(range.low))")
            out.append("%in.\(name).\(number) = icmp ule \(integer) %from.\(name).\(number), \(constant(range.high - range.low))")
            out.append("%any.\(name).\(number) = or \(truth) \(last), %in.\(name).\(number)")
            last = "%any.\(name).\(number)"
        }
        out.append("\(result) = or \(truth) \(last), \((lanes == nil ? "false" : "zeroinitializer"))")
        return out.map { [$0] }
    }

    // MARK: Metadata

    private func metadata(_ number: Int, samplers: [String]) throws -> String {
        var nodes: [String] = []
        func node(_ text: String) -> String { nodes.append(text); return "!\(nodes.count - 1)" }
        func words(_ parts: [String]) -> String { parts.joined(separator: ", ") }
        func text(_ word: String) -> String { "!\"\(word)\"" }
        func named(_ value: ShaderValue) -> [String] {
            [text("air.arg_type_name"), text(value.type.replacingAll("metal::access::", "").replacingAll(",", ", ").replacingAll(",  ", ", "))]
                + (value.name.isEmpty ? [] : [text("air.arg_name"), text(value.name)])
        }
        /// What links an output to the input that reads it.
        func link(_ value: ShaderValue, _ row: Row) -> String {
            if let user = value.attribute("user") { return text("user(\(user))") }
            return text("generated(\(value.name.utf8.count)\(value.name)\(row.mangled))")
        }
        func input(_ value: ShaderValue, _ row: Row, _ stage: ShaderEntry.Stage) throws -> [String] {
            if stage == .vertex, let location = value.attribute("attribute") {
                return [text("air.vertex_input"), text("air.location_index"), "i32 \(location)", "i32 1"]
            }
            if stage == .fragment {
                if value.attribute("position") != nil { return [text("air.position"), text("air.center"), text("air.no_perspective")] }
                if let color = value.attribute("color") { return [text("air.render_target"), "i32 \(color)"] }
            }
            for (name, _) in value.attributes {
                switch name {
                case "barycentric_coord": return [text("air.barycentric_coord"), text("air.center"), text("air.perspective")]
                case "sample_mask": return [text("air.sample_mask_in")]
                case "vertex_id", "instance_id", "base_vertex", "base_instance", "front_facing", "point_coord", "sample_id", "primitive_id",
                     "render_target_array_index", "viewport_array_index", "thread_position_in_grid", "threadgroup_position_in_grid",
                     "thread_position_in_threadgroup", "thread_index_in_threadgroup", "threads_per_threadgroup", "threads_per_grid",
                     "threadgroups_per_grid", "dispatch_threads_per_threadgroup", "thread_index_in_simdgroup", "threads_per_simdgroup",
                     "simdgroup_index_in_threadgroup", "simdgroups_per_threadgroup", "thread_index_in_quadgroup":
                    return [text("air.\(name)")]
                default: continue
                }
            }
            guard stage == .fragment else { throw ShaderSourceError(message: "\(value.name) has no attribute that says what it is") }
            var out = [text("air.fragment_input"), link(value, row)]
            let how = ["flat", "center_perspective", "center_no_perspective", "centroid_perspective", "centroid_no_perspective",
                       "sample_perspective", "sample_no_perspective"].first { value.attribute($0) != nil } ?? (row.isInteger ? "flat" : "center_perspective")
            if how == "flat" { return out + [text("air.flat")] }
            out.append(text("air." + how.prefix { $0 != "_" }))
            out.append(text(how.hasSuffix("no_perspective") ? "air.no_perspective" : "air.perspective"))
            return out
        }
        func output(_ value: ShaderValue, _ row: Row, _ stage: ShaderEntry.Stage) -> [String] {
            if stage == .fragment {
                if let depth = value.attribute("depth") { return [text("air.depth"), text("air.depth_qualifier"), text("air.\(depth.isEmpty ? "any" : depth)")] }
                if value.attribute("sample_mask") != nil { return [text("air.sample_mask")] }
                if value.attribute("stencil") != nil { return [text("air.stencil")] }
                return [text("air.render_target"), "i32 \(value.attribute("color") ?? "0")", "i32 \(value.attribute("index") ?? "0")"]
            }
            if value.attribute("position") != nil || value.name.isEmpty {
                return [text("air.position")] + (value.attribute("invariant") != nil ? [text("air.invariant")] : [])
            }
            if value.attribute("clip_distance") != nil { return [text("air.clip_distance"), text("air.clip_distance_array_size"), "i32 \(max(row.count, 1))"] }
            for name in ["point_size", "render_target_array_index", "viewport_array_index"] where value.attribute(name) != nil { return [text("air.\(name)")] }
            return [text("air.vertex_output"), link(value, row)]
        }
        /// What a buffer's structure holds; `rows` has its fields, each with
        /// its own structure's after it.
        func structure(_ type: String, _ rows: inout ArraySlice<Row>, _ depth: Int = 0) -> String? {
            guard depth < 8, let fields = structures[type], !fields.isEmpty else { return nil }
            var parts: [String] = []
            for field in fields {
                guard let row = rows.popFirst() else { break }
                if let inner = structure(field.type, &rows, depth + 1) { parts += [text("air.struct_type_info"), inner] }
                let size = row.count > 0 ? row.size / row.count : row.size
                parts += ["i32 \(row.offset)", "i32 \(size)", "i32 \(row.count)", text(field.type), text(field.name)]
            }
            return node("!{\(words(parts))}")
        }

        let entry = entries[number]
        let layout = try layout(number)
        var inputs: [String] = []
        func add(_ parts: [String]) { inputs.append(node("!{\(words(["i32 \(inputs.count)"] + parts))}")) }
        for (parameter, rows) in zip(entry.parameters, layout.parameters) {
            switch parameter.kind {
            case .stageIn:
                for (field, row) in zip(parameter.fields, rows) { add(try input(field, row, entry.stage) + named(field)) }
            case .value:
                add(try input(parameter.value, rows[0], entry.stage) + named(parameter.value))
            case .buffer:
                var fields = rows.dropFirst()
                let inner = structure(parameter.value.type, &fields)
                var parts = [text("air.buffer")]
                if parameter.isReference { parts += [text("air.buffer_size"), "i32 \(rows[0].size)"] }
                parts += [text("air.location_index"), "i32 \(parameter.index)", "i32 1", text(parameter.isReadOnly ? "air.read" : "air.read_write"),
                          text("air.address_space"), "i32 \(parameter.space)"]
                if let inner { parts += [text("air.struct_type_info"), inner] }
                parts += [text("air.arg_type_size"), "i32 \(rows[0].size)", text("air.arg_type_align_size"), "i32 \(rows[0].alignment)"]
                add(parts + named(parameter.value))
            case .texture:
                let access = parameter.value.type.dropLast().split(separator: ":").last.map(String.init) ?? "sample"
                add([text("air.texture"), text("air.location_index"), "i32 \(parameter.index)", "i32 1", text("air.\(access)")] + named(parameter.value))
            case .sampler:
                add([text("air.sampler"), text("air.location_index"), "i32 \(parameter.index)", "i32 1"] + named(parameter.value))
            }
        }
        let outputs = zip(entry.outputs, layout.outputs).map { node("!{\(words(output($0, $1, entry.stage) + named($0)))}") }
        let results = node("!{\(words(outputs))}"), arguments = node("!{\(words(inputs))}")
        let own = node("!{ptr @\(entry.name), \(results), \(arguments)}")
        var out: [String] = []
        func list(_ name: String, _ items: [String]) { if !items.isEmpty { out.append("!\(name) = !{\(words(items))}") } }
        list("air.\(entry.stage.rawValue)", [own])
        list("air.sampler_states", samplers.map { node("!{\(text("air.sampler_state")), ptr addrspace(2) \($0)}") })
        list("air.compile_options", ["air.compile.denorms_disable", "air.compile.fast_math_enable", "air.compile.framebuffer_fetch_enable"].map { node("!{\(text($0))}") })
        list("air.version", [node("!{i32 2, i32 6, i32 0}")])
        list("air.language_version", [node("!{\(text("Metal")), i32 3, i32 1, i32 0}")])
        return (out + nodes.enumerated().map { "!\($0.offset) = \($0.element)" }).joined(separator: "\n")
    }
}
