// The Metal standard library, as C++ that stock clang parses: what a
// program's #include <metal_stdlib> brings in. It follows the Metal Shading
// Language Specification. Operations the GPU does are declared under the
// names metal2vulkan reads them by (air.*), and the rest is written out.
//
// A vector is a class over clang's ext_vector_type, as a bare one takes
// neither Metal's constructors (float4(xyz, 1)) nor its overloads. Swizzles
// are properties of it.

enum MetalHeader {
    /// Macros the source may test or use, which the preprocessor sees.
    static let macros = """
    #define __METAL_VERSION__ 310
    #define __METAL__ 1
    #define __METAL_MACOS__ 1
    #define MAXFLOAT 3.40282347e+38f
    #define HUGE_VALF __builtin_inff()
    #define INFINITY __builtin_inff()
    #define NAN __builtin_nanf("")
    #define FLT_MAX 3.40282347e+38f
    #define FLT_MIN 1.17549435e-38f
    #define FLT_EPSILON 1.19209290e-7f
    #define HALF_MAX 65504.0h
    #define HALF_MIN 6.103515625e-5h
    #define INT_MAX 2147483647
    #define INT_MIN (-2147483647 - 1)
    #define UINT_MAX 4294967295u
    #define M_E_F 2.71828182845904523536f
    #define M_LOG2E_F 1.44269504088896340736f
    #define M_LOG10E_F 0.434294481903251827651f
    #define M_LN2_F 0.693147180559945309417f
    #define M_LN10_F 2.30258509299404568402f
    #define M_PI_F 3.14159265358979323846f
    #define M_PI_2_F 1.57079632679489661923f
    #define M_PI_4_F 0.785398163397448309616f
    #define M_1_PI_F 0.318309886183790671538f
    #define M_2_PI_F 0.636619772367581343076f
    #define M_SQRT2_F 1.41421356237309504880f
    #define M_SQRT1_2_F 0.707106781186547524401f
    #define M_PI_H 3.14159265358979323846h

    """

    /// Structures Metal's API and its sources share.
    static let structures = """
    struct MTLDrawPrimitivesIndirectArguments { uint vertexCount; uint instanceCount; uint vertexStart; uint baseInstance; };
    struct MTLDrawIndexedPrimitivesIndirectArguments { uint indexCount; uint instanceCount; uint indexStart; int baseVertex; uint baseInstance; };
    struct MTLDispatchThreadgroupsIndirectArguments { uint threadgroupsPerGrid[3]; };

    """

    /// The whole header. `fastMath` picks the operations unqualified names
    /// mean, as MTLCompileOptions.fastMathEnabled does.
    static func text(fastMath: Bool) -> String { fastMath ? fast : precise }

    private static let fast = make(fastMath: true), precise = make(fastMath: false)

    private static func make(fastMath: Bool) -> String {
        var out = prologue
        for n in 2...4 { vector(n, &out) }
        out += packed
        out += typedefs()
        out += matrices
        out += operations(fastMath: fastMath)
        out += samplers
        for kind in kinds { texture(kind, &out) }
        out += textureBuffer
        out += atomics
        out += "}\n"
        return out
    }

    private static let prologue = """
    #pragma once
    #define TKP_INLINE inline __attribute__((always_inline))
    #define TKP_PURE __attribute__((const))
    #define TKP_GPU __attribute__((convergent))
    #define TKP_ARITH(S) typename _impl::enable<_impl::arith<S>::value, int>::type = 0
    typedef unsigned int uint; typedef unsigned short ushort; typedef unsigned char uchar;
    typedef unsigned long ulong; typedef _Float16 half; typedef __SIZE_TYPE__ size_t;
    typedef __PTRDIFF_TYPE__ ptrdiff_t; typedef unsigned long uintptr_t; typedef long intptr_t;
    typedef signed char int8_t; typedef uchar uint8_t; typedef short int16_t; typedef ushort uint16_t;
    typedef int int32_t; typedef uint uint32_t; typedef long int64_t; typedef ulong uint64_t;
    namespace metal {
    using ::size_t; using ::uint8_t; using ::uint16_t; using ::uint32_t; using ::int8_t; using ::int16_t; using ::int32_t;
    template<class T, int N> struct vec;
    template<class T, int N> struct packed_vec;
    template<class T, int C, int R> struct matrix;
    template<class A, class B> struct is_same { static constexpr bool value = false; };
    template<class A> struct is_same<A, A> { static constexpr bool value = true; };
    template<bool B, class T = void> struct enable_if {}; template<class T> struct enable_if<true, T> { typedef T type; };
    template<bool B, class T = void> using enable_if_t = typename enable_if<B, T>::type;
    template<bool B, class T, class F> struct conditional { typedef T type; }; template<class T, class F> struct conditional<false, T, F> { typedef F type; };
    template<bool B, class T, class F> using conditional_t = typename conditional<B, T, F>::type;
    template<class A, class B> constexpr bool is_same_v = is_same<A, B>::value;
    template<class T> struct remove_cv { typedef T type; }; template<class T> struct remove_cv<const T> { typedef T type; };
    template<class T> struct remove_reference { typedef T type; }; template<class T> struct remove_reference<T &> { typedef T type; };
    namespace _impl {
    template<bool B, class T> struct enable {}; template<class T> struct enable<true, T> { typedef T type; };
    template<class T> struct arith { enum { value = 0, code = 0 }; };
    #define TKP_SCALAR(T, CODE) template<> struct arith<T> { enum { value = 1, code = CODE }; };
    TKP_SCALAR(float, 1) TKP_SCALAR(half, 2) TKP_SCALAR(int, 3) TKP_SCALAR(uint, 4) TKP_SCALAR(short, 5)
    TKP_SCALAR(ushort, 6) TKP_SCALAR(char, 7) TKP_SCALAR(signed char, 7) TKP_SCALAR(uchar, 8) TKP_SCALAR(bool, 9)
    TKP_SCALAR(long, 10) TKP_SCALAR(ulong, 11)
    // What an interface or buffer field is: a scalar's code * 16 + its lanes.
    template<class T> struct shape { enum { code = arith<T>::code * 16 + 1, count = 0 }; };
    template<class T> struct shape<const T> : shape<T> {};
    template<class T, int N> struct shape<vec<T, N>> { enum { code = arith<T>::code * 16 + N, count = 0 }; };
    template<class T, size_t N> struct shape<T[N]> { enum { code = shape<T>::code, count = N }; };
    template<class T> struct extent { enum { size = sizeof(T), align = alignof(T) }; };
    template<> struct extent<void> { enum { size = 1, align = 1 }; };
    template<> struct extent<const void> { enum { size = 1, align = 1 }; };
    // The type a function of floats takes an argument as.
    template<class T> struct real { typedef float type; }; template<> struct real<half> { typedef half type; };
    template<class T, class S, TKP_ARITH(S)> TKP_INLINE void put(T *&p, S s) { *p++ = T(s); }
    template<class T, class U> TKP_INLINE void put(T *&p, const vec<U, 2> &o) { p[0] = T(o.v[0]); p[1] = T(o.v[1]); p += 2; }
    template<class T, class U> TKP_INLINE void put(T *&p, const vec<U, 3> &o) { p[0] = T(o.v[0]); p[1] = T(o.v[1]); p[2] = T(o.v[2]); p += 3; }
    template<class T, class U, int N> TKP_INLINE void put(T *&p, const packed_vec<U, N> &o) { put(p, vec<U, N>(o)); }
    template<class T> TKP_INLINE void fill(T *) {}
    template<class T, class A, class... R> TKP_INLINE void fill(T *p, const A &a, const R &... r) { put(p, a); fill(p, r...); }
    }

    """

    private static func vector(_ n: Int, _ out: inout String) {
        let lanes = (0..<n).map(String.init)
        func each(_ f: (String) -> String, _ separator: String = ", ") -> String { lanes.map(f).joined(separator: separator) }
        out += """
        template<class T> struct vec<T, \(n)> {
        typedef T raw __attribute__((ext_vector_type(\(n)))); raw v;
        TKP_INLINE vec() = default;
        TKP_INLINE constexpr vec(raw r) : v(r) {}
        template<class S, TKP_ARITH(S)> TKP_INLINE constexpr vec(S s) : v{\(each { _ in "T(s)" })} {}
        template<class U, class = typename _impl::enable<!is_same<T, U>::value, int>::type> TKP_INLINE explicit vec(const vec<U, \(n)> &o) : v(__builtin_convertvector(o.v, raw)) {}
        TKP_INLINE constexpr vec(\(each { "T a\($0)" })) : v{\(each { "a\($0)" })} {}
        template<class A, class B, class... R, class = typename _impl::enable<(sizeof...(R) + 2 < \(n)), int>::type>
        TKP_INLINE vec(const A &a, const B &b, const R &... r) { T t[\(n)]; _impl::fill(t, a, b, r...); v = raw{\(each { "t[\($0)]" })}; }
        TKP_INLINE T operator[](size_t i) const { return v[i]; }
        TKP_INLINE T &operator[](size_t i) { return ((T *)this)[i]; }
        TKP_INLINE vec operator-() const { return vec(-v); }
        TKP_INLINE vec operator+() const { return *this; }
        TKP_INLINE vec operator~() const { return vec(~v); }
        TKP_INLINE vec<bool, \(n)> operator!() const { return vec<bool, \(n)>(\(each { "!v[\($0)]" })); }
        TKP_INLINE vec &operator++() { v = v + T(1); return *this; }
        TKP_INLINE vec &operator--() { v = v - T(1); return *this; }

        """
        for op in ["+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>"] {
            out += "TKP_INLINE friend vec operator\(op)(vec a, vec b) { return vec(a.v \(op) b.v); }\n"
            out += "TKP_INLINE vec &operator\(op)=(vec b) { v = v \(op) b.v; return *this; }\n"
        }
        for op in ["==", "!=", "<", ">", "<=", ">=", "&&", "||"] {
            out += "TKP_INLINE friend vec<bool, \(n)> operator\(op)(vec a, vec b) { return vec<bool, \(n)>(\(each { "bool(a.v[\($0)] \(op) b.v[\($0)])" })); }\n"
        }
        for letters in [Array("xyzw"), Array("rgba")] {
            var picks: [[Int]] = [[]]
            for _ in 1...4 {
                picks = picks.flatMap { pick in (0..<n).map { pick + [$0] } }
                for pick in picks {
                    let name = String(pick.map { letters[$0] }), k = pick.count
                    let type = k == 1 ? "T" : "vec<T, \(k)>"
                    let get = k == 1 ? "v[\(pick[0])]" : "\(type)(__builtin_shufflevector(v, v, \(pick.map(String.init).joined(separator: ", "))))"
                    out += "TKP_INLINE \(type) _g\(name)() const { return \(get); } "
                    if Set(pick).count == k {
                        let set = k == 1 ? "v[\(pick[0])] = a;" : pick.enumerated().map { "v[\($0.element)] = a.v[\($0.offset)];" }.joined(separator: " ")
                        out += "TKP_INLINE void _s\(name)(\(type) a) { \(set) } __declspec(property(get = _g\(name), put = _s\(name))) \(type) \(name);\n"
                    } else {
                        out += "__declspec(property(get = _g\(name))) \(type) \(name);\n"
                    }
                }
            }
        }
        out += "};\n"
    }

    /// Vectors with the size and alignment of their elements.
    private static let packed = """
    template<class T> struct packed_vec<T, 2> { T x, y;
    TKP_INLINE packed_vec() = default; TKP_INLINE packed_vec(vec<T, 2> a) : x(a.v[0]), y(a.v[1]) {} TKP_INLINE packed_vec(T a, T b) : x(a), y(b) {}
    TKP_INLINE operator vec<T, 2>() const { return vec<T, 2>(x, y); }
    TKP_INLINE T operator[](size_t i) const { return (&x)[i]; } TKP_INLINE T &operator[](size_t i) { return (&x)[i]; } };
    template<class T> struct packed_vec<T, 3> { T x, y, z;
    TKP_INLINE packed_vec() = default; TKP_INLINE packed_vec(vec<T, 3> a) : x(a.v[0]), y(a.v[1]), z(a.v[2]) {} TKP_INLINE packed_vec(T a, T b, T c) : x(a), y(b), z(c) {}
    TKP_INLINE operator vec<T, 3>() const { return vec<T, 3>(x, y, z); }
    TKP_INLINE T operator[](size_t i) const { return (&x)[i]; } TKP_INLINE T &operator[](size_t i) { return (&x)[i]; } };
    template<class T> struct packed_vec<T, 4> { T x, y, z, w;
    TKP_INLINE packed_vec() = default; TKP_INLINE packed_vec(vec<T, 4> a) : x(a.v[0]), y(a.v[1]), z(a.v[2]), w(a.v[3]) {} TKP_INLINE packed_vec(T a, T b, T c, T d) : x(a), y(b), z(c), w(d) {}
    TKP_INLINE operator vec<T, 4>() const { return vec<T, 4>(x, y, z, w); }
    TKP_INLINE T operator[](size_t i) const { return (&x)[i]; } TKP_INLINE T &operator[](size_t i) { return (&x)[i]; } };

    """

    static let scalars = ["bool", "char", "uchar", "short", "ushort", "int", "uint", "long", "ulong", "half", "float"]

    private static func typedefs() -> String {
        var out = "", using = ""
        for t in scalars {
            for n in 2...4 {
                out += "typedef metal::vec<\(t), \(n)> \(t)\(n); typedef metal::packed_vec<\(t), \(n)> packed_\(t)\(n);\n"
                using += "using ::\(t)\(n); using ::packed_\(t)\(n); "
            }
        }
        for t in ["half", "float"] {
            for c in 2...4 {
                for r in 2...4 {
                    out += "typedef metal::matrix<\(t), \(c), \(r)> \(t)\(c)x\(r);\n"
                    using += "using ::\(t)\(c)x\(r); "
                }
            }
        }
        return "}\n" + out + "namespace metal {\n" + using + "\n"
    }

    private static let matrices: String = {
        var out = ""
        for c in 2...4 {
            let columns = (0..<c)
            func each(_ f: (Int) -> String, _ separator: String = ", ") -> String { columns.map(f).joined(separator: separator) }
            out += """
            template<class T, int R> struct matrix<T, \(c), R> { typedef vec<T, R> column; column c[\(c)];
            TKP_INLINE matrix() = default;
            TKP_INLINE matrix(\(each { "column a\($0)" })) : c{\(each { "a\($0)" })} {}
            template<class S, TKP_ARITH(S)> TKP_INLINE explicit matrix(S s) { \(each({ "c[\($0)] = column(T(0)); if (\($0) < R) c[\($0)].v[\($0) < R ? \($0) : 0] = T(s);" }, " ")) }
            template<class U> TKP_INLINE explicit matrix(const matrix<U, \(c), R> &o) : c{\(each { "column(o.c[\($0)])" })} {}
            template<class... S, class = typename _impl::enable<sizeof...(S) == \(c) * R, int>::type> TKP_INLINE matrix(S... s) { T t[] = { T(s)... }; for (int i = 0; i < \(c); i++) for (int j = 0; j < R; j++) c[i].v[j] = t[i * R + j]; }
            TKP_INLINE column &operator[](size_t i) { return c[i]; }
            TKP_INLINE const column &operator[](size_t i) const { return c[i]; }
            TKP_INLINE friend matrix operator+(const matrix &a, const matrix &b) { return matrix(\(each { "a.c[\($0)] + b.c[\($0)]" })); }
            TKP_INLINE friend matrix operator-(const matrix &a, const matrix &b) { return matrix(\(each { "a.c[\($0)] - b.c[\($0)]" })); }
            TKP_INLINE friend matrix operator*(const matrix &a, T s) { return matrix(\(each { "a.c[\($0)] * s" })); }
            TKP_INLINE friend matrix operator*(T s, const matrix &a) { return a * s; }
            TKP_INLINE friend column operator*(const matrix &m, const vec<T, \(c)> &v) { return \(each({ "m.c[\($0)] * v.v[\($0)]" }, " + ")); }
            TKP_INLINE friend vec<T, \(c)> operator*(const vec<T, R> &v, const matrix &m) { return vec<T, \(c)>(\(each { "_impl::dot(v, m.c[\($0)])" })); }
            };
            template<class T, int R, int K> TKP_INLINE matrix<T, K, R> operator*(const matrix<T, \(c), R> &a, const matrix<T, K, \(c)> &b) { matrix<T, K, R> m; for (int i = 0; i < K; i++) m.c[i] = a * b.c[i]; return m; }
            template<class T, int R> TKP_INLINE matrix<T, R, \(c)> transpose(const matrix<T, \(c), R> &a) { matrix<T, R, \(c)> m; for (int i = 0; i < R; i++) for (int j = 0; j < \(c); j++) m.c[i].v[j] = a.c[j].v[i]; return m; }

            """
        }
        // operator*(v, m) names _impl::dot, which has to come first.
        return """
        namespace _impl {
        template<class T, int N> TKP_INLINE T dot(const vec<T, N> &a, const vec<T, N> &b);
        }

        """ + out + """
        template<class T> TKP_INLINE T determinant(const matrix<T, 2, 2> &m) { return m.c[0].v[0] * m.c[1].v[1] - m.c[0].v[1] * m.c[1].v[0]; }
        template<class T> TKP_INLINE T determinant(const matrix<T, 3, 3> &m) { return _impl::dot(m.c[0], cross(m.c[1], m.c[2])); }

        """
    }()

    // MARK: Operations

    /// A type an operation is declared for: its C++ name, its lanes, and how
    /// the operation's name spells it.
    private static func forms(_ type: String, _ code: String) -> [(type: String, code: String)] {
        [(type, code)] + (2...4).map { ("vec<\(type), \($0)>::raw", "v\($0)\(code)") }
    }

    private static func operations(fastMath: Bool) -> String {
        let one = ["acos", "acosh", "asin", "asinh", "atan", "atanh", "ceil", "cos", "cosh", "cospi", "exp", "exp2", "exp10",
                   "fabs", "floor", "fract", "log", "log2", "log10", "rint", "round", "rsqrt", "saturate", "sin", "sinh",
                   "sinpi", "sqrt", "tan", "tanh", "tanpi", "trunc"]
        let two = ["atan2", "fmax", "fmin", "fmod", "pow", "powr"]
        let three = ["clamp", "fmedian3", "fmax3", "fmin3"]
        /// Those with one form, fast or not.
        let single = [("sign", 1), ("fma", 3), ("mix", 3), ("nextafter", 2)]
        let float = forms("float", "f32"), half = forms("half", "f16")
        func arguments(_ type: String, _ count: Int) -> String { Array(repeating: type, count: count).joined(separator: ", ") }

        var out = "namespace _air {\n"
        func declare(_ name: String, _ type: String, _ count: Int, _ symbol: String, attribute: String = "__attribute__((const))") {
            out += "\(attribute) \(type) \(name)(\(arguments(type, count))) __asm__(\"air.\(symbol)\");\n"
        }
        for (names, count) in [(one, 1), (two, 2), (three, 3)] {
            for name in names {
                for form in float {
                    declare("fast_" + name, form.type, count, "fast_\(name).\(form.code)")
                    declare(name, form.type, count, "\(name).\(form.code)")
                }
                for form in half {
                    declare("fast_" + name, form.type, count, "\(name).\(form.code)")
                    // One symbol under two names is two declarations of it.
                    declare(name, form.type, count, "\(name).\(form.code)")
                }
            }
        }
        for (name, count) in single {
            for form in float + half { declare(name, form.type, count, "\(name).\(form.code)") }
        }
        for form in (float + half) {
            for name in ["dfdx", "dfdy", "fwidth"] {
                declare(name, form.type, 1, "\(name).\(form.code)", attribute: "TKP_PURE TKP_GPU")
            }
        }
        for (type, code) in [("float", "f32"), ("half", "f16")] {
            for n in 2...4 {
                out += "TKP_PURE \(type) dot(vec<\(type), \(n)>::raw, vec<\(type), \(n)>::raw) __asm__(\"air.dot.v\(n)\(code)\");\n"
            }
        }
        for (type, code, sign) in [("char", "i8", "s"), ("uchar", "i8", "u"), ("short", "i16", "s"), ("ushort", "i16", "u"),
                                   ("int", "i32", "s"), ("uint", "i32", "u"), ("long", "i64", "s"), ("ulong", "i64", "u")] {
            for form in forms(type, code) {
                for (name, count) in [("abs", 1), ("min", 2), ("max", 2), ("clamp", 3), ("mul_hi", 2), ("abs_diff", 2),
                                      ("add_sat", 2), ("sub_sat", 2), ("hadd", 2), ("rhadd", 2), ("mad_hi", 3), ("mad_sat", 3),
                                      ("mad24", 3), ("mul24", 2)]
                where name != "abs" || sign == "s" {
                    declare(name, form.type, count, "\(name).\(sign).\(form.code)")
                }
                for (name, count) in [("popcount", 1), ("reverse_bits", 1), ("rotate", 2)] {
                    declare(name, form.type, count, "\(name).\(form.code)")
                }
                // Their flag says whether a zero is undefined.
                for name in ["clz", "ctz"] { out += "TKP_PURE \(form.type) \(name)(\(form.type), bool) __asm__(\"air.\(name).\(form.code)\");\n" }
                out += "TKP_PURE \(form.type) extract_bits(\(form.type), uint, uint) __asm__(\"air.extract_bits.\(sign).\(form.code)\");\n"
                out += "TKP_PURE \(form.type) insert_bits(\(form.type), \(form.type), uint, uint) __asm__(\"air.insert_bits.\(sign).\(form.code)\");\n"
            }
        }
        for (name, symbol, count, type) in packings {
            out += "TKP_PURE \(type) pack_\(name)(vec<float, \(count)>::raw) __asm__(\"air.pack.\(symbol).v\(count)f32\");\n"
            out += "TKP_PURE vec<float, \(count)>::raw unpack_\(name)(\(type)) __asm__(\"air.unpack.\(symbol).v\(count)f32\");\n"
        }
        for (type, code) in [("float", ".f32"), ("half", ".f16"), ("int", ".s.i32"), ("uint", ".u.i32"), ("short", ".s.i16"), ("ushort", ".u.i16"),
                             ("char", ".s.i8"), ("uchar", ".u.i8")] {
            let dot = code.lastIndex(of: ".")!
            for lanes in 1...4 {
                let raw = lanes == 1 ? type : "vec<\(type), \(lanes)>::raw"
                let symbol = lanes == 1 ? code : code[..<dot] + ".v\(lanes)" + code[code.index(after: dot)...]
                if type == "float" || type == "half" {
                    let exponent = lanes == 1 ? "int" : "vec<int, \(lanes)>::raw"
                    let plain = "TKP_PURE \(raw) ldexp(\(raw), \(exponent)) __asm__(\"air.ldexp\(symbol)\");\n"
                    out += plain
                    out += type == "half" ? plain.replacingAll(" ldexp(", " fast_ldexp(")
                        : "TKP_PURE \(raw) fast_ldexp(\(raw), \(exponent)) __asm__(\"air.fast_ldexp\(symbol)\");\n"
                }
                for group in ["simd", "quad"] {
                    for name in reductions + (code.utf8.count > 4 ? bitReductions : []) {
                        out += "TKP_GPU \(raw) \(group)_\(name)(\(raw)) __asm__(\"air.\(group)_\(name)\(symbol)\");\n"
                    }
                    for name in moves {
                        out += "TKP_GPU \(raw) \(group)_\(name)(\(raw), ushort) __asm__(\"air.\(group)_\(name)\(symbol)\");\n"
                    }
                }
            }
        }
        for group in ["simd", "quad"] {
            for name in ["any", "all"] { out += "TKP_GPU bool \(group)_\(name)(bool) __asm__(\"air.\(group)_\(name)\");\n" }
            out += "TKP_GPU bool \(group)_is_first() __asm__(\"air.\(group)_is_first\");\n"
        }
        out += """
        TKP_GPU void discard_fragment() __asm__("air.discard_fragment");
        TKP_GPU void wg_barrier(uint, uint) __asm__("air.wg.barrier");
        TKP_GPU void simdgroup_barrier(uint, uint) __asm__("air.simdgroup.barrier");
        TKP_PURE uint get_num_samples(uint) __asm__("air.get_num_samples.i32");
        TKP_PURE vec<float, 2>::raw get_sample_position(uint, uint) __asm__("air.get_sample_position.v2f32");
        }
        namespace _impl {
        template<class T, int N> TKP_INLINE T dot(const vec<T, N> &a, const vec<T, N> &b) { return _air::dot(a.v, b.v); }
        template<class R, class A> struct either { typedef R type; };
        }

        """

        // Each function of floats: on vectors, on vectors and scalars mixed,
        // and on scalars, where an integer counts as a float.
        func wrap(_ name: String, _ count: Int, _ call: String) -> String {
            let v = "vec<T, N>"
            switch count {
            case 1:
                return """
                template<class T, int N> TKP_INLINE \(v) \(name)(\(v) a) { return \(v)(_air::\(call)(a.v)); }
                template<class S, TKP_ARITH(S)> TKP_INLINE typename _impl::real<S>::type \(name)(S a) { typedef typename _impl::real<S>::type R; return _air::\(call)(R(a)); }

                """
            case 2:
                return """
                template<class T, int N> TKP_INLINE \(v) \(name)(\(v) a, \(v) b) { return \(v)(_air::\(call)(a.v, b.v)); }
                template<class T, int N, class S, TKP_ARITH(S)> TKP_INLINE \(v) \(name)(\(v) a, S b) { return \(name)(a, \(v)(b)); }
                template<class T, int N, class S, TKP_ARITH(S)> TKP_INLINE \(v) \(name)(S a, \(v) b) { return \(name)(\(v)(a), b); }
                template<class S, class U, TKP_ARITH(S), TKP_ARITH(U)> TKP_INLINE typename _impl::real<decltype(S() + U())>::type \(name)(S a, U b) { typedef typename _impl::real<decltype(S() + U())>::type R; return _air::\(call)(R(a), R(b)); }

                """
            default:
                return """
                template<class T, int N> TKP_INLINE \(v) \(name)(\(v) a, \(v) b, \(v) c) { return \(v)(_air::\(call)(a.v, b.v, c.v)); }
                template<class T, int N, class S, TKP_ARITH(S)> TKP_INLINE \(v) \(name)(\(v) a, \(v) b, S c) { return \(name)(a, b, \(v)(c)); }
                template<class T, int N, class S, class U, TKP_ARITH(S), TKP_ARITH(U)> TKP_INLINE \(v) \(name)(\(v) a, S b, U c) { return \(name)(a, \(v)(b), \(v)(c)); }
                template<class S, class U, class W, TKP_ARITH(S), TKP_ARITH(U), TKP_ARITH(W)> TKP_INLINE typename _impl::real<decltype(S() + U() + W())>::type \(name)(S a, U b, W c) { typedef typename _impl::real<decltype(S() + U() + W())>::type R; return _air::\(call)(R(a), R(b), R(c)); }

                """
            }
        }
        /// min, max, clamp and abs, which take integers as integers.
        func wrapAny(_ name: String, _ count: Int, real: String, integer: String) -> String {
            let names = (0..<count).map { ["a", "b", "c"][$0] }
            func call(_ f: (String) -> String) -> String { "_impl::\(name)_(\(names.map(f).joined(separator: ", ")))" }
            var text = "}\nnamespace _impl {\n"
            for form in float + half + ["char", "uchar", "short", "ushort", "int", "uint", "long", "ulong"].flatMap({ forms($0, "") }) {
                let isReal = form.type.hasPrefix("float") || form.type.hasPrefix("half") || form.type.hasPrefix("vec<float") || form.type.hasPrefix("vec<half")
                let parameters = names.map { "\(form.type) \($0)" }.joined(separator: ", ")
                let unsigned = form.type.hasPrefix("u") || form.type.hasPrefix("vec<u")
                let body = !isReal && name == "abs" && unsigned ? "a" : "_air::\(isReal ? real : integer)(\(names.joined(separator: ", ")))"
                text += "TKP_INLINE \(form.type) \(name)_(\(parameters)) { return \(body); }\n"
            }
            text += "}\nnamespace _SPACE_ {\n"
            let v = "vec<T, N>"
            let vectors = names.map { "\(v) \($0)" }.joined(separator: ", ")
            text += "template<class T, int N> TKP_INLINE \(v) \(name)(\(vectors)) { return \(v)(\(call { "\($0).v" })); }\n"
            if count == 1 {
                text += "template<class S, TKP_ARITH(S)> TKP_INLINE S \(name)(S a) { return _impl::\(name)_(a); }\n"
            } else if count == 2 {
                text += "template<class T, int N, class S, TKP_ARITH(S)> TKP_INLINE \(v) \(name)(\(v) a, S b) { return \(name)(a, \(v)(b)); }\n"
                text += "template<class T, int N, class S, TKP_ARITH(S)> TKP_INLINE \(v) \(name)(S a, \(v) b) { return \(name)(\(v)(a), b); }\n"
                text += "template<class S, class U, TKP_ARITH(S), TKP_ARITH(U)> TKP_INLINE decltype(S() + U()) \(name)(S a, U b) { typedef decltype(S() + U()) R; return _impl::\(name)_(R(a), R(b)); }\n"
            } else {
                text += "template<class T, int N, class S, class U, TKP_ARITH(S), TKP_ARITH(U)> TKP_INLINE \(v) \(name)(\(v) a, S b, U c) { return \(name)(a, \(v)(b), \(v)(c)); }\n"
                text += "template<class S, class U, class W, TKP_ARITH(S), TKP_ARITH(U), TKP_ARITH(W)> TKP_INLINE decltype(S() + U() + W()) \(name)(S a, U b, W c) { typedef decltype(S() + U() + W()) R; return _impl::\(name)_(R(a), R(b), R(c)); }\n"
            }
            return text
        }
        /// The functions with a fast and a precise form, in one namespace.
        func family(_ space: String, fast: Bool) -> String {
            let prefix = fast ? "fast_" : ""
            var text = "namespace \(space) {\n"
            for (names, count) in [(one, 1), (two, 2)] {
                for name in names { text += wrap(name, count, prefix + name) }
            }
            for (name, call) in [("median3", "fmedian3"), ("max3", "fmax3"), ("min3", "fmin3"), ("fmedian3", "fmedian3"), ("fmax3", "fmax3"), ("fmin3", "fmin3")] { text += wrap(name, 3, prefix + call) }
            text += wrap("fma", 3, "fma") + wrap("nextafter", 2, "nextafter")
            for (name, count, real) in [("abs", 1, "fabs"), ("min", 2, "fmin"), ("max", 2, "fmax"), ("clamp", 3, "clamp")] {
                text += wrapAny(name, count, real: prefix + real, integer: name).replacingAll("_impl::\(name)_", "_impl::\(space)_\(name)_")
                    .replacingAll(" \(name)_(", " \(space)_\(name)_(").replacingAll("_SPACE_", space)
            }
            text += """
            template<class T, int N> TKP_INLINE T length(vec<T, N> a) { return sqrt(_impl::dot(a, a)); }
            template<class T, int N> TKP_INLINE T distance(vec<T, N> a, vec<T, N> b) { return length(a - b); }
            template<class T, int N> TKP_INLINE vec<T, N> normalize(vec<T, N> a) { return a * rsqrt(_impl::dot(a, a)); }
            template<class A, class B> TKP_INLINE auto divide(A a, B b) { return a / b; }
            template<class T, int N> TKP_INLINE vec<T, N> ldexp(vec<T, N> a, vec<int, N> e) { return vec<T, N>(_air::\(prefix)ldexp(a.v, e.v)); }
            TKP_INLINE float ldexp(float a, int e) { return _air::\(prefix)ldexp(a, e); } TKP_INLINE half ldexp(half a, int e) { return _air::\(prefix)ldexp(a, e); }
            TKP_INLINE float frexp(float a, int &e) { uint b = __builtin_bit_cast(uint, a); bool none = (b & 0x7f800000u) == 0; e = none ? 0 : int((b >> 23) & 255u) - 126; return none ? 0.0f : __builtin_bit_cast(float, (b & 0x807fffffu) | 0x3f000000u); }
            TKP_INLINE half frexp(half a, int &e) { return half(frexp(float(a), e)); }
            template<class T, int N> TKP_INLINE vec<T, N> frexp(vec<T, N> a, vec<int, N> &e) { vec<T, N> m; for (int i = 0; i < N; i++) { int x; m.v[i] = frexp(a.v[i], x); e.v[i] = x; } return m; }
            template<class V> TKP_INLINE V sincos(V a, V &c) { c = cos(a); return sin(a); }
            template<class V> TKP_INLINE V modf(V a, V &i) { i = trunc(a); return a - i; }
            template<class V> TKP_INLINE V fdim(V a, V b) { return max(a - b, V(0)); }
            }

            """
            return text
        }
        out += family("fast", fast: true) + family("precise", fast: false)
        out += "using namespace \(fastMath ? "fast" : "precise");\n"
        out += wrap("sign", 1, "sign") + wrap("mix", 3, "mix")
        for name in ["dfdx", "dfdy", "fwidth"] { out += wrap(name, 1, name) }
        for (name, call, count) in [("popcount", "popcount", 1), ("reverse_bits", "reverse_bits", 1),
                                    ("rotate", "rotate", 2), ("mulhi", "mul_hi", 2), ("absdiff", "abs_diff", 2), ("addsat", "add_sat", 2),
                                    ("subsat", "sub_sat", 2), ("hadd", "hadd", 2), ("rhadd", "rhadd", 2), ("madhi", "mad_hi", 3), ("madsat", "mad_sat", 3),
                                    ("mad24", "mad24", 3), ("mul24", "mul24", 2)] {
            let names = ["a", "b", "c"].prefix(count)
            out += "template<class T, int N> TKP_INLINE vec<T, N> \(name)(\(names.map { "vec<T, N> \($0)" }.joined(separator: ", "))) { return vec<T, N>(_air::\(call)(\(names.map { "\($0).v" }.joined(separator: ", ")))); }\n"
            out += "template<class S, TKP_ARITH(S)> TKP_INLINE S \(name)(\(names.map { "S \($0)" }.joined(separator: ", "))) { return _air::\(call)(\(names.joined(separator: ", "))); }\n"
        }
        for (name, _, count, type) in packings {
            // The sRGB one is named the other way round when it packs.
            let packed = name == "unorm4x8_srgb" ? "srgb_unorm4x8" : name
            out += "TKP_INLINE \(type) pack_float_to_\(packed)(vec<float, \(count)> a) { return _air::pack_\(name)(a.v); }\n"
            out += "TKP_INLINE \(type) pack_half_to_\(packed)(vec<half, \(count)> a) { return _air::pack_\(name)(vec<float, \(count)>(a).v); }\n"
            out += "TKP_INLINE vec<float, \(count)> unpack_\(name)_to_float(\(type) a) { return vec<float, \(count)>(_air::unpack_\(name)(a)); }\n"
            out += "TKP_INLINE vec<half, \(count)> unpack_\(name)_to_half(\(type) a) { return vec<half, \(count)>(unpack_\(name)_to_float(a)); }\n"
        }
        for name in ["clz", "ctz"] {
            out += "template<class T, int N> TKP_INLINE vec<T, N> \(name)(vec<T, N> a) { return vec<T, N>(_air::\(name)(a.v, false)); }\n"
            out += "template<class S, TKP_ARITH(S)> TKP_INLINE S \(name)(S a) { return _air::\(name)(a, false); }\n"
        }
        for name in ["extract_bits", "insert_bits"] {
            let more = name == "insert_bits"
            out += "template<class T, int N> TKP_INLINE vec<T, N> \(name)(vec<T, N> a\(more ? ", vec<T, N> b" : ""), uint at, uint n) { return vec<T, N>(_air::\(name)(a.v\(more ? ", b.v" : ""), at, n)); }\n"
            out += "template<class S, TKP_ARITH(S)> TKP_INLINE S \(name)(S a\(more ? ", S b" : ""), uint at, uint n) { return _air::\(name)(a\(more ? ", b" : ""), at, n); }\n"
        }
        for group in ["simd", "quad"] {
            for name in reductions + bitReductions {
                out += "template<class T, int N> TKP_INLINE vec<T, N> \(group)_\(name)(vec<T, N> a) { return vec<T, N>(_air::\(group)_\(name)(a.v)); }\n"
                out += "template<class S, TKP_ARITH(S)> TKP_INLINE S \(group)_\(name)(S a) { return _air::\(group)_\(name)(a); }\n"
            }
            for name in moves {
                out += "template<class T, int N> TKP_INLINE vec<T, N> \(group)_\(name)(vec<T, N> a, ushort b) { return vec<T, N>(_air::\(group)_\(name)(a.v, b)); }\n"
                out += "template<class S, TKP_ARITH(S)> TKP_INLINE S \(group)_\(name)(S a, ushort b) { return _air::\(group)_\(name)(a, b); }\n"
            }
            out += "TKP_INLINE bool \(group)_any(bool a) { return _air::\(group)_any(a); } TKP_INLINE bool \(group)_all(bool a) { return _air::\(group)_all(a); }\n"
            out += "TKP_INLINE bool \(group)_is_first() { return _air::\(group)_is_first(); }\n"
        }
        out += rest
        return out
    }

    /// The functions that pack a vector: name, AIR's name, lanes, and what
    /// they pack to.
    private static let packings = [
        ("unorm4x8", "unorm4x8", 4, "uint"), ("snorm4x8", "snorm4x8", 4, "uint"), ("unorm2x16", "unorm2x16", 2, "uint"),
        ("snorm2x16", "snorm2x16", 2, "uint"), ("unorm4x8_srgb", "unorm4x8.srgb", 4, "uint"), ("unorm10a2", "unorm.rgb10a2", 4, "uint"),
        ("unorm565", "unorm.rgb565", 3, "ushort"),
    ]

    /// Operations over the threads of a SIMD group or a quad.
    private static let reductions = ["sum", "product", "min", "max", "prefix_exclusive_sum", "prefix_inclusive_sum", "prefix_exclusive_product",
                                     "prefix_inclusive_product", "broadcast_first"]
    private static let bitReductions = ["and", "or", "xor"]
    private static let moves = ["broadcast", "shuffle", "shuffle_up", "shuffle_down", "shuffle_xor"]

    private static let rest = """
    template<class T, int N> TKP_INLINE T dot(vec<T, N> a, vec<T, N> b) { return _impl::dot(a, b); }
    template<class T, int N> TKP_INLINE T length_squared(vec<T, N> a) { return dot(a, a); }
    template<class T, int N> TKP_INLINE T distance_squared(vec<T, N> a, vec<T, N> b) { return length_squared(a - b); }
    template<class T> TKP_INLINE vec<T, 3> cross(vec<T, 3> a, vec<T, 3> b) { return a.yzx * b.zxy - a.zxy * b.yzx; }
    template<class T, int N> TKP_INLINE vec<T, N> reflect(vec<T, N> i, vec<T, N> n) { return i - n * (T(2) * dot(n, i)); }
    template<class T, int N> TKP_INLINE vec<T, N> refract(vec<T, N> i, vec<T, N> n, T e) { T d = dot(n, i), k = T(1) - e * e * (T(1) - d * d); return k < T(0) ? vec<T, N>(T(0)) : i * e - n * (e * d + sqrt(k)); }
    template<class T, int N> TKP_INLINE vec<T, N> faceforward(vec<T, N> n, vec<T, N> i, vec<T, N> r) { return dot(r, i) < T(0) ? n : -n; }
    template<class T> TKP_INLINE vec<T, 2> select(vec<T, 2> a, vec<T, 2> b, vec<bool, 2> c) { return vec<T, 2>(c.v[0] ? b.v[0] : a.v[0], c.v[1] ? b.v[1] : a.v[1]); }
    template<class T> TKP_INLINE vec<T, 3> select(vec<T, 3> a, vec<T, 3> b, vec<bool, 3> c) { return vec<T, 3>(c.v[0] ? b.v[0] : a.v[0], c.v[1] ? b.v[1] : a.v[1], c.v[2] ? b.v[2] : a.v[2]); }
    template<class T> TKP_INLINE vec<T, 4> select(vec<T, 4> a, vec<T, 4> b, vec<bool, 4> c) { return vec<T, 4>(c.v[0] ? b.v[0] : a.v[0], c.v[1] ? b.v[1] : a.v[1], c.v[2] ? b.v[2] : a.v[2], c.v[3] ? b.v[3] : a.v[3]); }
    template<class T> TKP_INLINE T select(T a, T b, bool c) { return c ? b : a; }
    template<class T, int N> TKP_INLINE vec<T, N> step(vec<T, N> e, vec<T, N> x) { return select(vec<T, N>(T(1)), vec<T, N>(T(0)), x < e); }
    template<class T, int N, class S, TKP_ARITH(S)> TKP_INLINE vec<T, N> step(S e, vec<T, N> x) { return step(vec<T, N>(e), x); }
    template<class S, class U, TKP_ARITH(S), TKP_ARITH(U)> TKP_INLINE typename _impl::real<decltype(S() + U())>::type step(S e, U x) { return x < e ? 0 : 1; }
    template<class V> TKP_INLINE V smoothstep(V a, V b, V x) { V t = clamp((x - a) / (b - a), V(0), V(1)); return t * t * (V(3) - V(2) * t); }
    template<class T, int N, class S, class U, TKP_ARITH(S), TKP_ARITH(U)> TKP_INLINE vec<T, N> smoothstep(S a, U b, vec<T, N> x) { return smoothstep(vec<T, N>(a), vec<T, N>(b), x); }
    TKP_INLINE bool any(bool a) { return a; } TKP_INLINE bool all(bool a) { return a; }
    TKP_INLINE bool any(vec<bool, 2> a) { return a.v[0] | a.v[1]; } TKP_INLINE bool all(vec<bool, 2> a) { return a.v[0] & a.v[1]; }
    TKP_INLINE bool any(vec<bool, 3> a) { return a.v[0] | a.v[1] | a.v[2]; } TKP_INLINE bool all(vec<bool, 3> a) { return a.v[0] & a.v[1] & a.v[2]; }
    TKP_INLINE bool any(vec<bool, 4> a) { return a.v[0] | a.v[1] | a.v[2] | a.v[3]; } TKP_INLINE bool all(vec<bool, 4> a) { return a.v[0] & a.v[1] & a.v[2] & a.v[3]; }
    template<class T, class U> TKP_INLINE T as_type(const U &u) { static_assert(sizeof(T) == sizeof(U), "as_type between sizes"); return __builtin_bit_cast(T, u); }
    // On the bits, as fast math takes NaN and infinity not to be.
    namespace _impl {
    TKP_INLINE uint bits(float a) { return __builtin_bit_cast(uint, a) & 0x7fffffffu; } TKP_INLINE uint bits(half a) { return uint(__builtin_bit_cast(ushort, a) & 0x7fff) << 13; }
    template<class T> struct infinite { enum : uint { value = 0x7f800000u }; }; template<> struct infinite<half> { enum : uint { value = 0x7c00u << 13 }; };
    TKP_INLINE bool nan(float a) { return bits(a) > infinite<float>::value; } TKP_INLINE bool nan(half a) { return bits(a) > infinite<half>::value; }
    TKP_INLINE bool inf(float a) { return bits(a) == infinite<float>::value; } TKP_INLINE bool inf(half a) { return bits(a) == infinite<half>::value; }
    TKP_INLINE bool finite(float a) { return bits(a) < infinite<float>::value; } TKP_INLINE bool finite(half a) { return bits(a) < infinite<half>::value; }
    }
    #define TKP_TEST(NAME, CALL) TKP_INLINE bool NAME(float a) { return _impl::CALL(a); } TKP_INLINE bool NAME(half a) { return _impl::CALL(a); } \\
    template<class T> TKP_INLINE vec<bool, 2> NAME(vec<T, 2> a) { return vec<bool, 2>(_impl::CALL(a.v[0]), _impl::CALL(a.v[1])); } \\
    template<class T> TKP_INLINE vec<bool, 3> NAME(vec<T, 3> a) { return vec<bool, 3>(_impl::CALL(a.v[0]), _impl::CALL(a.v[1]), _impl::CALL(a.v[2])); } \\
    template<class T> TKP_INLINE vec<bool, 4> NAME(vec<T, 4> a) { return vec<bool, 4>(_impl::CALL(a.v[0]), _impl::CALL(a.v[1]), _impl::CALL(a.v[2]), _impl::CALL(a.v[3])); }
    TKP_TEST(isnan, nan) TKP_TEST(isinf, inf) TKP_TEST(isfinite, finite)
    TKP_INLINE float copysign(float a, float b) { return as_type<float>((as_type<uint>(a) & 0x7fffffffu) | (as_type<uint>(b) & 0x80000000u)); }
    template<int N> TKP_INLINE vec<float, N> copysign(vec<float, N> a, vec<float, N> b) { return as_type<vec<float, N>>((as_type<vec<uint, N>>(a) & 0x7fffffffu) | (as_type<vec<uint, N>>(b) & 0x80000000u)); }
    TKP_INLINE void discard_fragment() { _air::discard_fragment(); }
    enum class mem_flags : uint { mem_none = 0, mem_device = 1, mem_threadgroup = 2, mem_texture = 4 };
    TKP_INLINE mem_flags operator|(mem_flags a, mem_flags b) { return mem_flags(uint(a) | uint(b)); }
    TKP_INLINE void threadgroup_barrier(mem_flags f) { _air::wg_barrier(uint(f), 1); }
    TKP_INLINE void simdgroup_barrier(mem_flags f) { _air::simdgroup_barrier(uint(f), 1); }
    TKP_INLINE uint get_num_samples() { return _air::get_num_samples(0); }
    TKP_INLINE vec<float, 2> get_sample_position(uint i) { return vec<float, 2>(_air::get_sample_position(i, 0)); }

    """

    // MARK: Samplers and textures

    /// A sampler in the source is 64 bits: from bit 0, three address modes of
    /// 3 bits, the magnify and minify filters, the mip filter, then whether
    /// coordinates are pixels, the comparison, anisotropy less one, the level
    /// range as halves, the border colour, and bit 63 set.
    private static let samplers = """
    enum class access { sample, read, write, read_write };
    enum class coord { normalized, pixel }; enum class filter { nearest, linear, bicubic }; enum class min_filter { nearest, linear, bicubic };
    enum class mag_filter { nearest, linear, bicubic }; enum class mip_filter { none, nearest, linear };
    enum class address { clamp_to_zero = 0, clamp_to_border = 0, clamp_to_edge = 1, repeat = 2, mirrored_repeat = 3 };
    enum class s_address { clamp_to_zero = 0, clamp_to_border = 0, clamp_to_edge = 1, repeat = 2, mirrored_repeat = 3 };
    enum class t_address { clamp_to_zero = 0, clamp_to_border = 0, clamp_to_edge = 1, repeat = 2, mirrored_repeat = 3 };
    enum class r_address { clamp_to_zero = 0, clamp_to_border = 0, clamp_to_edge = 1, repeat = 2, mirrored_repeat = 3 };
    enum class compare_func { less = 1, less_equal, greater, greater_equal, equal, not_equal, always, never };
    enum class border_color { transparent_black, opaque_black, opaque_white };
    enum class component { x, y, z, w };
    struct max_anisotropy { int v; constexpr max_anisotropy(int a) : v(a) {} };
    struct lod_clamp { float lo, hi; constexpr lod_clamp(float a, float b) : lo(a), hi(b) {} };
    namespace _impl {
    constexpr ulong field(ulong b, int at, int width, ulong v) { return (b & ~(((1ul << width) - 1) << at)) | (v << at); }
    constexpr ulong lod(float v) { return __builtin_bit_cast(ushort, half(v > 65504.0f ? 65504.0f : v)); }
    constexpr ulong set(ulong b, address v) { return field(b, 0, 9, ulong(v) * 0x49); }
    constexpr ulong set(ulong b, s_address v) { return field(b, 0, 3, ulong(v)); }
    constexpr ulong set(ulong b, t_address v) { return field(b, 3, 3, ulong(v)); }
    constexpr ulong set(ulong b, r_address v) { return field(b, 6, 3, ulong(v)); }
    constexpr ulong set(ulong b, filter v) { return field(b, 9, 4, ulong(v) * 5); }
    constexpr ulong set(ulong b, mag_filter v) { return field(b, 9, 2, ulong(v)); }
    constexpr ulong set(ulong b, min_filter v) { return field(b, 11, 2, ulong(v)); }
    constexpr ulong set(ulong b, mip_filter v) { return field(b, 13, 2, ulong(v)); }
    constexpr ulong set(ulong b, coord v) { return field(b, 15, 1, ulong(v)); }
    constexpr ulong set(ulong b, compare_func v) { return field(b, 16, 4, ulong(v)); }
    constexpr ulong set(ulong b, max_anisotropy v) { return field(b, 20, 4, ulong(v.v - 1)); }
    constexpr ulong set(ulong b, lod_clamp v) { return field(field(b, 24, 16, lod(v.lo)), 40, 16, lod(v.hi)); }
    constexpr ulong set(ulong b, border_color v) { return field(b, 56, 2, ulong(v)); }
    constexpr ulong sampler_bits(ulong b) { return b; }
    template<class A, class... R> constexpr ulong sampler_bits(ulong b, A a, R... r) { return sampler_bits(set(b, a), r...); }
    template<class... A> constexpr ulong sampler_state(A... a) { return sampler_bits(0x807bff0000080049ul, a...); }
    struct _sampler_t;
    }
    struct sampler { typedef const __attribute__((address_space(2))) _impl::_sampler_t *handle_t; handle_t h; TKP_INLINE sampler() = default; TKP_INLINE explicit constexpr sampler(handle_t a) : h(a) {} };
    struct level { float v; TKP_INLINE explicit level(float a) : v(a) {} };
    struct bias { float v; TKP_INLINE explicit bias(float a) : v(a) {} };
    struct min_lod_clamp { float v; TKP_INLINE explicit min_lod_clamp(float a) : v(a) {} };
    struct gradient2d { float2 x, y; TKP_INLINE gradient2d(float2 a, float2 b) : x(a), y(b) {} };
    struct gradient3d { float3 x, y; TKP_INLINE gradient3d(float3 a, float3 b) : x(a), y(b) {} };
    struct gradientcube { float3 x, y; TKP_INLINE gradientcube(float3 a, float3 b) : x(a), y(b) {} };
    namespace _impl {
    // How a level is chosen: given or biased, by what, and the least one.
    struct lod_t { bool given; float value, least;
    TKP_INLINE lod_t() : given(false), value(0), least(0) {} TKP_INLINE lod_t(level l) : given(true), value(l.v), least(0) {}
    TKP_INLINE lod_t(bias b) : given(false), value(b.v), least(0) {} TKP_INLINE lod_t(min_lod_clamp m) : given(false), value(0), least(m.v) {} };
    }

    """

    private struct Kind {
        var name: String, symbol: String
        /// The lanes of its coordinates, and of a texel's address.
        var coord: Int, texel: Int
        var array = false, face = false, offset = true, depth = false, samples = false
        var gradient: String?
        /// get_width, get_height and get_depth.
        var sizes = 2
    }

    private static let kinds: [Kind] = [
        Kind(name: "texture1d", symbol: "texture_1d", coord: 1, texel: 1, sizes: 1),
        Kind(name: "texture1d_array", symbol: "texture_1d_array", coord: 1, texel: 1, array: true, sizes: 1),
        Kind(name: "texture2d", symbol: "texture_2d", coord: 2, texel: 2, gradient: "gradient2d"),
        Kind(name: "texture2d_array", symbol: "texture_2d_array", coord: 2, texel: 2, array: true, gradient: "gradient2d"),
        Kind(name: "texturecube", symbol: "texture_cube", coord: 3, texel: 2, face: true, offset: false, gradient: "gradientcube"),
        Kind(name: "texturecube_array", symbol: "texture_cube_array", coord: 3, texel: 2, array: true, face: true, offset: false, gradient: "gradientcube"),
        Kind(name: "texture3d", symbol: "texture_3d", coord: 3, texel: 3, gradient: "gradient3d", sizes: 3),
        Kind(name: "texture2d_ms", symbol: "texture_2d_ms", coord: 2, texel: 2, samples: true),
        Kind(name: "texture2d_ms_array", symbol: "texture_2d_ms_array", coord: 2, texel: 2, array: true, samples: true),
        Kind(name: "depth2d", symbol: "depth_2d", coord: 2, texel: 2, depth: true, gradient: "gradient2d"),
        Kind(name: "depth2d_array", symbol: "depth_2d_array", coord: 2, texel: 2, array: true, depth: true, gradient: "gradient2d"),
        Kind(name: "depthcube", symbol: "depth_cube", coord: 3, texel: 2, face: true, offset: false, depth: true, gradient: "gradientcube"),
        Kind(name: "depthcube_array", symbol: "depth_cube_array", coord: 3, texel: 2, array: true, face: true, offset: false, depth: true, gradient: "gradientcube"),
        Kind(name: "depth2d_ms", symbol: "depth_2d_ms", coord: 2, texel: 2, depth: true, samples: true),
        Kind(name: "depth2d_ms_array", symbol: "depth_2d_ms_array", coord: 2, texel: 2, array: true, depth: true, samples: true),
    ]

    private static func texture(_ kind: Kind, _ out: inout String) {
        func raw(_ type: String, _ lanes: Int) -> String { lanes == 1 ? type : "vec<\(type), \(lanes)>::raw" }
        func type(_ type: String, _ lanes: Int) -> String { lanes == 1 ? type : "vec<\(type), \(lanes)>" }
        func value(_ name: String, _ lanes: Int) -> String { lanes == 1 ? name : name + ".v" }
        let coord = type("float", kind.coord), ops = "_impl::\(kind.name)_ops<T>"
        let depthFlag = kind.depth ? "uint, " : "", depthValue = kind.depth ? "1, " : ""
        let elements = kind.depth ? [("float", ".f32", ".v4f32")]
            : [("float", ".v4f32", ""), ("half", ".v4f16", ""), ("int", ".s.v4i32", ""), ("uint", ".u.v4i32", ""), ("short", ".s.v4i16", ""), ("ushort", ".u.v4i16", "")]

        out += "namespace _impl { struct _\(kind.symbol)_t; typedef __attribute__((address_space(1))) _\(kind.symbol)_t *\(kind.name)_handle; template<class T> struct \(kind.name)_ops;\n"
        for (element, suffix, gather) in elements {
            let result = kind.depth ? "float" : "vec<\(element), 4>::raw", four = "vec<\(element), 4>::raw"
            let handle = "\(kind.name)_handle", sampler = "sampler::handle_t"
            let array = kind.array ? ", uint" : ""
            let offset = kind.offset ? ", bool, \(raw("int", kind.coord))" : ""
            out += "template<> struct \(kind.name)_ops<\(element)> {\n"
            func operation(_ name: String, _ result: String, _ arguments: String, _ suffix: String) {
                out += "TKP_GPU __attribute__((pure)) static \(result) \(name)(\(arguments)) __asm__(\"air.\(name)_\(kind.symbol)\(suffix)\");\n"
            }
            if !kind.samples {
                let start = "\(handle), \(sampler), \(depthFlag)\(raw("float", kind.coord))\(array)"
                operation("sample", result, "\(start)\(offset), bool, float, float, uint", suffix)
                if kind.gradient != nil {
                    out += "TKP_GPU __attribute__((pure)) static \(result) grad(\(start), \(raw("float", kind.coord)), \(raw("float", kind.coord)), float\(offset), uint) __asm__(\"air.sample_\(kind.symbol)_grad\(suffix)\");\n"
                }
                if kind.coord > 1 && kind.symbol != "texture_3d" {
                    operation("gather", four, "\(start)\(offset)\(kind.depth ? "" : ", uint"), uint", kind.depth ? gather : suffix)
                }
                if kind.depth {
                    operation("sample_compare", result, "\(start), float\(offset), bool, float, float, uint", suffix)
                    operation("gather_compare", four, "\(start), float\(offset), uint", suffix)
                }
            }
            let place = "\(raw("uint", kind.texel))\(kind.face ? ", uint" : "")\(array)"
            operation("read", result, "\(handle), \(depthFlag)\(place), uint, uint", suffix)
            if !kind.depth && !kind.samples {
                out += "TKP_GPU static void write(\(handle), \(place), \(four), uint, uint) __asm__(\"air.write_\(kind.symbol)\(suffix)\");\n"
            }
            out += "};\n"
        }
        let lod = kind.samples ? "" : ", uint"
        for name in ["width", "height", "depth"].prefix(kind.sizes) {
            out += "TKP_PURE uint get_\(name)(\(kind.name)_handle\(lod)) __asm__(\"air.get_\(name)_\(kind.symbol)\");\n"
        }
        for (name, present) in [("num_mip_levels", !kind.samples), ("array_size", kind.array), ("num_samples", kind.samples)] where present {
            out += "TKP_PURE uint get_\(name)(\(kind.name)_handle) __asm__(\"air.get_\(name)_\(kind.symbol)\");\n"
        }
        out += "TKP_PURE bool is_null(\(kind.name)_handle) __asm__(\"air.is_null_\(kind.symbol)\"); TKP_GPU void fence(\(kind.name)_handle) __asm__(\"air.fence_\(kind.symbol)\");\n"
        if !kind.samples {
            for name in ["clamped", "unclamped"] {
                out += "TKP_GPU __attribute__((pure)) float \(name)_lod(\(kind.name)_handle, sampler::handle_t, \(raw("float", kind.coord)), uint) __asm__(\"air.calculate_\(name)_lod_\(kind.symbol)\");\n"
            }
        }
        out += "}\n"

        let color = kind.depth ? "T" : "vec<T, 4>", array = kind.array ? ", uint array" : "", arrayValue = kind.array ? ", array" : ""
        let defaultAccess = kind.samples ? "read" : "sample"
        out += "template<class T, access A = access::\(defaultAccess)> struct \(kind.name) { typedef _impl::\(kind.name)_handle handle_t; handle_t h; TKP_INLINE \(kind.name)() = default; TKP_INLINE explicit \(kind.name)(handle_t a) : h(a) {}\n"
        let c = value("c", kind.coord), offsetType = type("int", kind.coord)
        let offsetParameter = kind.offset ? ", \(offsetType) offset = \(offsetType)(0)" : ""
        let offsetValue = kind.offset ? ", true, \(value("offset", kind.coord))" : ""
        /// 1D textures pass no offset, and say so.
        let sampleOffset = kind.coord == 1 ? ", false, offset" : offsetValue
        if !kind.samples {
            let start = "h, s.h, \(depthValue)\(c)\(arrayValue)"
            out += "TKP_INLINE \(color) sample(sampler s, \(coord) c\(array)\(offsetParameter)) const { return \(color)(\(ops)::sample(\(start)\(sampleOffset), false, 0.0f, 0.0f, 0)); }\n"
            out += "TKP_INLINE \(color) sample(sampler s, \(coord) c\(array), _impl::lod_t l\(offsetParameter)) const { return \(color)(\(ops)::sample(\(start)\(sampleOffset), l.given, l.value, l.least, 0)); }\n"
            out += "TKP_INLINE \(color) sample(sampler s, \(coord) c\(array), bias b, min_lod_clamp m\(offsetParameter)) const { return \(color)(\(ops)::sample(\(start)\(sampleOffset), false, b.v, m.v, 0)); }\n"
            for name in ["clamped", "unclamped"] {
                out += "TKP_INLINE float calculate_\(name)_lod(sampler s, \(coord) c) const { return _impl::\(name)_lod(h, s.h, \(c), 0); }\n"
            }
            if let gradient = kind.gradient {
                out += "TKP_INLINE \(color) sample(sampler s, \(coord) c\(array), \(gradient) g\(offsetParameter)) const { return \(color)(\(ops)::grad(\(start), g.x.v, g.y.v, 0.0f\(sampleOffset), 0)); }\n"
            }
            if kind.coord > 1 && kind.symbol != "texture_3d" {
                let componentParameter = kind.depth ? "" : ", component k = component::x", componentValue = kind.depth ? "" : ", uint(k)"
                out += "TKP_INLINE vec<T, 4> gather(sampler s, \(coord) c\(array)\(offsetParameter)\(componentParameter)) const { return vec<T, 4>(\(ops)::gather(\(start)\(offsetValue)\(componentValue), 0)); }\n"
            }
            if kind.depth {
                out += "TKP_INLINE T sample_compare(sampler s, \(coord) c\(array), float r\(offsetParameter)) const { return \(ops)::sample_compare(\(start), r\(sampleOffset), false, 0.0f, 0.0f, 0); }\n"
                out += "TKP_INLINE T sample_compare(sampler s, \(coord) c\(array), float r, _impl::lod_t l\(offsetParameter)) const { return \(ops)::sample_compare(\(start), r\(sampleOffset), l.given, l.value, l.least, 0); }\n"
                out += "TKP_INLINE vec<T, 4> gather_compare(sampler s, \(coord) c\(array), float r\(offsetParameter)) const { return vec<T, 4>(\(ops)::gather_compare(\(start), r\(offsetValue), 0)); }\n"
            }
        }
        let last = kind.samples ? "uint sample" : "uint lod = 0", lastValue = kind.samples ? "sample" : "lod"
        let texel = kind.texel == 1 ? "uint c" : "vec<U, \(kind.texel)> c"
        let place = kind.texel == 1 ? "c" : "vec<uint, \(kind.texel)>(c).v"
        let templated = kind.texel == 1 ? "" : "template<class U> "
        let face = kind.face ? ", uint face" : "", faceValue = kind.face ? ", face" : ""
        out += "\(templated)TKP_INLINE \(color) read(\(texel)\(face)\(array), \(last)) const { return \(color)(\(ops)::read(h, \(depthValue)\(place)\(faceValue)\(arrayValue), \(lastValue), uint(A))); }\n"
        if !kind.depth && !kind.samples {
            out += "\(templated)TKP_INLINE void write(vec<T, 4> v, \(texel)\(face)\(array), uint lod = 0) const { \(ops)::write(h, \(place)\(faceValue)\(arrayValue), v.v, lod, uint(A)); }\n"
        }
        for name in ["width", "height", "depth"].prefix(kind.sizes) {
            out += "TKP_INLINE uint get_\(name)(\(kind.samples ? "" : "uint lod = 0")) const { return _impl::get_\(name)(h\(kind.samples ? "" : ", lod")); }\n"
        }
        for (name, present) in [("num_mip_levels", !kind.samples), ("array_size", kind.array), ("num_samples", kind.samples)] where present {
            out += "TKP_INLINE uint get_\(name)() const { return _impl::get_\(name)(h); }\n"
        }
        out += "TKP_INLINE void fence() const { _impl::fence(h); }\n};\n"
        out += "template<class T, access A> TKP_INLINE bool is_null_texture(\(kind.name)<T, A> t) { return _impl::is_null(t.h); }\n"
    }

    /// A buffer read and written as texels.
    private static let textureBuffer: String = {
        var out = "namespace _impl { struct _texture_buffer_1d_t; typedef __attribute__((address_space(1))) _texture_buffer_1d_t *texture_buffer_handle; template<class T> struct texture_buffer_ops;\n"
        for (element, suffix) in [("float", ".v4f32"), ("half", ".v4f16"), ("int", ".s.v4i32"), ("uint", ".u.v4i32"), ("short", ".s.v4i16"), ("ushort", ".u.v4i16")] {
            out += "template<> struct texture_buffer_ops<\(element)> { TKP_GPU __attribute__((pure)) static vec<\(element), 4>::raw read(texture_buffer_handle, uint, uint) __asm__(\"air.read_texture_buffer_1d\(suffix)\"); TKP_GPU static void write(texture_buffer_handle, uint, vec<\(element), 4>::raw, uint) __asm__(\"air.write_texture_buffer_1d\(suffix)\"); };\n"
        }
        return out + """
        TKP_PURE uint get_width(texture_buffer_handle) __asm__("air.get_width_texture_buffer_1d"); TKP_GPU void fence(texture_buffer_handle) __asm__("air.fence_texture_buffer_1d");
        }
        template<class T, access A = access::read> struct texture_buffer { typedef _impl::texture_buffer_handle handle_t; handle_t h; TKP_INLINE texture_buffer() = default; TKP_INLINE explicit texture_buffer(handle_t a) : h(a) {}
        TKP_INLINE vec<T, 4> read(uint c) const { return vec<T, 4>(_impl::texture_buffer_ops<T>::read(h, c, uint(A))); }
        TKP_INLINE void write(vec<T, 4> v, uint c) const { _impl::texture_buffer_ops<T>::write(h, c, v.v, uint(A)); }
        TKP_INLINE uint get_width() const { return _impl::get_width(h); } TKP_INLINE void fence() const { _impl::fence(h); }
        };

        """
    }()

    // MARK: Atomics

    /// Device and threadgroup atomics have two names; which one is known only
    /// once the pointer's address space is, so AIRText names them.
    private static let atomics: String = {
        var out = """
        enum memory_order { memory_order_relaxed };
        template<class T> struct atomic { T value; }; typedef atomic<int> atomic_int; typedef atomic<uint> atomic_uint; typedef atomic<bool> atomic_bool; typedef atomic<float> atomic_float;
        namespace _air {

        """
        for (type, sign) in [("int", "s"), ("uint", "u")] {
            for name in ["add", "sub", "min", "max", "and", "or", "xor"] {
                out += "TKP_GPU \(type) atomic_\(name)(\(type) *, \(type), uint, uint, bool) __asm__(\"air.atomic.space.\(name).\(sign).i32\");\n"
            }
            out += """
            TKP_GPU \(type) atomic_xchg(\(type) *, \(type), uint, uint, bool) __asm__("air.atomic.space.xchg.i32");
            TKP_GPU \(type) atomic_load(const \(type) *, uint, uint, bool) __asm__("air.atomic.space.load.i32");
            TKP_GPU void atomic_store(\(type) *, \(type), uint, uint, bool) __asm__("air.atomic.space.store.i32");
            TKP_GPU uint atomic_cmpxchg(\(type) *, \(type) *, \(type), uint, uint, uint, uint, bool) __asm__("air.atomic.space.cmpxchg.weak.i32");

            """
        }
        out += """
        TKP_GPU float atomic_add(float *, float, uint, uint, bool) __asm__("air.atomic.space.add.f32"); TKP_GPU float atomic_sub(float *, float, uint, uint, bool) __asm__("air.atomic.space.sub.f32");
        TKP_GPU float atomic_xchg(float *, float, uint, uint, bool) __asm__("air.atomic.space.xchg.f32"); TKP_GPU float atomic_load(const float *, uint, uint, bool) __asm__("air.atomic.space.load.f32");
        TKP_GPU void atomic_store(float *, float, uint, uint, bool) __asm__("air.atomic.space.store.f32");
        }

        """
        for name in ["add", "sub", "min", "max", "and", "or", "xor"] {
            out += "template<class T> TKP_INLINE T atomic_fetch_\(name)_explicit(volatile atomic<T> *a, typename _impl::either<T, int>::type v, memory_order) { return _air::atomic_\(name)((T *)&a->value, v, 0, 2, true); }\n"
        }
        out += """
        template<class T> TKP_INLINE bool atomic_compare_exchange_weak_explicit(volatile atomic<T> *a, T *e, typename _impl::either<T, int>::type v, memory_order, memory_order) { return _air::atomic_cmpxchg((T *)&a->value, e, v, 0, 0, 2, 0, false) != 0; }
        template<class T> TKP_INLINE T atomic_exchange_explicit(volatile atomic<T> *a, typename _impl::either<T, int>::type v, memory_order) { return _air::atomic_xchg((T *)&a->value, v, 0, 2, true); }
        template<class T> TKP_INLINE T atomic_load_explicit(const volatile atomic<T> *a, memory_order) { return _air::atomic_load((const T *)&a->value, 0, 2, true); }
        template<class T> TKP_INLINE void atomic_store_explicit(volatile atomic<T> *a, typename _impl::either<T, int>::type v, memory_order) { _air::atomic_store((T *)&a->value, v, 0, 2, true); }

        """
        return out
    }()
}

extension String {
    /// `self` with every `old` replaced, which the standard library lacks.
    func replacingAll(_ old: String, _ new: String) -> String {
        let bytes = Array(utf8), old = Array(old.utf8), new = Array(new.utf8)
        guard !old.isEmpty, bytes.count >= old.count else { return self }
        var out: [UInt8] = []
        out.reserveCapacity(bytes.count)
        var at = 0
        while at < bytes.count {
            if bytes[at] == old[0], at + old.count <= bytes.count, bytes[at..<(at + old.count)].elementsEqual(old) {
                out += new
                at += old.count
            } else {
                out.append(bytes[at])
                at += 1
            }
        }
        return String(decoding: out, as: UTF8.self)
    }
}
