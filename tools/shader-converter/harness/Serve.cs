using System;
using System.Buffers.Binary;
using System.IO;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

namespace SpirvHarness
{
    /// --serve: the game's runtime (nvn_shader_convert.cpp) keeps one of these running and sends it the shaders the game puts together
    /// while it runs. All numbers little endian.
    ///   request:  "XSCQ", u32 id, 16 bytes hash (ASCII), u32 code size, u32 control size, code, control
    ///   answer:   "XSCA", u32 id, u32 ok (1 = SPIR-V follows), u32 SPIR-V size, u32 row size, SPIR-V, row (the results.tsv line, UTF-8)
    /// Answers come in the order they are finished. The end of stdin (the game is gone) ends the process.
    static partial class Program
    {
        const uint RequestMagic = 0x51435358, AnswerMagic = 0x41435358;
        const int MaxBlock = 16 << 20;

        static int Serve()
        {
            using Stream input = Console.OpenStandardInput();
            using Stream output = Console.OpenStandardOutput();
            Console.SetOut(Console.Error);   // nothing but answers on stdout
            object gate = new();
            byte[] head = new byte[32];
            while (input.ReadAtLeast(head, head.Length, throwOnEndOfStream: false) == head.Length)
            {
                uint id = BinaryPrimitives.ReadUInt32LittleEndian(head.AsSpan(4));
                string hash = Encoding.ASCII.GetString(head, 8, 16);
                int codeSize = BinaryPrimitives.ReadInt32LittleEndian(head.AsSpan(24)), ctrlSize = BinaryPrimitives.ReadInt32LittleEndian(head.AsSpan(28));
                if (BinaryPrimitives.ReadUInt32LittleEndian(head) != RequestMagic || codeSize is <= 0 or > MaxBlock || ctrlSize is <= 0 or > MaxBlock) return 3;
                byte[] code = new byte[codeSize], ctrl = new byte[ctrlSize];
                input.ReadExactly(code);
                input.ReadExactly(ctrl);
                // A thread of its own, with a stack for the translator's recursion on large shaders.
                Thread t = new(() => Answer(id, hash, code, ctrl, output, gate), 64 << 20) { IsBackground = true };
                t.Start();
            }
            return 0;
        }

        static void Answer(uint id, string hash, byte[] code, byte[] ctrl, Stream output, object gate)
        {
            Result r;
            byte[] spv = null;
            try
            {
                r = Translate(code, ctrl, out spv);
            }
            catch (Exception e)
            {
                r = new Result { Status = "exception", Error = $"{e.GetType().Name}: {e.Message}" };
                spv = null;
            }
            r.Hash = hash;
            r.Group = "live";
            r.Stages = 1;
            byte[] row = Encoding.UTF8.GetBytes(ResultsRow(r));
            byte[] head = new byte[20];
            BinaryPrimitives.WriteUInt32LittleEndian(head, AnswerMagic);
            BinaryPrimitives.WriteUInt32LittleEndian(head.AsSpan(4), id);
            BinaryPrimitives.WriteUInt32LittleEndian(head.AsSpan(8), spv != null ? 1u : 0u);
            BinaryPrimitives.WriteInt32LittleEndian(head.AsSpan(12), spv?.Length ?? 0);
            BinaryPrimitives.WriteInt32LittleEndian(head.AsSpan(16), row.Length);
            try
            {
                lock (gate)
                {
                    output.Write(head);
                    if (spv != null) output.Write(spv);
                    output.Write(row);
                    output.Flush();
                }
            }
            catch (IOException) { }   // the game is gone; the read loop ends the process
        }
    }
}
