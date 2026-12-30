// SPDX-License-Identifier: MIT
// Small fragment programs of Ampere instructions with the results they must leave in R0 to R3, for tests/run_programs.cpp, which runs them:
// spirv_harness --op-tests <folder> writes <name>.spv and expected.txt (name, four words; "quad_..." is R0 in the four pixels of a quad).
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Nx.Shaders.Ampere;
using Ryujinx.Graphics.Shader;
using Ryujinx.Graphics.Shader.Translation;
using O = Nx.Shaders.Ampere.Operand;

namespace SpirvHarness
{
    static class OpTests
    {
        static O R(int n) => new(OperandKind.Reg, Reg: n);
        static O P(int n) => new(OperandKind.Pred, Reg: n);
        static O I(uint n) => new(OperandKind.Imm, ImmBits: n);
        static O SR(string n) => new(OperandKind.Special, Text: n);
        static uint F(float f) => BitConverter.SingleToUInt32Bits(f);
        static uint Lo(double d) => (uint)BitConverter.DoubleToUInt64Bits(d);
        static uint Hi(double d) => (uint)(BitConverter.DoubleToUInt64Bits(d) >> 32);

        sealed class Code
        {
            public readonly List<SassInst> Insts = new();
            public Code Add(string op, string mods, params O[] operands)
            {
                Insts.Add(new(Insts.Count * 16, 0, 0, 7, false, false, op, mods.Split('.', StringSplitOptions.RemoveEmptyEntries), operands, 1, 0));
                return this;
            }
            /// The last instruction runs only where predicate p holds (or, with `not`, does not).
            public Code If(int p, bool not = false) { Insts[^1] = Insts[^1] with { Pred = p, PredNeg = not }; return this; }
            public Code Set(int r, uint v) => Add("MOV", "", R(r), I(v));
            public Code Double(int r, double d) => Set(r, Lo(d)).Set(r + 1, Hi(d));
            /// An instruction as the console has it, at its place in the program.
            public Code Word(ulong lo, ulong hi, string text)
            {
                SassInst i = SassDecoder.Decode(lo, hi, Insts.Count * 16);
                string got = i.Opcode + string.Concat(i.Mods.Select(m => "." + m));
                if (got != text) throw new Exception($"decoded {got}, not {text}");
                Insts.Add(i);
                return this;
            }
        }

        static float Rounded(decimal exact, string mode)
        {
            float f = (float)(double)exact;
            decimal back = (decimal)(double)f;
            if (mode == "RP" && back < exact) return MathF.BitIncrement(f);
            if (mode == "RM" && back > exact) return MathF.BitDecrement(f);
            if (mode == "RZ" && Math.Abs(back) > Math.Abs(exact)) return exact > 0 ? MathF.BitDecrement(f) : MathF.BitIncrement(f);
            return f;
        }

        static uint Byte(float f, string round, float lo, float hi)
        {
            if (float.IsNaN(f)) return 0;
            float r = round switch { "TRUNC" => MathF.Truncate(f), "FLOOR" => MathF.Floor(f), "CEIL" => MathF.Ceiling(f), _ => MathF.Round(f, MidpointRounding.ToEven) };
            return (uint)(int)Math.Clamp(r, lo, hi) & 0xff;
        }

        public static int Run(string output)
        {
            Directory.CreateDirectory(output);
            var expected = new List<string>();
            void Test(string name, Code code, params uint[] want)
            {
                code.Add("EXIT", "");
                byte[] header = new byte[0x100];
                BitConverter.GetBytes(5u << 10).CopyTo(header, 0);
                BitConverter.GetBytes(15u).CopyTo(header, 18 * 4);
                var gpu = new StaticGpuAccessor(header, 0, 0, ShaderStage.Fragment, null);
                var ctx = AmpereTranslator.CreateContext(gpu, new TranslationOptions(TargetLanguage.Spirv, TargetApi.Vulkan, TranslationFlags.None), code.Insts, out var program);
                var sp = ctx.Translate();
                if (program.Unsupported.Count != 0 || sp.BinaryCode == null) throw new Exception(name + ": " + string.Join(";", program.Unsupported));
                File.WriteAllBytes(Path.Combine(output, name + ".spv"), sp.BinaryCode);
                expected.Add(name + string.Concat(Enumerable.Range(0, 4).Select(k => " " + (k < want.Length ? want[k] : 0).ToString("x8"))));
            }
            Code New() => new Code().Set(0, 0).Set(1, 0).Set(2, 0).Set(3, 0);

            // integers to floats in each rounding, four at a time
            foreach (string sign in new[] { "U32", "S32" })
                foreach (string mode in new[] { "", "RM", "RP", "RZ" })
                    foreach (uint[] v in new[] { new uint[] { 0, 1, 0x01000001, 0x01000003 }, new uint[] { 0x7fffffff, 0x80000000, 0x80000001, 0xffffffff }, new uint[] { 0xfeffffff, 0xfefffffd, 0x89abcdef, 0x12345678 } })
                    {
                        Code c = New();
                        for (int k = 0; k < 4; k++) c.Set(8 + k, v[k]).Add("I2F", sign + "." + mode, R(k), R(8 + k));
                        Test($"i2f_{sign}_{mode}_{v[3]:x}", c, v.Select(x => F(Rounded(sign == "U32" ? x : (decimal)(int)x, mode))).ToArray());
                    }

            // two floats to packed bytes
            foreach (string round in new[] { "", "FLOOR", "CEIL", "TRUNC" })
                foreach (string type in new[] { "U8", "S8", "S8.RELU" })
                {
                    float lo = type == "S8" ? -128 : 0, hi = type == "U8" ? 255 : 127;
                    float[] a = { 3.7f, -1.5f, float.NaN, 1e9f }, b = { 300f, 2.5f, -300f, 126.6f };
                    Code c = New();
                    c.Set(12, 0x1234);
                    for (int k = 0; k < 4; k++) c.Set(8, F(a[k])).Set(9, F(b[k])).Add("F2IP", type + ".F32.NTZ." + round, R(k), R(8), R(9), R(12));
                    Test($"f2ip_{type.Replace(".", "_")}_{round}", c, Enumerable.Range(0, 4).Select(k => 0x12340000 | Byte(a[k], round, lo, hi) << 8 | Byte(b[k], round, lo, hi)).ToArray());
                }
            // CuAssembler's record of F2IP.U8.F32.NTZ R9, RZ, R4, RZ, and the same with the rounding of a game's (3 in bits 78 and 79)
            Test("f2ip_words", New().Set(4, F(7.9f)).Word(0x00000004ff097243, 0x00000000000004ff, "F2IP.U8.F32.NTZ").Add("MOV", "", R(0), R(9))
                                    .Word(0x00000004ff097243, 0x000000000000c4ff, "F2IP.U8.F32.TRUNC.NTZ").Add("MOV", "", R(1), R(9)), 8, 7);

            // doubles
            double x = 1.0 / 3, y = -7.25e10, z = 5e-3;
            Code D() => New().Double(8, x).Double(10, y).Double(12, z);
            double fma = Math.FusedMultiplyAdd(x, y, -z);
            Test("dadd_dmul", D().Add("DADD", "", R(0), R(8), R(10)).Add("DMUL", "", R(2), R(8), R(10)), Lo(x + y), Hi(x + y), Lo(x * y), Hi(x * y));
            Test("dfma", D().Add("DFMA", "", R(0), R(8), R(10), R(12) with { Neg = true }).Add("DADD", "", R(2), R(10) with { Abs = true }, R(8) with { Neg = true }),
                 Lo(fma), Hi(fma), Lo(-y - x), Hi(-y - x));
            Test("dadd_word", D().Word(0x0000000008007229, 0x000000000000000a, "DADD"), Lo(x + y), Hi(x + y));       // DADD R0, R8, R10
            Test("f2f_f64", New().Set(8, F(0.1f)).Add("F2F", "F64.F32", R(0), R(8)).Double(10, 0.1).Add("F2F", "F32.F64", R(2), R(10)), Lo(0.1f), Hi(0.1f), F(0.1f));
            Test("i2f_f64", New().Set(8, 0xfffffff0).Add("I2F", "F64.U32", R(0), R(8)).Add("I2F", "F64", R(2), R(8)), Lo(4294967280.0), Hi(4294967280.0), Lo(-16.0), Hi(-16.0));
            Test("f2i_f64", New().Double(8, -7.9).Double(10, 3e9).Double(12, 1e300).Double(14, double.NaN)
                                 .Add("F2I", "F64.TRUNC", R(0), R(8)).Add("F2I", "U32.F64.TRUNC", R(1), R(10)).Add("F2I", "F64.TRUNC", R(2), R(12)).Add("F2I", "U32.F64.TRUNC", R(3), R(14)),
                 unchecked((uint)-7), 3000000000, int.MaxValue, 0);
            Test("rcp64h", New().Set(8, Hi(4.0)).Set(9, Hi(16.0)).Add("MUFU", "RCP64H", R(0), R(8)).Add("MUFU", "RSQ64H", R(1), R(9)), Hi(0.25), Hi(0.25));
            Test("dsetp", D().Add("DSETP", "GT.AND", P(0), P(1), R(8), R(10), P(7)).Add("SEL", "", R(0), I(5), I(6), P(0)).Add("SEL", "", R(1), I(5), I(6), P(1)), 5, 6);
            Test("f2i_u64_nan", New().Set(8, F(float.NaN)).Set(9, F(3e10f)).Add("F2I", "U64.TRUNC", R(0), R(8)).Add("F2I", "U64.TRUNC", R(2), R(9)),
                 0, 0, unchecked((uint)30000001024UL), (uint)(30000001024UL >> 32));

            // The second result of a SETP combines with the predicate as it was, also when the first goes into it.
            Code True() => D().Add("ISETP", "EQ.U32.AND", P(0), P(7), R(3), R(3), P(7));
            Code Both(Code c) => c.Add("SEL", "", R(0), I(5), I(6), P(0)).Add("SEL", "", R(1), I(5), I(6), P(1));
            Test("isetp_own_predicate", Both(True().Set(14, 5).Set(15, 9).Add("ISETP", "GT.AND", P(0), P(1), R(14), R(15), P(0))), 6, 5);
            Test("fsetp_own_predicate", Both(True().Set(14, F(5)).Set(15, F(9)).Add("FSETP", "GT.AND", P(0), P(1), R(14), R(15), P(0))), 6, 5);
            Test("dsetp_own_predicate", Both(True().Add("DSETP", "GT.AND", P(0), P(1), R(10), R(8), P(0))), 6, 5);

            // Sine and cosine of many turns, a quarter past: the fraction alone counts.
            Code c1 = New().Set(8, F(1048576.25f)).Set(9, F(-1048576f)).Set(10, F(0.9999f)).Add("MUFU", "SIN", R(8), R(8)).Add("MUFU", "COS", R(9), R(9));
            for (int k = 0; k < 2; k++) c1.Add("FSETP", "GT.AND", P(0), P(7), R(8 + k), R(10), P(7)).Add("SEL", "", R(k), I(1), I(2), P(0));
            Test("sin_cos_many_turns", c1, 1, 1);

            // LEA.HI.SX32 R0, R8, R9, 0x2: the high word of an address and a negative 32-bit index
            Test("lea_hi_sx32", New().Set(8, unchecked((uint)-3)).Set(9, 7).Word(0x0000000908007211, 0x00000000000f1200, "LEA.HI.SX32"), 6);
            Test("variable_rate", New().Add("S2R", "", R(0), SR("SR_VARIABLE_RATE")), 0x10100);

            // 64-bit sums: the carry in and out of IMAD.WIDE.X
            ulong product = 0xffffffffUL * 0xffffffffUL, addend = 0x1fffffffeUL;
            Test("imad_wide_x", New().Set(8, 0xffffffff).Set(10, (uint)addend).Set(11, (uint)(addend >> 32)).Add("ISETP", "EQ.U32.AND", P(1), P(7), R(8), R(8), P(7))
                                     .Add("IMAD", "WIDE.U32.X", R(0), P(2), R(8), R(8), R(10), P(1)).Add("SEL", "", R(2), I(1), I(0), P(2)),
                 (uint)(product + addend + 1), (uint)((product + addend + 1) >> 32), product + addend + 1 < product ? 1u : 0u);

            // what a vertex program reads for its cull test, and a barrier outside a compute shader
            Test("wscale_psetp", New().Add("ISETP", "EQ.U32.AND", P(0), P(7), R(0), R(0), P(7)).Word(0x800000000000780d, 0x0000000000e00000, "PSETP")
                                      .Add("S2R", "", R(0), SR("SR_WSCALEFACTOR_XY")).Add("S2R", "", R(1), SR("SR_WSCALEFACTOR_Z")).Add("SEL", "", R(2), I(1), I(2), P(0))
                                      .Add("MEMBAR", "SC.CTA"), F(1), F(1), 2);

            // MOV with a mask of the quad's pixels: every pixel takes the value of the one MOV that names it, and none of a MOV with an empty mask
            Test("mov_quad_mask", New().Set(0, 9).Add("MOV", "", R(0), I(7), I(0)).Add("MOV", "", R(1), I(5), I(3)).Add("MOV", "", R(1), I(5), I(12))
                                       .Set(2, 1).Add("MOV", "", R(2), I(6), I(15)), 9, 5, 6);

            Test("quad_mov_mask_rows", New().Add("MOV", "", R(0), I(5), I(3)).Add("MOV", "", R(0), I(7), I(12)), 5, 5, 7, 7);
            Test("quad_mov_mask_columns", New().Add("MOV", "", R(0), I(5), I(5)).Add("MOV", "", R(0), I(7), I(10)), 5, 7, 5, 7);

            // halves rounded: 2.5 in the lower half and -3.5 in the upper one of R8
            uint halves = (uint)BitConverter.HalfToUInt16Bits((Half)(-3.5f)) << 16 | BitConverter.HalfToUInt16Bits((Half)2.5f);
            uint H(float f) => BitConverter.HalfToUInt16Bits((Half)f);
            O upper = R(8) with { Suffixes = [".H1"] };
            Test("frnd_f16", New().Set(8, halves).Add("FRND", "F16", R(0), R(8)).Add("FRND", "F16.FLOOR", R(1), upper).Add("FRND", "F16.CEIL", R(2), R(8)).Add("FRND", "F32.F16.TRUNC", R(3), upper),
                 H(2), H(-4), H(3), F(-3));

            // Slopes. Every pixel of the quad holds a value of its own; FSWZADD adds or subtracts by the pixel's two bits, the first pixel's on top.
            // The value of a pixel is its lane squared, from SHFL.BFLY the neighbour's; 0x66 and 0x5a are what the compiler writes for dFdx, dFdy.
            ulong Fswzadd(int d, int a, uint ops) => 0x7822ul | (ulong)d << 16 | (ulong)a << 24 | (ulong)ops << 32;
            string FswzaddName = SassDecoder.Decode(Fswzadd(0, 8, 0x66), 9, 0) is var fi ? fi.Opcode + string.Concat(fi.Mods.Select(m => "." + m)) : "";
            Code Quad() => New().Add("S2R", "", R(4), SR("SR_LANEID")).Add("LOP3", "LUT", R(4), R(4), I(3), I(0), I(0xc0), P(7)).Add("I2F", "U32", R(9), R(4)).Add("FMUL", "", R(9), R(9), R(9));
            foreach (uint ops in new uint[] { 0x99, 0xa5, 0x66, 0x5a, 0x55, 0xaa, 0xcc, 0xf0, 0x1b })
                Test($"quad_fswzadd_{ops:x}", Quad().Add("FADD", "", R(8), R(9), new O(OperandKind.FImm, ImmBits: F(0.5f))).Word(Fswzadd(0, 8, ops), 9, FswzaddName),
                     Enumerable.Range(0, 4).Select(l => (a: l * l + 0.5f, b: (float)(l * l), op: ops >> (6 - 2 * l) & 3)).Select(v => F(v.op == 0 ? v.a + v.b : v.op == 1 ? v.a - v.b : v.op == 2 ? v.b - v.a : v.b)).ToArray());
            Test("quad_dfdx", Quad().Add("SHFL", "BFLY", P(7), R(8), R(9), I(1), I(0x1c03)).Word(Fswzadd(0, 8, 0x66), 9, FswzaddName), F(1), F(1), F(5), F(5));
            Test("quad_dfdy", Quad().Add("SHFL", "BFLY", P(7), R(8), R(9), I(2), I(0x1c03)).Word(Fswzadd(0, 8, 0x5a), 9, FswzaddName), F(4), F(8), F(4), F(8));

            // Shifts at the edges, the amount as a constant and from a register
            ulong pair = 0x89abcdef01234567;
            foreach (string type in new[] { "U32", "S32", "U64", "S64" })
                foreach (string way in new[] { "L", "L.HI", "R", "R.HI" })
                    foreach (string wrap in new[] { "", ".W" })
                        foreach (uint[] amounts in new[] { new uint[] { 0, 1, 31, 32 }, new uint[] { 33, 63, 64, 255 } })
                            foreach (bool register in new[] { false, true })
                            {
                                uint Want(uint n)
                                {
                                    uint width = type.EndsWith("64") ? 64u : 32u;
                                    n = wrap != "" ? n & (width - 1) : Math.Min(n, width);
                                    ulong v = way[0] == 'L' ? n > 63 ? 0 : pair << (int)n : type[0] == 'S' ? (ulong)((long)pair >> (int)Math.Min(n, 63)) : n > 63 ? 0 : pair >> (int)n;
                                    return way.EndsWith("HI") ? (uint)(v >> 32) : (uint)v;
                                }
                                Code c = New().Set(8, (uint)pair).Set(9, (uint)(pair >> 32));
                                for (int k = 0; k < 4; k++) c.Set(10, amounts[k]).Add("SHF", way[0] + "." + type + way[1..] + wrap, R(k), R(8), register ? R(10) : I(amounts[k]), R(9));
                                Test($"shf_{type}_{way.Replace(".", "_")}{wrap.Replace(".", "_")}_{amounts[0]}{(register ? "_r" : "")}", c, amounts.Select(Want).ToArray());
                            }
            Test("sgxt", New().Set(8, 0x89abcdef).Add("SGXT", "U32", R(0), R(8), I(40)).Add("SGXT", "", R(1), R(8), I(8)).Add("SGXT", "", R(2), R(8), I(0)).Add("SGXT", "W", R(3), R(8), I(36)),
                 0x89abcdef, 0xffffffef, 0, 0xffffffff);
            Test("bmsk", New().Set(8, 28).Set(9, 40).Add("BMSK", "", R(0), I(4), I(8)).Add("BMSK", "", R(1), R(8), R(9)).Add("BMSK", "", R(2), R(9), R(8)).Add("BMSK", "W", R(3), R(9), I(35)),
                 0xff0, 0xf0000000, 0, 0x700);
            Test("i2f_f16", New().Set(8, 3).Set(9, 0xfffffff6).Set(10, 2049).Set(11, 70000).Add("I2F", "F16.U32", R(0), R(8)).Add("I2F", "F16", R(1), R(9)).Add("I2F", "F16", R(2), R(10)).Add("I2F", "F16", R(3), R(11)),
                 0x4200, 0xc900, 0x6800, 0x7c00);
            // HFMA2.MMA R0, -RZ, RZ, 0x3c00c000 and R1 = the same with a constant of -0 in the low half
            Test("hfma2_mma", New().Word(0x3c00c000ff007435 | 0ul, 0x00000000000001ff, "HFMA2.MMA").Word(0x3c008000ff017435, 0x00000000000001ff, "HFMA2.MMA"), 0x3c00c000, 0x3c008000);
            // REDUX with a predicate: a uniform register for the whole warp, made of the lanes it holds for (none: the neutral value)
            static O UR(int n) => new(OperandKind.UReg, Reg: n);
            Code Lanes() => New().Add("S2R", "", R(8), SR("SR_LANEID")).Add("LOP3", "LUT", R(8), R(8), I(1), R(255), I(0xc0), P(7)).Add("ISETP", "EQ.U32.AND", P(0), P(1), R(8), I(0), P(7))
                                      .Add("ISETP", "EQ.U32.AND", P(2), P(7), R(8), I(7), P(7));
            Test("redux_predicate", Lanes().Add("REDUX", "MAX", UR(0), R(8)).If(0).Add("REDUX", "MIN", UR(1), R(8)).If(0, true).Add("REDUX", "MIN", UR(2), R(8)).If(2).Add("REDUX", "MAX.S32", UR(3), R(8)).If(2)
                                         .Add("MOV", "", R(0), UR(0)).Add("MOV", "", R(1), UR(1)).Add("MOV", "", R(2), UR(2)).Add("MOV", "", R(3), UR(3)), 0, 1, 0xffffffff, 0x80000000);
            // R2UR with a predicate: the first active lane's value, and true in the lanes that are not it. A loop over lanes with differing
            // values: each round takes the first lane left; both lanes' rounds add up to their own values.
            Code Elect() => Lanes().Add("IADD3", "", R(9), R(8), I(20), R(255));
            Test("r2ur_elected", Elect().Word(0x00000000090073c2, 0x60000, "R2UR").Add("MOV", "", R(0), UR(0)).Add("SEL", "", R(1), I(1), I(0), P(3)).Add("REDUX", "MAX", UR(1), R(1)).Add("REDUX", "MIN", UR(2), R(1))
                                        .Add("MOV", "", R(1), UR(1)).Add("MOV", "", R(2), UR(2)), 20, 1, 0);
            // P2R is a reader of the predicates its mask names
            Test("r2ur_read_by_p2r", Elect().Word(0x00000000090073c2, 0x60000, "R2UR").Add("P2R", "", R(1), SR("PR"), R(255), I(8)).Add("REDUX", "MAX", UR(1), R(1)).Add("REDUX", "MIN", UR(2), R(1))
                                            .Add("MOV", "", R(0), UR(0)).Add("MOV", "", R(1), UR(1)).Add("MOV", "", R(2), UR(2)), 20, 8, 0);
            Test("r2ur_unread_predicate", New().Set(8, 77).Word(0x00000000080073c2, 0x60000, "R2UR").Add("MOV", "", R(0), UR(0)), 77);
            Test("nanosleep", New().Set(0, 5).Word(0x0000000000007b5d, 0, "NANOSLEEP").Word(0x000000000000798f, 0, "CCTL"), 5);
            Test("flo", New().Set(8, 0xfffff0ff).Add("FLO", "", R(0), R(8)).Add("FLO", "SH", R(1), R(8)).Add("FLO", "U32", R(2), R(8)).Add("FLO", "U32.SH", R(3), R(8)), 11, 20, 31, 0);
            Test("fmnmx", New().Set(8, F(-3)).Set(9, F(2)).Set(10, F(float.NaN)).Add("FMNMX", "", R(0), R(8), R(9), P(7)).Add("FMNMX", "XORSIGN", R(1), R(8), R(8), P(7))
                               .Add("FMNMX", "", R(2), R(8), R(10), P(7)).Add("FMNMX", "NAN", R(3), R(8), R(10), P(7)), F(-3), F(3), F(-3), 0x7fc00000);

            // Words: the size of HMMA is bits 75 and 78 (76 is the result's type); the width of ATOMG's address is bit 70 (90 is the operation's).
            void Decodes(ulong lo, ulong hi, string text)
            {
                SassInst i = SassDecoder.Decode(lo, hi, 0);
                string got = i.Opcode + string.Concat(i.Mods.Select(m => "." + m)) + " " + string.Join(", ", i.Operands.Select(o => o.Kind == OperandKind.Mem ? o.Text : ""));
                if (!got.Contains(text)) throw new Exception($"decoded {got}, not {text}");
            }
            Decodes(0x000000060408723c, 0x0000000000001808, "HMMA.16816.F32");
            Decodes(0x0000000000007925, 0x000000000000c000, "PIXLD.MY_INDEX");
            Decodes(0x000010040800798c, 0x0000000000000005, "R8+UR5+0x10");
            if (SassDecoder.Decode(0x0000050008007f6f, 0x0000000000000f00, 0).Operands.All(o => o.Kind != OperandKind.UReg || o.Reg != 5)) throw new Exception("TXQ with a uniform handle");
            if (SassDecoder.Decode(0x0000050008007f69, 0x0000000000000f00, 0).Operands.All(o => o.Kind != OperandKind.UReg || o.Reg != 5)) throw new Exception("TMML with a uniform handle");
            Decodes(0x000000060408723c, 0x0000000000000808, "HMMA.16816.F16");
            Decodes(0x000000060408723c, 0x0000000000001008, "HMMA.1688.F32");
            if (SassDecoder.Decode(0x00000002040079a8, 0x00000000080e0044, 0).Operands.Any(o => o.Text != null && o.Text.Contains(".U32"))) throw new Exception("ATOMG: a 64-bit address taken for 32 bits");
            if (!SassDecoder.Decode(0x00000002040079a8, 0x00000000080e0004, 0).Operands.Any(o => o.Text != null && o.Text.Contains(".U32"))) throw new Exception("ATOMG: a 32-bit address taken for 64 bits");

            // Switch 1: words of Maxwell instructions (three behind each scheduling word), after a header of 0x50 bytes
            byte[] MaxwellSpirv(ulong[] words, ShaderStage stage, byte[] control = null, uint omap = 0, Action<StaticGpuAccessor> look = null)
            {
                const ulong Exit = 0xe30000000007000f;
                byte[] header = new byte[0x50];
                BitConverter.GetBytes((stage == ShaderStage.Fragment ? 2u : 1u) | 3u << 5 | (uint)stage << 10).CopyTo(header, 0);
                BitConverter.GetBytes(3u << 24).CopyTo(header, 2 * 4);     // control points
                BitConverter.GetBytes(15u).CopyTo(header, 18 * 4);
                BitConverter.GetBytes(omap).CopyTo(header, 19 * 4);                    // 1: the sample mask, 2: the depth
                var code = new List<byte>(header);
                ulong[] all = [.. words, Exit];
                for (int k = 0; k < all.Length; k++)
                {
                    if (k % 3 == 0) code.AddRange(new byte[8]);
                    code.AddRange(BitConverter.GetBytes(all[k]));
                }
                var gpu = new StaticGpuAccessor(code.ToArray(), 0, 0, stage, control);
                gpu.FindShapes(0x50);
                byte[] module = Translator.CreateContext(0, gpu, new TranslationOptions(TargetLanguage.Spirv, TargetApi.Vulkan, TranslationFlags.None)).Translate().BinaryCode;
                look?.Invoke(gpu);
                return module;
            }
            void MaxwellMask(string name, ulong[] words, uint omap, params uint[] want)
            {
                File.WriteAllBytes(Path.Combine(output, name + ".spv"), MaxwellSpirv(words, ShaderStage.Fragment, null, omap,
                    gpu => { if (gpu.Messages.Count != 0) throw new Exception($"{name}: {string.Join("; ", gpu.Messages)}"); }));
                expected.Add(name + string.Concat(Enumerable.Range(0, 4).Select(k => " " + (k < want.Length ? want[k] : 0).ToString("x8"))));
            }
            void Maxwell(string name, ulong[] words, params uint[] want) => MaxwellMask(name, words, 0, want);
            ulong MSet(int r, uint v) => 0x010000000007f000ul | (ulong)v << 20 | (uint)r;                                    // MOV32I
            ulong MMov(int r, int v) => 0x3898000000070000ul | 0xful << 39 | ((ulong)v & 0x7ffff) << 20 | (v < 0 ? 1ul << 56 : 0) | (uint)r;
            ulong MIadd(int d, int a, int b, bool negB, bool cc, bool x) =>
                0x5c10000000070000ul | (uint)d | (ulong)a << 8 | (ulong)b << 20 | (negB ? 1ul << 48 : 0) | (cc ? 1ul << 47 : 0) | (x ? 1ul << 43 : 0);
            ulong MXmad(int d, int a, int b, int c, bool cc, bool x) => 0x5b00000000070000ul | (uint)d | (ulong)a << 8 | (ulong)b << 20 | (ulong)c << 39 | (cc ? 1ul << 47 : 0) | (x ? 1ul << 38 : 0);

            // 0x5_00000000 - 0x1_00000001 and 0x5_00000000 - 0x1_00000000
            Maxwell("maxwell_iadd_x", [MSet(8, 0), MSet(9, 5), MSet(10, 1), MSet(11, 0), MIadd(0, 8, 10, true, true, false), MIadd(1, 9, 10, true, false, true),
                                       MIadd(2, 8, 11, true, true, false), MIadd(3, 9, 10, true, false, true)], 0xffffffff, 3, 0, 4);
            // 0xffff * 0xffff + 0x1ffff has a carry, which goes to 3 * 5 + 7; a constant below 0
            Maxwell("maxwell_xmad_x", [MSet(8, 0xffff), MSet(9, 0x1ffff), MSet(10, 3), MSet(11, 5), MSet(12, 7), MXmad(0, 8, 8, 9, true, false), MXmad(1, 10, 11, 12, false, true),
                                       MMov(2, -2), MMov(3, 5)], 0, 23, 0xfffffffe, 5);
            // PSETP: the second result is made of the first operand's opposite. False and false: no, and no as well (T AND F).
            ulong MSel(int r, int p) => 0x38a0000000070000ul | (uint)r | 1ul << 20 | (ulong)p << 39 | 255ul << 8;      // p ? RZ : 1
            ulong MPsetp(int a, bool na, int b, bool nb, int op) => 0x5090000000070000ul | 1 | 0ul << 3 | (ulong)a << 12 | (na ? 1ul << 15 : 0) | (ulong)b << 29 | (nb ? 1ul << 32 : 0) | (ulong)op << 24 | 7ul << 39;
            foreach (int op in new[] { 0, 1, 2 })
                for (int ab = 0; ab < 4; ab++)
                {
                    bool a = (ab & 1) != 0, b = (ab & 2) != 0;
                    bool Op(bool x, bool y) => op == 0 ? x && y : op == 1 ? x || y : x != y;
                    Maxwell($"maxwell_psetp_{op}{ab}", [MSet(2, 0), MSet(3, 0), MPsetp(7, !a, 7, !b, op), MSel(0, 0), MSel(1, 1)], Op(a, b) ? 0u : 1, Op(!a, b) ? 0u : 1);
                }
            // SHF.L and SHF.R of {R9:R8}: none (32), U64 or S64
            ulong MShf(int d, bool left, int type, bool wrap) => (left ? 0x5bf8000000070000ul : 0x5cf8000000070000ul) | (uint)d | 8ul << 8 | 10ul << 20 | 9ul << 39 | (ulong)type << 37 | (wrap ? 1ul << 50 : 0);
            foreach (int type in new[] { 0, 2, 3 })
                foreach (bool left in new[] { true, false })
                    foreach (bool wrap in new[] { false, true })
                        foreach (uint[] amounts in new[] { new uint[] { 0, 1, 31, 32 }, new uint[] { 33, 63, 64, 255 } })
                        {
                            uint Want(uint n)
                            {
                                uint width = type != 0 ? 64u : 32u;
                                n = wrap ? n & (width - 1) : Math.Min(n, width);
                                return left ? n > 63 ? 0 : (uint)(pair << (int)n >> 32) : type == 3 ? (uint)((long)pair >> (int)Math.Min(n, 63)) : n > 63 ? 0 : (uint)(pair >> (int)n);
                            }
                            var words = new List<ulong> { MSet(8, (uint)pair), MSet(9, (uint)(pair >> 32)) };
                            for (int k = 0; k < 4; k++) { words.Add(MSet(10, amounts[k])); words.Add(MShf(k, left, type, wrap)); }
                            Maxwell($"maxwell_shf_{(left ? "l" : "r")}{type}{(wrap ? "w" : "")}_{amounts[0]}", words.ToArray(), amounts.Select(Want).ToArray());
                        }
            // IADD3 with a carry, in and out: 64-bit sums and a difference. LEA the same, and its carry as a predicate.
            const ulong CC = 1ul << 47;
            ulong MIadd3(int d, int a, int b, int c, ulong more = 0) => 0x5cc0000000070000ul | (uint)d | (ulong)a << 8 | (ulong)b << 20 | (ulong)c << 39 | more;
            const ulong Iadd3X = 1ul << 48, NegB = 1ul << 50;
            ulong[] Words64(ulong a, ulong b) => [MSet(8, (uint)a), MSet(9, (uint)(a >> 32)), MSet(10, (uint)b), MSet(11, (uint)(b >> 32))];
            foreach ((ulong a, ulong b, string name) in new[] { (0x1ffffffffUL, 0x300000001UL, "carry"), (0x500000000UL, 0x100000001UL, "borrow"), (0x500000007UL, 0x200000000UL, "zero") })
            {
                ulong sum = a + b, difference = a - b;
                Maxwell($"maxwell_iadd3_x_{name}", [.. Words64(a, b), MIadd3(0, 8, 10, 255, CC), MIadd3(1, 9, 11, 255, Iadd3X), MIadd3(2, 8, 10, 255, CC | NegB), MIadd3(3, 9, 11, 255, Iadd3X | NegB)],
                        (uint)sum, (uint)(sum >> 32), (uint)difference, (uint)(difference >> 32));
                // (a << 4) + b, and b - (a << 4)
                ulong MLea(int d, ulong more) => 0x5bd0000000070000ul | (uint)d | 8ul << 8 | 10ul << 20 | 4ul << 39 | more;
                ulong MLeaHi(int d, ulong more) => 0x5bd8000000070000ul | (uint)d | 8ul << 8 | 11ul << 20 | 4ul << 28 | 9ul << 39 | 7ul << 48 | more;
                const ulong NoPred = 7ul << 48, LeaNeg = 1ul << 45, LeaHiX = 1ul << 38, LeaHiNeg = 1ul << 37;
                ulong lea = (a << 4) + b, back = b - (a << 4);
                Maxwell($"maxwell_lea_x_{name}", [.. Words64(a, b), MLea(0, CC | NoPred), MLeaHi(1, LeaHiX), MLea(2, CC | NoPred | LeaNeg), MLeaHi(3, LeaHiX | LeaHiNeg)],
                        (uint)lea, (uint)(lea >> 32), (uint)back, (uint)(back >> 32));
                Maxwell($"maxwell_lea_predicate_{name}", [.. Words64(a, b), MLea(0, 1ul << 48), MSel(1, 1)], (uint)lea, ((a << 4 & 0xffffffff) + (b & 0xffffffff)) >> 32 != 0 ? 0u : 1);
            }
            // LEA.HI with a negated operand: its predicate is the carry, which the negation of 0 has as well
            foreach (ulong a in new[] { 0ul, 1ul, 0x10000000ul, 0x1fffffffful })
            {
                uint high = (uint)(0 - (a << 4) >> 32);
                Maxwell($"maxwell_lea_hi_predicate_{a:x}", [.. Words64(a, 0x500000000), 0x5bd8000000070000ul | 8ul << 8 | 11ul << 20 | 4ul << 28 | 9ul << 39 | 1ul << 37 | 1ul << 48, MSel(1, 1)],
                        high + 5, a == 0 || (ulong)high + 5 > uint.MaxValue ? 0u : 1);
            }
            // both signs of IADD: a + b + 1; the same mode of IMAD, whose .X adds the carry of the sum before it
            const ulong Po = 3ul << 48;
            ulong MImad(int d, ulong more) => 0x5a00000000070000ul | (uint)d | 8ul << 8 | 9ul << 20 | 10ul << 39 | more;
            Maxwell("maxwell_plus_one", [MSet(8, 6), MSet(9, 7), MSet(10, 0xfffffffe), MIadd(0, 8, 9, false, false, false) | Po, MImad(1, 3ul << 51), MIadd(2, 8, 10, false, true, false), MImad(3, 1ul << 49)],
                    14, 41, 4, 41);

            // Conditions: KIL and SYNC that do not happen, the code behind them, and a KIL that does (what is there stays: 0)
            ulong Kil(uint cc) => 0xe330000000070000ul | cc;
            const uint IfZero = 10, IfNotZero = 13;
            ulong[] nonzero = [MSet(8, 3), MSet(9, 4), MIadd(10, 8, 9, false, true, false), MSet(0, 1)];
            Maxwell("maxwell_kil_not", [.. nonzero, Kil(IfZero), MSet(1, 5)], 1, 5);
            Maxwell("maxwell_kil", [.. nonzero, Kil(IfNotZero), MSet(1, 5)], 0, 0);
            // word k is at (k / 3 * 4 + 1 + k % 3) * 8; SSY names word 8: the first SYNC falls through, the second does not
            ulong Word(int k) => (ulong)(k / 3 * 4 + 1 + k % 3) * 8;
            ulong Sync(uint cc) => 0xf0f8000000070000ul | cc;
            Maxwell("maxwell_sync_not", [0xe290000000070000ul | Word(8) - Word(0) - 8 << 20, .. nonzero, Sync(IfZero), MSet(1, 5), Sync(15), MSet(2, 6)], 1, 5, 6);

            // I2F of a byte or half word: its sign after it is taken out. I2F and F2I of 64 bits.
            const ulong Neg = 1ul << 45, Abs = 1ul << 49;
            ulong MI2f(int d, int b, uint from, ulong more = 0, uint to = 2) => 0x5cb8000000070000ul | (uint)d | to << 8 | (from & 3) << 10 | (from & 4) << 11 | (ulong)b << 20 | more;
            ulong MF2i(int d, int b, uint to, uint from = 2) => 0x5cb0000000070000ul | (uint)d | (to & 3) << 8 | (to & 4) << 10 | from << 10 | (ulong)b << 20 | 3ul << 39;
            Maxwell("maxwell_i2f_small", [MSet(8, 0x80fe0005), MI2f(0, 8, 4, Abs | 2ul << 41), MI2f(1, 8, 0, Neg), MI2f(2, 8, 5, 2ul << 41), MI2f(3, 8, 5, Neg | 2ul << 41)], F(2), F(-5), F(-32514), F(32514));
            Maxwell("maxwell_i2f_64", [.. Words64(unchecked((ulong)-30000001024L), 0x8000000000000000), MI2f(0, 8, 7), MI2f(1, 10, 3), MI2f(2, 8, 7, 0, 3)],
                    F(-30000001024f), F(9223372036854775808f), Lo(-30000001024.0), Hi(-30000001024.0));
            Maxwell("maxwell_f2i_64", [MSet(8, F(-3e10f)), MF2i(0, 8, 7), MSet(8, F(3e10f)), MF2i(2, 8, 3)],
                    unchecked((uint)-30000001024L), unchecked((uint)(-30000001024L >> 32)), unchecked((uint)30000001024L), (uint)(30000001024L >> 32));
            // HMUL2.FMZ and HFMA2.FMZ: 0 times infinity is 0
            uint inf = 0x7c007c00;
            Maxwell("maxwell_half_fmz", [MSet(8, inf), MSet(9, 0), MSet(10, 0x3c004000), 0x5d08000000070000ul | 8ul << 8 | 9ul << 20 | 2ul << 39, 0x5d00000000070001ul | 8ul << 8 | 9ul << 20 | 10ul << 39 | 2ul << 37],
                    0, 0x3c004000);

            // Memory: every pixel has 16 bytes of its own in the buffer that c[0][0x110] names. (The lanes of a quad are 0 to 3 of their group of four.)
            ulong[] memory = [0x4c98078000070008ul | 0x44ul << 20, 0x4c98078000070009ul | 0x45ul << 20, 0xf0c8000000070004ul, 0x0400000000070404ul | 3ul << 20, MSet(5, 16), MXmad(4, 4, 5, 255, false, false),
                              MIadd(8, 4, 8, false, false, false)];
            const ulong E = 1ul << 48;
            ulong MStore(int r) => 0xeed8000000070800ul | (uint)r | 1ul << 45 | 4ul << 48;
            ulong MLoad(int r) => 0xeed0000000070800ul | (uint)r | 1ul << 45 | 4ul << 48;
            ulong MAtom(int d, int a, uint op, int b, int offset = 0) => 0xed00000000070000ul | (uint)d | (ulong)a << 8 | (ulong)b << 20 | ((ulong)offset & 0xfffff) << 28 | E | (ulong)op << 52;
            ulong MCas(int d, int b) => 0xeef0000000070800ul | (uint)d | (ulong)b << 20 | E;
            const uint Inc = 3, Dec = 4;
            Maxwell("maxwell_atom_inc", [.. memory, MSet(12, 2), MSet(13, 3), MStore(12), MAtom(0, 8, Inc, 13), MLoad(1), MAtom(2, 8, Inc, 13), MLoad(3)], 2, 3, 3, 0);
            Maxwell("maxwell_atom_dec", [.. memory, MSet(12, 1), MSet(13, 3), MStore(12), MAtom(0, 8, Dec, 13), MLoad(1), MAtom(2, 8, Dec, 13), MLoad(3)], 1, 0, 0, 3);
            Maxwell("maxwell_atom_dec_above", [.. memory, MSet(12, 9), MSet(13, 3), MStore(12), MAtom(0, 8, Dec, 13), MLoad(1), MSet(14, 8), MIadd(14, 4, 14, false, false, false), 0x4c98078000070010ul | 0x44ul << 20, 0x4c9807800007000ful | 0x45ul << 20,
                                                MIadd(14, 14, 16, false, false, false), MAtom(2, 14, 0, 13, -8), MLoad(3)], 9, 3, 3, 6);
            Maxwell("maxwell_atom_cas", [.. memory, MSet(12, 7), MSet(13, 9), MStore(12), MCas(0, 12), MLoad(1), MSet(13, 1), MCas(2, 12), MLoad(3)], 7, 9, 9, 9);

            // The buffer is picked at run time: lanes 0 and 1 of a quad use the one c[0][0x110] names, the others that of c[0][0x120]. What the
            // picked one gives back, the sum of both read apart, the right one read alone, and the picked one's size. (The tests' addresses, one
            // of them just below 4 GB, are no multiples of 16.)
            const ulong P0 = 7ul << 16, NotUsed = 255;
            ulong MCb(int r, uint word, bool p0) => (0x4c98078000070000ul | (uint)r | (ulong)word << 20) & (p0 ? ~P0 : ~0ul);
            ulong MLoadAt(int r, int a, bool p0) => (0xeed0000000070000ul | (uint)r | (ulong)a << 8 | 1ul << 45 | 4ul << 48) & (p0 ? ~P0 : ~0ul);
            ulong MOver(int a, int b) => 0x5b68038000070007ul | (ulong)a << 8 | (ulong)b << 20;       // P0 = a > b, unsigned
            Maxwell("maxwell_buffer_choice", [0xf0c8000000070004ul, 0x0400000000070404ul | 3ul << 20, MSet(5, 16), MXmad(4, 4, 5, 255, false, false), MOver(4, 5),
                                              MCb(14, 0x44, false), MCb(15, 0x45, false), MCb(3, 0x46, false), MCb(16, 0x48, false), MCb(17, 0x49, false),
                                              MCb(8, 0x44, false), MCb(9, 0x45, false), MCb(8, 0x48, true), MCb(9, 0x49, true), MCb(3, 0x4a, true),
                                              MIadd(8, 4, 8, false, true, false), MIadd(9, (int)NotUsed, 9, false, false, true),
                                              MIadd(14, 4, 14, false, true, false), MIadd(15, (int)NotUsed, 15, false, false, true),
                                              MIadd(16, 4, 16, false, true, false), MIadd(17, (int)NotUsed, 17, false, false, true),
                                              MSet(12, 77), MStore(12), MLoad(0), MLoadAt(1, 14, false), MLoadAt(2, 16, false), MIadd(1, 1, 2, false, false, false),
                                              MLoadAt(2, 14, false), MLoadAt(2, 16, true)], 77, 77, 77, 64);

            // The sample mask, in the register behind the colours: one sample, covered or not (what is there stays: 0)
            MaxwellMask("maxwell_mask_on", [MSet(0, 7), MSet(4, 1)], 1, 7);
            MaxwellMask("maxwell_mask_off", [MSet(0, 7), MSet(4, 0)], 1);

            // Not run: the size of a cube array that is sampled, all three directions of a plain texture, and slopes (R12 and R13 for X, then Y)
            ulong Tex(uint dim) => 0xc038000000070000ul | 8ul << 8 | 12ul << 20 | (ulong)dim << 28 | 15ul << 31 | 5ul << 36;
            ulong Txq(ulong mask) => 0xdf48000000070004ul | 255ul << 8 | 1ul << 22 | mask << 31 | 5ul << 36;
            foreach ((uint dim, uint ops) in new[] { (7u, 3u), (3u, 3u), (4u, 3u), (2u, 2u), (6u, 2u) })
            {
                byte[] module = MaxwellSpirv([MSet(4, 0), MSet(5, 0), MSet(6, 0), Tex(dim), Txq(7), MIadd(0, 5, 6, false, false, false)], ShaderStage.Fragment);
                uint size = 0;
                for (int at = 20; at < module.Length; at += (int)(BitConverter.ToUInt32(module, at) >> 16) * 4)
                    if ((BitConverter.ToUInt32(module, at) & 0xffff) == 103) size = BitConverter.ToUInt32(module, at + 4);       // OpImageQuerySizeLod
                uint parts = 0;
                for (int at = 20; at < module.Length; at += (int)(BitConverter.ToUInt32(module, at) >> 16) * 4)
                    if ((BitConverter.ToUInt32(module, at) & 0xffff) == 23 && BitConverter.ToUInt32(module, at + 4) == size) parts = BitConverter.ToUInt32(module, at + 12);
                if (parts != ops) throw new Exception($"TXQ of a texture sampled as {dim}: a size of {parts} parts");
                File.WriteAllBytes(Path.Combine(output, $"maxwell_txq_{dim}.spv"), module);
            }
            File.WriteAllBytes(Path.Combine(output, "maxwell_txd.spv"), MaxwellSpirv([MSet(8, F(0.5f)), MSet(9, F(0.25f)), MSet(12, F(1)), MSet(13, F(2)), MSet(14, F(3)), MSet(15, F(4)),
                0xde00000000070000ul | 8ul << 8 | 12ul << 20 | 2ul << 28 | 15ul << 31 | 5ul << 36 | 7ul << 51], ShaderStage.Fragment));
            // What is left out is named
            var said = new List<string>();
            MaxwellSpirv([0x50c8000000070000ul | 80ul << 20, 0x5c20000000070001ul | 1ul << 43 | 7ul << 39], ShaderStage.Fragment, null, 0, gpu => said.AddRange(gpu.Messages));
            if (said.Count(m => m.Contains("not implemented")) != 2) throw new Exception("left out in silence: " + string.Join("; ", said));

            // PIXLD.COVMASK: one sample, covered
            Maxwell("maxwell_covmask", [MSet(1, 0), MSet(2, 0), MSet(3, 0), 0xefe8000000070000ul | 7ul << 45 | 1ul << 31 | 255ul << 8], 1);
            // A control shader whose outer levels are what control point 2 wrote: LANEID, INVOCATION_ID, AST a[0x80], the vertex, ALD.O, AST.P. Not run
            // here; tests/run.sh checks the module.
            File.WriteAllBytes(Path.Combine(output, "maxwell_control_outputs.spv"), MaxwellSpirv([
                0xf0c8000000070000ul, 0xf0c8000000070001ul | 17ul << 20, 0xeff0000000070001ul | 0x80ul << 20 | 255ul << 8 | 255ul << 39,
                MSet(2, 2), MIadd(2, 2, 0, false, false, false), MIadd(2, 2, 1, true, false, false),
                0xefd8000000070003ul | 0x80ul << 20 | 1ul << 32 | 255ul << 8 | 2ul << 39,
                0xeff0000000070003ul | 1ul << 31 | 255ul << 8 | 255ul << 39], ShaderStage.TessellationControl));

            // Evaluation shaders whose control section names lines, corners and triangles: the module says the same
            foreach ((uint shape, uint spacing, uint order, uint[] modes) in new[] { (0x8e7au, 0x202u, 0x901u, new uint[] { 25, 1 }), (7u, 0x8e7bu, 0x900u, new uint[] { 24, 3 }), (4u, 0x8e7cu, 0x901u, new uint[] { 22, 2 }) })
            {
                byte[] control = new byte[0x848];
                BitConverter.GetBytes(shape).CopyTo(control, 0x738);
                BitConverter.GetBytes(spacing).CopyTo(control, 0x73c);
                BitConverter.GetBytes(order).CopyTo(control, 0x744);
                byte[] module = MaxwellSpirv([MSet(0, 0)], ShaderStage.TessellationEvaluation, control);
                var found = new HashSet<uint>();
                for (int at = 20; at < module.Length; at += (int)(BitConverter.ToUInt32(module, at) >> 16) * 4)
                    if ((BitConverter.ToUInt32(module, at) & 0xffff) == 16) found.Add(BitConverter.ToUInt32(module, at + 8));     // OpExecutionMode
                if (!modes.All(found.Contains)) throw new Exception($"tessellation 0x{shape:x} 0x{spacing:x}: modes {string.Join(",", found)}");
                File.WriteAllBytes(Path.Combine(output, $"maxwell_evaluation_{shape:x}.spv"), module);
            }

            // Forms of Ampere that need textures, memory or an attribute: translated and checked by tests/run.sh, not run. Each word is put
            // together from its fields: destination R0 and R2, Ra R8, Rb R12, mask of the components, predicates T, the shape.
            void Form(string name, uint op, uint shape, ulong hi, params string[] needs)
            {
                ulong lo = op | 7ul << 12 | 0ul << 16 | 8ul << 24 | 12ul << 32 | (ulong)shape << 61;
                Code c = New();
                for (int r = 8; r < 16; r++) c.Set(r, 0);
                c.Insts.Add(SassDecoder.Decode(lo, hi | 7ul << 17, c.Insts.Count * 16));
                c.Add("EXIT", "");
                byte[] header = new byte[0x100];
                BitConverter.GetBytes(5u << 10).CopyTo(header, 0);
                BitConverter.GetBytes(15u).CopyTo(header, 18 * 4);
                BitConverter.GetBytes(0xffffffffu).CopyTo(header, 6 * 4);      // the first generic attributes, perspective
                var gpu = new StaticGpuAccessor(header, 0, 0, ShaderStage.Fragment, null);
                var sp = AmpereTranslator.CreateContext(gpu, new TranslationOptions(TargetLanguage.Spirv, TargetApi.Vulkan, TranslationFlags.None), c.Insts, out var program).Translate();
                if (program.Unsupported.Count != 0 || sp.BinaryCode == null) throw new Exception(name + ": " + string.Join(";", program.Unsupported));
                var ops = new HashSet<string>();
                for (int at = 20; at < sp.BinaryCode.Length; at += (int)(BitConverter.ToUInt32(sp.BinaryCode, at) >> 16) * 4) ops.Add((BitConverter.ToUInt32(sp.BinaryCode, at) & 0xffff).ToString());
                foreach (string need in needs) if (!ops.Contains(need)) throw new Exception($"{name}: no instruction {need} in the module");
                File.WriteAllBytes(Path.Combine(output, name + ".spv"), sp.BinaryCode);
            }
            const ulong Rgba = 2 | 0xful << 8;
            Form("tld4_b_2d", 0x364, 1, Rgba | 2ul << 23, "96");                       // OpImageGather
            Form("tld4_b_cube", 0x364, 3, Rgba, "96");
            Form("tld4_b_array", 0x364, 5, Rgba, "96");
            Form("tld4_b_array_dc", 0x364, 5, Rgba | 1ul << 14, "97");                 // OpImageDrefGather
            Form("tld4_b_f16", 0x364, 1, Rgba | 1ul << 15, "96", "12");                // OpExtInst: two halves in a register
            Form("tmml_ur_2d", 0xf69, 1, 2 | 3ul << 8 | 1ul << 27, "105");
            Form("txq_ur", 0xf6f, 0, 2 | 0xful << 8 | 1ul << 27, "103");               // OpImageQuerySizeLod
            Form("tmml_b_2d", 0x36a, 1, 2 | 3ul << 8, "105");                          // OpImageQueryLod
            Form("txd_b_2d", 0x36d, 1, Rgba, "88");                                    // OpImageSampleExplicitLod
            Form("txq_b_samples", 0x370, 2, 2 | 4ul << 8, "107");                      // OpImageQuerySamples: bits 62 and 63 are the query
            Form("ipa_offset", 0x326, 0, 0x20 | 2ul << 12, "210", "211");              // the slopes

            File.WriteAllLines(Path.Combine(output, "expected.txt"), expected);
            Console.WriteLine($"{expected.Count} programs written to {output}");
            return 0;
        }
    }
}
