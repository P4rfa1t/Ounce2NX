using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.StructuredIr;
using Ryujinx.Graphics.Shader.Translation;
using System.Collections.Generic;
using System.Linq;

namespace Ryujinx.Graphics.Shader.CodeGen.Glsl
{
    static class FragmentPrecision
    {
        public static HashSet<AstOperand> FindRelaxedLocals(CodeGenContext context, StructuredFunction function)
        {
            if (!context.HostCapabilities.RelaxFragmentPrecise || context.Definitions.Stage != ShaderStage.Fragment)
            {
                return null;
            }

            // Only ordinary FP32 add/multiply and their copies can lose a qualifier.
            // All definitions of a local must qualify, including assignments across branches.
            var relaxed = new HashSet<AstOperand>(function.Locals.Where(local =>
                local.VarType == AggregateType.FP32 && !local.AddressTaken && local.Defs.Count != 0 &&
                local.Defs.All(def => def is AstAssignment assignment &&
                    (IsArithmetic(assignment.Source) || assignment.Source is AstOperand
                        { Type: OperandType.LocalVariable, VarType: AggregateType.FP32 }))));
            var required = new Stack<AstOperand>();

            void RequireExact(IAstNode node)
            {
                if (node is AstOperand operand && relaxed.Remove(operand))
                {
                    required.Push(operand);
                }
                else if (node is AstOperation operation)
                {
                    for (int i = 0; i < operation.SourcesCount; i++)
                    {
                        RequireExact(operation.GetSource(i));
                    }
                }
            }

            // The structured IR can inline expressions. Walk floating arithmetic but
            // keep inputs to any other op exact, including comparisons and conversions.
            void CheckExpression(IAstNode node)
            {
                if (node is AstOperation operation)
                {
                    if (!IsArithmetic(operation))
                    {
                        RequireExact(operation);
                        return;
                    }

                    for (int i = 0; i < operation.SourcesCount; i++)
                    {
                        CheckExpression(operation.GetSource(i));
                    }
                }
            }

            var visitor = new AstBlockVisitor(function.MainBlock);
            visitor.BlockEntered += (_, e) => RequireExact(e.Block.Condition);
            foreach (IAstNode node in visitor.Visit())
            {
                if (node is AstAssignment assignment)
                {
                    if (assignment.Destination is AstOperand dest && relaxed.Contains(dest))
                    {
                        CheckExpression(assignment.Source);
                    }
                    else
                    {
                        RequireExact(assignment.Source);
                    }
                }
                else if (node is AstOperation op)
                {
                    int firstFloatOutput = FirstFloatOutput(context, op);
                    for (int i = 0; i < op.SourcesCount; i++)
                    {
                        if (i >= firstFloatOutput)
                        {
                            CheckExpression(op.GetSource(i));
                        }
                        else
                        {
                            RequireExact(op.GetSource(i));
                        }
                    }
                }
            }

            // A protected use pins every reaching definition, even along loop-carried
            // dependencies or through a local whose assignment was already visited.
            while (required.TryPop(out AstOperand operand))
            {
                foreach (AstAssignment assignment in operand.Defs.Cast<AstAssignment>())
                {
                    RequireExact(assignment.Source);
                }
            }

            return relaxed;
        }

        private static bool IsArithmetic(IAstNode node) =>
            node is AstOperation { ForcePrecise: false } op &&
            op.Inst is (Instruction.FP32 | Instruction.Add) or (Instruction.FP32 | Instruction.Multiply);

        private static int FirstFloatOutput(CodeGenContext context, AstOperation op)
        {
            if (op.Inst == Instruction.Store && op.StorageKind == StorageKind.Output &&
                op.SourcesCount == 4 &&
                op.GetSource(0) is AstOperand { Type: OperandType.Constant, Value: (int)IoVariable.FragmentOutputColor } &&
                op.GetSource(1) is AstOperand { Type: OperandType.Constant } target &&
                (context.Definitions.GetFragmentOutputColorType(target.Value) & AggregateType.ElementTypeMask) == AggregateType.FP32)
            {
                return 3;
            }

            if (op is AstTextureOperation { Inst: Instruction.ImageStore } image &&
                image.Format != TextureFormat.Unknown && image.Format.GetComponentType() == AggregateType.FP32)
            {
                // This follows InstGenMemory's source order: optional image index,
                // integer coordinates (including the array layer), then float payload.
                int index = context.Properties.Images[image.GetTextureSetAndBinding()].ArrayLength != 1 ? 1 : 0;
                return index + image.Type.Dimensions + ((image.Type & SamplerType.Array) != 0 ? 1 : 0);
            }

            return op.SourcesCount;
        }
    }
}
