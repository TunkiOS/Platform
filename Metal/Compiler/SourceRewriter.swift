// Turns preprocessed Metal Shading Language into C++ that stock clang
// compiles against MetalHeader. Metal's own syntax goes three ways:
//
// - Address spaces are dropped. AIRText puts them back once the program is
//   one function per entry point and each pointer's origin is known.
// - Attributes are read and removed. What they say of each entry point's
//   arguments is kept as an Entry.
// - Each entry point gets a glue function that takes every argument by
//   pointer or handle, for the entry AIRText writes to call, and a table of
//   sizes and offsets that the compiler fills in.

struct ShaderSourceError: Error {
    var message: String
}

/// An argument or result of an entry point, or a field of one.
struct ShaderValue {
    var name: String
    /// The type as the source spells it, without address space or const.
    var type: String
    /// Its attributes, by name, with what they are given.
    var attributes: [(name: String, argument: String)]

    func attribute(_ name: String) -> String? { attributes.first { $0.name == name }?.argument }
}

struct ShaderEntry {
    enum Stage: String { case vertex, fragment, kernel }
    enum Kind { case stageIn, value, buffer, texture, sampler }
    struct Parameter {
        var kind: Kind
        var value: ShaderValue
        /// The address space of a buffer: device 1, constant 2, threadgroup 3.
        var space = 0
        var isReference = false, isReadOnly = false
        /// The index the program binds it at.
        var index = 0
        /// A stage_in structure's fields.
        var fields: [ShaderValue] = []
    }
    var stage: Stage
    var name: String
    var parameters: [Parameter]
    var result: String
    /// The fields of the result, or the result itself.
    var outputs: [ShaderValue]
    var resultIsStructure: Bool
}

struct SourceRewriter {
    struct Token {
        enum Kind { case word, number, string, mark }
        var kind: Kind
        var text: String
        /// The white space before it, kept so that errors name the right line.
        var space: String
    }

    static let glue = "__tkp_glue_", table = "__tkp_table_", state = "__tkp_sampler_", threadgroup = "tkp_threadgroup"

    private var tokens: [Token] = []
    private var structures: [String: [ShaderValue]] = [:]
    private(set) var entries: [ShaderEntry] = []
    private(set) var output = ""
    private var samplers = 0

    /// Every structure of the source, for what a buffer holds.
    var structureFields: [String: [ShaderValue]] { structures }

    init(_ source: String) throws {
        tokens = Self.tokenize(source)
        try rewrite()
    }

    // MARK: Tokens

    static func tokenize(_ source: String) -> [Token] {
        let bytes = Array(source.utf8)
        var out: [Token] = [], at = 0, space = 0
        func isWord(_ c: UInt8) -> Bool {
            (c >= 48 && c <= 57) || (c >= 65 && c <= 90) || (c >= 97 && c <= 122) || c == 95 || c >= 128 || c == 36
        }
        func isDigit(_ c: UInt8) -> Bool { c >= 48 && c <= 57 }
        func text(_ from: Int, _ to: Int) -> String { String(decoding: bytes[from..<to], as: UTF8.self) }
        while at < bytes.count {
            let c = bytes[at]
            if c == 32 || (c >= 9 && c <= 13) { at += 1; continue }
            let start = at
            // What the preprocessor leaves is pragmas, which say nothing of
            // what is compiled.
            if c == 35, bytes[..<at].last(where: { $0 != 32 && $0 != 9 }) ?? 10 == 10 {
                while at < bytes.count, bytes[at] != 10 { at += 1 }
                space = at
                continue
            }
            let kind: Token.Kind
            if isDigit(c) || (c == 46 && at + 1 < bytes.count && isDigit(bytes[at + 1])) {
                kind = .number
                let hex = c == 48 && at + 1 < bytes.count && (bytes[at + 1] | 32) == 120
                at += 1
                while at < bytes.count {
                    let d = bytes[at]
                    if isWord(d) || d == 46 { at += 1; continue }
                    // An exponent's sign.
                    let before = bytes[at - 1] | 32
                    if (d == 43 || d == 45) && (before == 101 && !hex || before == 112 && hex) { at += 1; continue }
                    break
                }
            } else if isWord(c) {
                kind = .word
                while at < bytes.count, isWord(bytes[at]) { at += 1 }
            } else if c == 34 || c == 39 {
                kind = .string
                at += 1
                while at < bytes.count, bytes[at] != c { at += bytes[at] == 92 ? 2 : 1 }
                at = min(at + 1, bytes.count)
            } else {
                kind = .mark
                at += 1
                // The pairs whose halves mean something else apart.
                if at < bytes.count, [":", "-", "&"].contains(text(start, at)) {
                    let pair = text(start, at + 1)
                    if pair == "::" || pair == "->" || pair == "&&" { at += 1 }
                }
            }
            out.append(Token(kind: kind, text: text(start, at), space: text(space, start)))
            space = at
        }
        return out
    }

    private static func join(_ tokens: some Sequence<Token>) -> String {
        var out = ""
        for token in tokens {
            // A dropped keyword must not join its neighbours.
            if token.space.isEmpty, let last = out.utf8.last, let next = token.text.utf8.first, token.kind != .mark,
               last == 95 || last >= 48 && last <= 57 || (last | 32) >= 97 && (last | 32) <= 122, next != 34 { out += " " }
            out += token.space
            out += token.text
        }
        return out
    }

    private func matching(_ open: Int) -> Int? {
        let pairs = ["(": ")", "[": "]", "{": "}"]
        guard open < tokens.count, let close = pairs[tokens[open].text] else { return nil }
        let start = tokens[open].text
        var depth = 0
        for at in open..<tokens.count where tokens[at].kind == .mark {
            if tokens[at].text == start { depth += 1 } else if tokens[at].text == close {
                depth -= 1
                if depth == 0 { return at }
            }
        }
        return nil
    }

    private static func split(_ tokens: [Token], at separator: String) -> [[Token]] {
        var out: [[Token]] = [[]], depth = 0
        for token in tokens {
            if token.kind == .mark {
                if ["(", "[", "{", "<"].contains(token.text) { depth += 1 }
                if [")", "]", "}", ">"].contains(token.text) { depth -= 1 }
                if depth == 0 && token.text == separator { out.append([]); continue }
            }
            out[out.count - 1].append(token)
        }
        return out.filter { !$0.isEmpty }
    }

    /// Takes the [[attributes]] out of a declaration.
    private static func takeAttributes(_ tokens: [Token]) -> (rest: [Token], attributes: [(name: String, argument: String)]) {
        var rest: [Token] = [], attributes: [(name: String, argument: String)] = []
        var at = 0
        while at < tokens.count {
            guard tokens[at].text == "[", at + 1 < tokens.count, tokens[at + 1].text == "[" else {
                rest.append(tokens[at]); at += 1; continue
            }
            var depth = 0, end = at
            repeat {
                if tokens[end].text == "[" { depth += 1 } else if tokens[end].text == "]" { depth -= 1 }
                end += 1
            } while depth > 0 && end < tokens.count
            let body = Array(tokens[min(at + 2, end)..<max(at + 2, end - 2)])
            for part in split(body, at: ",") {
                let argument = part.count > 3 ? part[2..<(part.count - 1)].map(\.text).joined() : ""
                attributes.append((part[0].text, argument))
            }
            at = end
        }
        return (rest, attributes)
    }

    private static let spaces = ["device": 1, "constant": 2, "threadgroup": 3, "thread": 0]
    private static let attributesOfCpp: Set<String> = ["maybe_unused", "noreturn", "nodiscard", "deprecated", "fallthrough"]
    /// What this compiler does not take, by the keyword that shows it.
    private static let unsupported: Set<String> = [
        "threadgroup_imageblock", "imageblock", "object_data", "ray_data", "visible_function_table", "intersection_function_table",
        "command_buffer", "render_command", "compute_command", "raytracing", "patch_control_point", "function_constant",
    ]

    // MARK: Rewriting

    private mutating func rewrite() throws {
        for token in tokens where token.kind == .word && Self.unsupported.contains(token.text) {
            throw ShaderSourceError(message: "\(token.text) is not supported")
        }
        literals()
        readStructures()

        var out: [Token] = [], at = 0
        var previous: Token?
        while at < tokens.count {
            let token = tokens[at]
            let starts = previous == nil || [";", "}", "{", ")", ">"].contains(previous!.text) || (previous!.text == "]" && previous!.kind == .mark)
            if token.kind == .word, starts, let stage = ShaderEntry.Stage(rawValue: token.text) {
                at = try entry(stage, at, &out)
                previous = tokens[at - 1]
                continue
            }
            if token.text == "[", at + 1 < tokens.count, tokens[at + 1].text == "[", let end = matching(at) {
                let name = at + 2 < tokens.count ? tokens[at + 2].text : ""
                if let stage = ShaderEntry.Stage(rawValue: name) {
                    at = try entry(stage, end, &out)
                    previous = tokens[at - 1]
                    continue
                }
                if name == "host_name" { throw ShaderSourceError(message: "host_name is not supported") }
                if Self.attributesOfCpp.contains(name) { out += tokens[at...end] }
                previous = tokens[end]
                at = end + 1
                continue
            }
            if token.kind == .word, ["constexpr", "constant", "const", "static"].contains(token.text), let end = sampler(at, &out) {
                previous = tokens[end - 1]
                at = end
                continue
            }
            if token.kind == .word, let space = Self.spaces[token.text] {
                if token.text == "constant" {
                    out.append(Token(kind: .word, text: "const", space: token.space))
                } else if space == 3, let previous, [";", "{", "}"].contains(previous.text) {
                    out.append(Token(kind: .word, text: "static __attribute__((section(\"\(Self.threadgroup)\")))", space: token.space))
                } else {
                    out.append(Token(kind: .mark, text: "", space: token.space.isEmpty ? " " : token.space))
                }
            } else {
                out.append(token)
            }
            previous = token
            at += 1
        }
        output += Self.join(out)
    }

    /// A floating literal is a float unless it says half: Metal has no double.
    private mutating func literals() {
        for at in tokens.indices where tokens[at].kind == .number {
            let text = tokens[at].text, bytes = Array(text.utf8)
            if bytes.count > 1, bytes[1] | 32 == 120 { continue }
            guard let last = bytes.last else { continue }
            if last | 32 == 104 {
                let digits = text.dropLast()
                tokens[at].text = "half(\(digits)\(digits.contains(".") || digits.contains("e") ? "f" : ".0f"))"
            } else if last | 32 != 102, text.contains(".") || text.contains("e") || text.contains("E") {
                tokens[at].text = text + "f"
            }
        }
    }

    private mutating func readStructures() {
        for at in tokens.indices where tokens[at].text == "struct" && tokens[at].kind == .word {
            guard at + 2 < tokens.count, tokens[at + 1].kind == .word, tokens[at + 2].text == "{", let end = matching(at + 2) else { continue }
            var fields: [ShaderValue] = [], part: [Token] = [], index = at + 3
            while index < end {
                let token = tokens[index]
                if token.text == "{", let close = matching(index) {
                    // A method's or a nested type's body, which ends it.
                    part = []
                    index = close + 1
                    if index < end, tokens[index].text == ";" { index += 1 }
                    continue
                }
                if token.text == ";" {
                    fields += Self.fields(part)
                    part = []
                } else {
                    part.append(token)
                }
                index += 1
            }
            structures[tokens[at + 1].text] = fields
        }
    }

    private static func fields(_ declaration: [Token]) -> [ShaderValue] {
        let (rest, attributes) = takeAttributes(declaration)
        guard let first = rest.first, !["using", "typedef", "static", "friend", "template", "struct", "enum"].contains(first.text),
              !rest.contains(where: { $0.text == "(" }) else { return [] }
        var type: [Token] = [], out: [ShaderValue] = []
        for (position, var part) in split(rest, at: ",").enumerated() {
            if let bracket = part.firstIndex(where: { $0.text == "[" }) { part = Array(part[..<bracket]) }
            if let equals = part.firstIndex(where: { $0.text == "=" }) { part = Array(part[..<equals]) }
            guard let name = part.last, name.kind == .word else { continue }
            if position == 0 { type = Array(part.dropLast()) }
            out.append(ShaderValue(name: name.text, type: spelling(type), attributes: attributes))
        }
        return out
    }

    /// A type as metadata names it: no qualifiers and no needless spaces.
    private static func spelling(_ tokens: [Token]) -> String {
        var out = "", word = false
        for (at, token) in tokens.enumerated() where !["const", "volatile", "constant", "device", "threadgroup", "thread", "metal", "struct"].contains(token.text) {
            if token.text == "::", at == 0 || tokens[at - 1].text == "metal" || tokens[at - 1].kind == .mark { continue }
            if word && token.kind == .word { out += " " }
            out += token.text
            word = token.kind == .word
        }
        return out
    }

    /// `constexpr sampler name(...)`: a constant of 64 bits, and a sampler
    /// that points at it.
    private mutating func sampler(_ start: Int, _ out: inout [Token]) -> Int? {
        var at = start
        while at < tokens.count, ["constexpr", "constant", "const", "static", "metal", "::"].contains(tokens[at].text) { at += 1 }
        guard at + 2 < tokens.count, tokens[at].text == "sampler", tokens[at + 1].kind == .word else { return nil }
        let name = tokens[at + 1].text
        var end = at + 2, arguments = ""
        if tokens[end].text == "(" || tokens[end].text == "{" {
            guard let close = matching(end) else { return nil }
            arguments = Self.join(tokens[(end + 1)..<close])
            end = close + 1
        }
        guard end < tokens.count, tokens[end].text == ";" else { return nil }
        let state = "\(Self.state)\(samplers)"
        samplers += 1
        out.append(Token(kind: .word, text: """
        static const __attribute__((address_space(2))) unsigned long \(state) = metal::_impl::sampler_state(\(arguments)); \
        static const metal::sampler \(name)((metal::sampler::handle_t)&\(state));
        """, space: tokens[start].space))
        return end + 1
    }

    private static let builtins: Set<String> = [
        "vertex_id", "instance_id", "base_vertex", "base_instance", "front_facing", "point_coord", "sample_id", "sample_mask", "position",
        "primitive_id", "render_target_array_index", "viewport_array_index", "thread_position_in_grid", "threadgroup_position_in_grid",
        "thread_position_in_threadgroup", "thread_index_in_threadgroup", "threads_per_threadgroup", "threads_per_grid",
        "threadgroups_per_grid", "dispatch_threads_per_threadgroup", "color", "barycentric_coord", "thread_index_in_simdgroup",
        "threads_per_simdgroup", "simdgroup_index_in_threadgroup", "simdgroups_per_threadgroup", "thread_index_in_quadgroup",
    ]

    /// Reads the entry point whose stage is at `start`, and writes it as an
    /// inline function, its glue and its table. Returns what comes after it.
    private mutating func entry(_ stage: ShaderEntry.Stage, _ start: Int, _ out: inout [Token]) throws -> Int {
        var open = start + 1
        while open < tokens.count, tokens[open].text != "(" || Self.inBrackets(tokens, start + 1, open) { open += 1 }
        guard let close = matching(open), open > start + 1, tokens[open - 1].kind == .word else {
            throw ShaderSourceError(message: "cannot read the declaration of a \(stage.rawValue) function")
        }
        let name = tokens[open - 1].text
        let resultType = Self.takeAttributes(Array(tokens[(start + 1)..<(open - 1)])).rest
            .filter { !["static", "inline", "extern"].contains($0.text) }
        var body = close + 1
        while body < tokens.count, tokens[body].text != "{", tokens[body].text != ";" { body += 1 }
        guard body < tokens.count else { throw ShaderSourceError(message: "\(name) has no body") }
        // Only a declaration, whose definition comes later.
        if tokens[body].text == ";" { return body + 1 }
        guard let end = matching(body) else { throw ShaderSourceError(message: "\(name) has no end") }

        var parameters: [ShaderEntry.Parameter] = [], declarations: [String] = []
        for part in Self.split(Array(tokens[(open + 1)..<close]), at: ",") {
            if part.count == 1 && part[0].text == "void" { continue }
            let (parameter, declaration) = try parameter(part, of: name)
            parameters.append(parameter)
            declarations.append(declaration)
        }
        try number(&parameters, of: name)

        let result = Self.spelling(resultType), number = entries.count
        let fields = structures[result]
        entries.append(ShaderEntry(stage: stage, name: name, parameters: parameters, result: result,
                                   outputs: fields ?? (result == "void" ? [] : [ShaderValue(name: "", type: result, attributes: [])]),
                                   resultIsStructure: fields != nil))

        // The function, under a name its entry leaves free.
        let inner = "\(name)__tkp"
        var rewritten = "static inline __attribute__((always_inline)) \(Self.join(resultType)) \(inner)(\(declarations.joined(separator: ", "))) "
        rewritten += try Self.body(self, Array(tokens[body...end]))
        // The glue and the table.
        var glue: [String] = [], call: [String] = [], table: [String] = []
        for (position, parameter) in parameters.enumerated() {
            let type = parameter.value.type, argument = "a\(position)"
            switch parameter.kind {
            case .stageIn, .value:
                glue.append("\(type) &\(argument)")
                call.append(argument)
                if parameter.kind == .stageIn { table += Self.rows(type, parameter.fields) } else { table.append(Self.row(type)) }
            case .buffer:
                glue.append("\(parameter.isReadOnly ? "const " : "")\(type) *\(argument)")
                call.append(parameter.isReference ? "*\(argument)" : argument)
                table.append("0, 0, 0, metal::_impl::extent<\(type)>::size, metal::_impl::extent<\(type)>::align")
                table += self.layout(type)
            case .texture, .sampler:
                glue.append("\(type)::handle_t \(argument)")
                call.append("\(type)(\(argument))")
            }
        }
        if result != "void" {
            glue.append("\(result) &out")
            table += fields != nil ? Self.rows(result, fields!) : [Self.row(result)]
        }
        rewritten += "\nextern \"C\" { void \(Self.glue)\(number)(\(glue.joined(separator: ", "))) { \(result == "void" ? "" : "out = ")\(inner)(\(call.joined(separator: ", "))); }\n"
        rewritten += "extern const unsigned \(Self.table)\(number)[]; const unsigned \(Self.table)\(number)[] = { 1, \(table.joined(separator: ",\n")) }; }\n"
        out.append(Token(kind: .word, text: rewritten, space: tokens[start].space.isEmpty ? "\n" : tokens[start].space))
        return end + 1
    }

    private static func inBrackets(_ tokens: [Token], _ from: Int, _ to: Int) -> Bool {
        var depth = 0
        for at in from..<to { if tokens[at].text == "[" { depth += 1 } else if tokens[at].text == "]" { depth -= 1 } }
        return depth > 0
    }

    /// An entry's body goes through the same rewriting as the rest.
    private static func body(_ rewriter: SourceRewriter, _ tokens: [Token]) throws -> String {
        var inner = rewriter
        inner.tokens = tokens
        inner.output = ""
        var out: [Token] = [], at = 0
        while at < tokens.count {
            let token = tokens[at]
            if ["constexpr", "const", "static"].contains(token.text), let end = inner.sampler(at, &out) { at = end; continue }
            if token.kind == .word, let space = spaces[token.text] {
                let before = at > 0 ? tokens[at - 1].text : ""
                if token.text == "constant" { out.append(Token(kind: .word, text: "const", space: token.space)) }
                else if space == 3, [";", "{", "}"].contains(before) {
                    out.append(Token(kind: .word, text: "static __attribute__((section(\"\(threadgroup)\")))", space: token.space))
                } else { out.append(Token(kind: .mark, text: "", space: token.space.isEmpty ? " " : token.space)) }
            } else if token.text == "[", at + 1 < tokens.count, tokens[at + 1].text == "[", let end = inner.matching(at) {
                at = end
            } else {
                out.append(token)
            }
            at += 1
        }
        return join(out)
    }

    private func parameter(_ part: [Token], of function: String) throws -> (ShaderEntry.Parameter, String) {
        var (rest, attributes) = Self.takeAttributes(part)
        if let equals = rest.firstIndex(where: { $0.text == "=" }) { rest = Array(rest[..<equals]) }
        guard let name = rest.last, name.kind == .word, rest.count > 1 else {
            throw ShaderSourceError(message: "\(function): cannot read the parameter \(Self.join(part))")
        }
        let type = Array(rest.dropLast())
        let space = type.lazy.compactMap { Self.spaces[$0.text] }.first ?? 0
        let pointers = type.filter { $0.text == "*" || $0.text == "&" }.count
        var spelled = Self.spelling(type)
        let declaration = Self.join(type.map { token in
            guard let space = Self.spaces[token.text] else { return token }
            return Token(kind: space == 2 ? .word : .mark, text: space == 2 ? "const" : "", space: " ")
        }) + " " + name.text
        var parameter = ShaderEntry.Parameter(kind: .value, value: ShaderValue(name: name.text, type: spelled, attributes: attributes))
        if pointers > 0 {
            guard pointers == 1, let last = spelled.last, last == "*" || last == "&", space != 0 else {
                throw ShaderSourceError(message: "\(function): \(name.text) is a pointer of a kind that is not supported")
            }
            spelled.removeLast()
            parameter.kind = .buffer
            parameter.space = space
            parameter.isReference = last == "&"
            parameter.isReadOnly = space == 2 || type.contains { $0.text == "const" }
        } else if spelled == "sampler" {
            parameter.kind = .sampler
        } else if spelled.hasPrefix("texture") || spelled.hasPrefix("depth") {
            parameter.kind = .texture
            spelled = Self.texture(spelled)
        } else if parameter.value.attribute("stage_in") != nil {
            guard let fields = structures[spelled], !fields.isEmpty else {
                throw ShaderSourceError(message: "\(function): \(name.text) is not a structure this source declares")
            }
            parameter.kind = .stageIn
            parameter.fields = fields
        } else if !attributes.contains(where: { Self.builtins.contains($0.name) }) {
            throw ShaderSourceError(message: "\(function): \(name.text) of type \(spelled) is not supported")
        }
        parameter.value.type = spelled
        return (parameter, declaration)
    }

    /// texture2d<float, access::sample> as Metal names it, which the header
    /// spells the same: texture2d<float, metal::access::sample>.
    private static func texture(_ type: String) -> String {
        let parts = type.split(whereSeparator: { "<>,".contains($0) }).map(String.init)
        guard parts.count > 1 else { return type + "<float>" }
        let access = parts.count > 2 ? parts[2].split(separator: ":").last.map(String.init) ?? "sample" : parts[0].hasSuffix("_ms") ? "read" : "sample"
        return "\(parts[0])<\(parts[1]), metal::access::\(access)>"
    }

    /// Gives each resource its index: the one its attribute has, else the
    /// first free one of its kind.
    private func number(_ parameters: inout [ShaderEntry.Parameter], of function: String) throws {
        func group(_ parameter: ShaderEntry.Parameter) -> (Int, String)? {
            switch parameter.kind {
            case .buffer: parameter.space == 3 ? (3, "threadgroup") : (0, "buffer")
            case .texture: (1, "texture")
            case .sampler: (2, "sampler")
            default: nil
            }
        }
        var used = [Set<Int>](repeating: [], count: 4)
        for at in parameters.indices {
            guard let (kind, name) = group(parameters[at]), let argument = parameters[at].value.attribute(name) else { continue }
            guard let index = Int(argument) else { throw ShaderSourceError(message: "\(function): \(name)(\(argument)) is not a number") }
            parameters[at].index = index
            used[kind].insert(index)
        }
        for at in parameters.indices {
            guard let (kind, name) = group(parameters[at]), parameters[at].value.attribute(name) == nil else { continue }
            parameters[at].index = (0...).first { !used[kind].contains($0) }!
            used[kind].insert(parameters[at].index)
        }
    }

    // MARK: Tables

    /// How many numbers a row of a table has: offset, shape, count of an
    /// array, size and alignment.
    static let columns = 5

    private static func row(_ type: String) -> String {
        "0, metal::_impl::shape<\(type)>::code, metal::_impl::shape<\(type)>::count, sizeof(\(type)), alignof(\(type))"
    }

    private static func rows(_ type: String, _ fields: [ShaderValue]) -> [String] {
        fields.map { field in
            let of = "decltype(\(type)::\(field.name))"
            return "__builtin_offsetof(\(type), \(field.name)), metal::_impl::shape<\(of)>::code, metal::_impl::shape<\(of)>::count, sizeof(\(of)), alignof(\(of))"
        }
    }

    /// The rows of a buffer's structure, each field's own structure after it.
    private func layout(_ type: String, _ depth: Int = 0) -> [String] {
        guard depth < 8, let fields = structures[type] else { return [] }
        return zip(Self.rows(type, fields), fields).flatMap { [$0] + layout($1.type, depth + 1) }
    }
}
