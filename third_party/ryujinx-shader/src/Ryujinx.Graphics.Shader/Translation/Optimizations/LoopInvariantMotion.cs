using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using System.Linq;

namespace Ryujinx.Graphics.Shader.Translation.Optimizations
{
    static class LoopInvariantMotion
    {
        // Only move header operations into an existing unconditional preheader.
        // All inputs must already be available there. Never speculate loads,
        // division, variable shifts, float-to-int casts or derivative operations.
        private static bool Safe(Operation op)
        {
            if (op.DestsCount != 1 || op.Dest.Type != OperandType.LocalVariable) return false;
            if (op.Inst is Instruction.ShiftLeft or Instruction.ShiftRightS32 or Instruction.ShiftRightU32)
            {
                return op.GetSource(1) is { Type: OperandType.Constant, Value: >= 0 and < 32 };
            }
            if (op.Inst is Instruction.BitfieldExtractS32 or Instruction.BitfieldExtractU32 or Instruction.BitfieldInsert)
            {
                Operand offset = op.GetSource(op.SourcesCount - 2);
                Operand width = op.GetSource(op.SourcesCount - 1);
                return offset.Type == OperandType.Constant && width.Type == OperandType.Constant &&
                    (uint)offset.Value < 32 && width.Value > 0 && width.Value <= 32 - offset.Value;
            }
            return op.Inst is Instruction.Add or Instruction.Subtract or Instruction.Multiply or
                Instruction.BitwiseAnd or Instruction.BitwiseOr or Instruction.BitwiseExclusiveOr or
                Instruction.BitwiseNot or Instruction.BitCount or Instruction.BitfieldReverse or
                Instruction.ConvertS32ToFP32 or Instruction.ConvertU32ToFP32;
        }

        public static void RunPass(BasicBlock[] blocks)
        {
            // Deliberately overestimate pressure by counting SSA definitions,
            // including dead and non-overlapping intervals, across the function.
            int budget = 32 - blocks.Sum(b => b.Operations.Sum(n => n.DestsCount));
            foreach (BasicBlock header in blocks)
            {
                if (budget <= 0) return;
                BasicBlock pre = header.ImmediateDominator;
                if (pre == null || pre == header || header.Predecessors.Count != 2 ||
                    !header.Predecessors.Contains(pre) || (pre.Next ?? pre.Branch) != header ||
                    (pre.Next != null && pre.Branch != null)) continue;

                BasicBlock latch = header.Predecessors.FirstOrDefault(b => b != pre);
                while (latch != null && latch != header && latch != latch.ImmediateDominator)
                {
                    latch = latch.ImmediateDominator;
                }
                if (latch != header) continue;

                int moved = 0;
                for (var node = header.Operations.First; node != null && moved < 6 && budget > 0;)
                {
                    var current = node;
                    node = node.Next;
                    if (current.Value is not Operation op || !Safe(op)) continue;
                    bool invariant = true;
                    for (int i = 0; i < op.SourcesCount; i++)
                    {
                        Operand src = op.GetSource(i);
                        invariant &= src.Type is OperandType.Constant or OperandType.ConstantBuffer ||
                            (src.Type == OperandType.LocalVariable && src.AsgOp != null &&
                             pre.Operations.Contains(src.AsgOp));
                    }
                    if (!invariant) continue;
                    header.Operations.Remove(current);
                    pre.Append(op);
                    moved++;
                    budget--;
                }
            }
        }
    }
}
