using Ryujinx.Graphics.Shader;
using Ryujinx.Graphics.Shader.CodeGen;
using Ryujinx.Graphics.Shader.CodeGen.Glsl;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.StructuredIr;
using Ryujinx.Graphics.Shader.Translation;
using System;

static class FragmentPrecisionTest
{
    static AstOperand Constant(int value) => new(OperandType.Constant, value);

    static string DeclarationsFor(ShaderStage stage, bool relax)
    {
        var block = new AstBlock(AstBlockType.Main);
        var function = new StructuredFunction(block, "test", AggregateType.Void, [], []);
        var input = new AstOperand(OperandType.Argument) { VarType = AggregateType.FP32 };
        AstOperand Assign(AggregateType type, IAstNode value)
        {
            var local = new AstOperand(OperandType.LocalVariable) { VarType = type };
            function.Locals.Add(local);
            block.Add(new AstAssignment(local, value));
            return local;
        }

        var product = Assign(AggregateType.FP32, new AstOperation(Instruction.FP32 | Instruction.Multiply, input, input));
        var sum = Assign(AggregateType.FP32, new AstOperation(Instruction.FP32 | Instruction.Add, product, input));
        var bitsProduct = Assign(AggregateType.FP32, new AstOperation(Instruction.FP32 | Instruction.Multiply, input, input));
        var bitsSum = Assign(AggregateType.FP32, new AstOperation(Instruction.FP32 | Instruction.Add, bitsProduct, input));
        _ = Assign(AggregateType.S32, new AstOperation(Instruction.BitwiseAnd, bitsSum, Constant(255)));
        var depth = Assign(AggregateType.FP32, new AstOperation(Instruction.FP32 | Instruction.Add, input, input));
        var bias = Assign(AggregateType.FP32,
            new AstOperation(Instruction.FP32 | Instruction.Add, StorageKind.None, true, [input, input], 2));

        foreach (var value in new[] { sum, bias })
        {
            block.Add(new AstOperation(Instruction.Store, StorageKind.Output, false,
                [Constant((int)IoVariable.FragmentOutputColor), Constant(0), Constant(0), value], 4));
        }
        block.Add(new AstOperation(Instruction.Store, StorageKind.Output, false,
            [Constant((int)IoVariable.FragmentOutputDepth), depth], 2));

        var capabilities = new HostCapabilities(false, false, false, false, false, false, false,
            false, false, false, false, relaxFragmentPrecise: relax);
        var definitions = new ShaderDefinitions(stage, default, false, 1, default, 1);
        var context = new CodeGenContext(null, new CodeGenParameters(default, definitions, null,
            capabilities, null, TargetApi.OpenGL));
        Declarations.DeclareLocals(context, function);
        return context.GetCode();
    }

    public static int Run()
    {
        string baseline = DeclarationsFor(ShaderStage.Fragment, false);
        string relaxed = DeclarationsFor(ShaderStage.Fragment, true);
        string[] before = baseline.Split('\n', StringSplitOptions.RemoveEmptyEntries);
        string[] after = relaxed.Split('\n', StringSplitOptions.RemoveEmptyEntries);
        bool ok = before.Length == 7 && after.Length == before.Length &&
                  before[0].StartsWith("precise float ") && before[1].StartsWith("precise float ") &&
                  after[0] == before[0]["precise ".Length..] && after[1] == before[1]["precise ".Length..] &&
                  before[2].StartsWith("precise float ") && before[3].StartsWith("precise float ") &&
                  before[4].StartsWith("int ") && before[5].StartsWith("precise float ") &&
                  before[6].StartsWith("precise float ") &&
                  before.AsSpan(2).SequenceEqual(after.AsSpan(2)) &&
                  DeclarationsFor(ShaderStage.Vertex, true) == DeclarationsFor(ShaderStage.Vertex, false) &&
                  DeclarationsFor(ShaderStage.Geometry, true) == DeclarationsFor(ShaderStage.Geometry, false);
        Console.WriteLine($"fragment precise: {(ok ? "passed" : "FAILED")}");
        return ok ? 0 : 1;
    }
}
