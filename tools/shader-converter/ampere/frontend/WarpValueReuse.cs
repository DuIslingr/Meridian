using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using System.Collections.Generic;

namespace Ryujinx.Graphics.Shader.Translation.Optimizations
{
    /// The per-lane form of a tensor product (HMMA, AmpereEmit.cs) fetches both matrices from the other lanes of the warp. Consecutive
    /// products share one of the two, so the same shuffles come out again and again. Inside a basic block every lane runs the same
    /// instructions, and after SSA an operand names one value: an operation with the same operands has the same result, and the later one
    /// takes the earlier one's. Only for programs with packed half products; every other program is left exactly as it was.
    static class WarpValueReuse
    {
        private readonly record struct Key(Instruction Inst, StorageKind Storage, int Index, object A, object B);

        public static bool RunPass(BasicBlock[] blocks)
        {
            if (!HasPackedProducts(blocks)) return false;

            bool modified = false;
            foreach (BasicBlock block in blocks)
            {
                Dictionary<Key, Operand> known = [];
                foreach (INode node in block.Operations)
                {
                    if (node is not Operation op || !IsPure(op) || op.DestsCount != 1 || op.Dest?.Type != OperandType.LocalVariable) continue;

                    object a = Identity(op.GetSource(0)), b = op.SourcesCount > 1 ? Identity(op.GetSource(1)) : null;
                    if (a == null || (op.SourcesCount > 1 && b == null)) continue;

                    Key key = new(op.Inst, op.StorageKind, op.Index, a, b);
                    if (known.TryGetValue(key, out Operand earlier))
                    {
                        op.TurnIntoCopy(earlier);
                        modified = true;
                    }
                    else
                    {
                        known.Add(key, op.Dest);
                    }
                }
            }
            return modified;
        }

        private static bool HasPackedProducts(BasicBlock[] blocks)
        {
            foreach (BasicBlock block in blocks)
            {
                foreach (INode node in block.Operations)
                {
                    if (node is Operation { Inst: Instruction.HalfFusedMultiplyAdd2x16 }) return true;
                }
            }
            return false;
        }

        // Integer forms only: the floating point ones carry the FP32 bit in Inst.
        private static bool IsPure(Operation op) => op.Inst switch
        {
            Instruction.Add or Instruction.BitwiseAnd or Instruction.ShiftLeft or Instruction.ShiftRightU32 or
            Instruction.Shuffle or Instruction.HalfShuffle2x16 => op.SourcesCount == 2,
            Instruction.Load => op.StorageKind == StorageKind.Input && op.SourcesCount == 1 &&
                                op.GetSource(0) is { Type: OperandType.Constant, Value: (int)IoVariable.SubgroupLaneId },
            _ => false,
        };

        // A local variable is one value after SSA; a constant is its number. Anything else (registers, arguments) is not compared.
        // Copies made by this pass (or not propagated yet) stand for their source, so that chains of equal operations match in one go.
        private static object Identity(Operand o) => o.Type switch
        {
            OperandType.LocalVariable when o.AsgOp is Operation { Inst: Instruction.Copy } copy && Identity(copy.GetSource(0)) is object source => source,
            OperandType.LocalVariable => o,
            OperandType.Constant => o.Value,
            _ => null,
        };
    }
}
