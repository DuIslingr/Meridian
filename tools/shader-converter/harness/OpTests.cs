// SPDX-License-Identifier: MIT
// Small fragment programs of Ampere instructions with the results they must leave in R0 to R3, for tests/run_programs.cpp, which runs them:
// spirv_harness --op-tests <folder> writes <name>.spv and expected.txt (name, four words).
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

            // halves rounded: 2.5 in the lower half and -3.5 in the upper one of R8
            uint halves = (uint)BitConverter.HalfToUInt16Bits((Half)(-3.5f)) << 16 | BitConverter.HalfToUInt16Bits((Half)2.5f);
            uint H(float f) => BitConverter.HalfToUInt16Bits((Half)f);
            O upper = R(8) with { Suffixes = [".H1"] };
            Test("frnd_f16", New().Set(8, halves).Add("FRND", "F16", R(0), R(8)).Add("FRND", "F16.FLOOR", R(1), upper).Add("FRND", "F16.CEIL", R(2), R(8)).Add("FRND", "F32.F16.TRUNC", R(3), upper),
                 H(2), H(-4), H(3), F(-3));

            // Words: the size of HMMA is bits 75 and 78 (76 is the result's type); the width of ATOMG's address is bit 70 (90 is the operation's).
            void Decodes(ulong lo, ulong hi, string text)
            {
                SassInst i = SassDecoder.Decode(lo, hi, 0);
                string got = i.Opcode + string.Concat(i.Mods.Select(m => "." + m)) + " " + string.Join(", ", i.Operands.Select(o => o.Kind == OperandKind.Mem ? o.Text : ""));
                if (!got.Contains(text)) throw new Exception($"decoded {got}, not {text}");
            }
            Decodes(0x000000060408723c, 0x0000000000001808, "HMMA.16816.F32");
            Decodes(0x000000060408723c, 0x0000000000000808, "HMMA.16816.F16");
            Decodes(0x000000060408723c, 0x0000000000001008, "HMMA.1688.F32");
            if (SassDecoder.Decode(0x00000002040079a8, 0x00000000080e0044, 0).Operands.Any(o => o.Text != null && o.Text.Contains(".U32"))) throw new Exception("ATOMG: a 64-bit address taken for 32 bits");
            if (!SassDecoder.Decode(0x00000002040079a8, 0x00000000080e0004, 0).Operands.Any(o => o.Text != null && o.Text.Contains(".U32"))) throw new Exception("ATOMG: a 32-bit address taken for 64 bits");

            // Switch 1: words of Maxwell instructions (three behind each scheduling word), after a header of 0x50 bytes
            byte[] MaxwellSpirv(ulong[] words, ShaderStage stage)
            {
                const ulong Exit = 0xe30000000007000f;
                byte[] header = new byte[0x50];
                BitConverter.GetBytes((stage == ShaderStage.Fragment ? 2u : 1u) | 3u << 5 | (uint)stage << 10).CopyTo(header, 0);
                BitConverter.GetBytes(3u << 24).CopyTo(header, 2 * 4);     // control points
                BitConverter.GetBytes(15u).CopyTo(header, 18 * 4);
                var code = new List<byte>(header);
                ulong[] all = [.. words, Exit];
                for (int k = 0; k < all.Length; k++)
                {
                    if (k % 3 == 0) code.AddRange(new byte[8]);
                    code.AddRange(BitConverter.GetBytes(all[k]));
                }
                var gpu = new StaticGpuAccessor(code.ToArray(), 0, 0, stage, null);
                return Translator.CreateContext(0, gpu, new TranslationOptions(TargetLanguage.Spirv, TargetApi.Vulkan, TranslationFlags.None)).Translate().BinaryCode;
            }
            void Maxwell(string name, ulong[] words, params uint[] want)
            {
                File.WriteAllBytes(Path.Combine(output, name + ".spv"), MaxwellSpirv(words, ShaderStage.Fragment));
                expected.Add(name + string.Concat(Enumerable.Range(0, 4).Select(k => " " + (k < want.Length ? want[k] : 0).ToString("x8"))));
            }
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
            // PIXLD.COVMASK: one sample, covered
            Maxwell("maxwell_covmask", [MSet(1, 0), MSet(2, 0), MSet(3, 0), 0xefe8000000070000ul | 7ul << 45 | 1ul << 31 | 255ul << 8], 1);
            // A control shader whose outer levels are what control point 2 wrote: LANEID, INVOCATION_ID, AST a[0x80], the vertex, ALD.O, AST.P. Not run
            // here; tests/run.sh checks the module.
            File.WriteAllBytes(Path.Combine(output, "maxwell_control_outputs.spv"), MaxwellSpirv([
                0xf0c8000000070000ul, 0xf0c8000000070001ul | 17ul << 20, 0xeff0000000070001ul | 0x80ul << 20 | 255ul << 8 | 255ul << 39,
                MSet(2, 2), MIadd(2, 2, 0, false, false, false), MIadd(2, 2, 1, true, false, false),
                0xefd8000000070003ul | 0x80ul << 20 | 1ul << 32 | 255ul << 8 | 2ul << 39,
                0xeff0000000070003ul | 1ul << 31 | 255ul << 8 | 255ul << 39], ShaderStage.TessellationControl));
            File.WriteAllLines(Path.Combine(output, "expected.txt"), expected);
            Console.WriteLine($"{expected.Count} programs written to {output}");
            return 0;
        }
    }
}
