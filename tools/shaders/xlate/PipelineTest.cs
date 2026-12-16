using Ryujinx.Graphics.Shader.Instructions;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;
using Ryujinx.Graphics.Shader.Translation.Optimizations;
using System;
using System.Text.Json.Nodes;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

static class PipelineTest
{
    public static int Run()
    {
        int errors = 0;
        void Check(bool ok, string name)
        {
            if (!ok)
            {
                Console.Error.WriteLine("Pipeline test failed: " + name);
                errors++;
            }
        }

        var host = new JsonObject
        {
            ["QueryHostFoldImmutableC1"] = true,
            ["QueryHostLoopInvariantMotion"] = true,
            ["used_outputs_mask"] = 0x80000001u,
        };
        var job = new JsonObject { ["stage"] = "vs" };
        var gpu = new Accessor([], [0x45, 0x23, 0xc1, 0xff, 1, 0, 0, 0], job, host) { Glsl = true };
        var off = new Accessor([], [], job, null) { Glsl = true };
        Check(!off.QueryHostFoldImmutableC1() && !off.QueryHostLoopInvariantMotion() &&
            off.QueryHostUsedOutputsMask() == uint.MaxValue, "opt-in defaults");
        Check(gpu.QueryHostFoldImmutableC1() && gpu.QueryHostLoopInvariantMotion() &&
            gpu.QueryHostUsedOutputsMask() == 0x80000001u, "host flags");
        job["used_outputs_mask"] = 0u;
        Check(gpu.QueryHostUsedOutputsMask() == 0, "per-job zero mask");
        job["xfb"] = true;
        Check(gpu.QueryHostUsedOutputsMask() == uint.MaxValue, "transform feedback veto");
        job["xfb"] = false;
        job["stage"] = "ps";
        Check(gpu.QueryHostUsedOutputsMask() == uint.MaxValue, "non-vertex stage");

        Operand Fold(Instruction inst, Operand input)
        {
            Operation op = new(inst, Local(), input, Const(2));
            InstEmit.FoldImmutableC1(op, gpu);
            return op.GetSource(0);
        }
        foreach (var inst in new[] { Instruction.CompareLess, Instruction.BranchIfFalse,
            Instruction.BitfieldExtractU32, Instruction.ConditionalSelect, Instruction.Load })
        {
            Operand value = Fold(inst, Cbuf(1, 0));
            Check(value.Type == OperandType.Constant && (uint)value.Value == 0xffc12345u, "raw bits " + inst);
        }
        Check(Fold(Instruction.Multiply, Cbuf(1, 1)).Value == 1, "multiply by one");
        Check(Fold(Instruction.Multiply, Cbuf(1, 0)).Type == OperandType.ConstantBuffer, "ordinary product");
        Check(Fold(Instruction.Add, Cbuf(1, 1)).Type == OperandType.ConstantBuffer, "ordinary add");
        Check(Fold(Instruction.CompareEqual, Cbuf(1, 2)).Type == OperandType.ConstantBuffer &&
              gpu.Notes.Count == 0, "out of range");
        Check(Fold(Instruction.CompareEqual, Cbuf(2, 0)).Type == OperandType.ConstantBuffer, "other bank");
        var index = Local();
        Operation load = new(Instruction.Load, StorageKind.ConstantBuffer, Local(), Const(1), index);
        InstEmit.FoldImmutableC1(load, gpu);
        Check(load.GetSource(1) == index && load.StorageKind == StorageKind.ConstantBuffer, "dynamic binding");

        BasicBlock pre = new(0);
        BasicBlock header = new(1) { ImmediateDominator = pre };
        pre.Next = header;
        header.Branch = header;
        header.Next = new(2);
        pre.Append(new Operation(Instruction.Branch, null, Label()));
        Operation read = new(Instruction.Load, StorageKind.StorageBuffer, Local(), Const(0), Const(2));
        header.Append(read);
        Operation dependent = new(Instruction.Add, Local(), read.Dest, Const(1));
        header.Append(dependent);
        for (int i = 0; i < 8; i++)
        {
            header.Append(new Operation(Instruction.BitwiseAnd, Local(), Cbuf(3, i), Const(7)));
        }
        Operation invalid = new(Instruction.BitfieldExtractS32, Local(), Cbuf(3, 0), Const(30), Const(3));
        header.Operations.AddFirst(invalid);
        Operation valid = new(Instruction.BitfieldExtractU32, Local(), Cbuf(3, 0), Const(5), Const(3));
        header.Operations.AddFirst(valid);
        pre.Branch = header.Next;
        LoopInvariantMotion.RunPass([pre, header]);
        Check(pre.Operations.Count == 1, "conditional preheader");
        pre.Branch = null;
        LoopInvariantMotion.RunPass([pre, header]);
        Check(pre.Operations.Count == 7 && pre.GetLastOp() is Operation { Inst: Instruction.Branch },
            "six hoists before branch");
        Check(pre.Operations.Contains(valid) && header.Operations.Contains(invalid), "bitfield bounds");
        Check(header.Operations.Contains(read) && header.Operations.Contains(dependent), "variant inputs");
        for (int i = 0; i < 32; i++) header.Append(new Operation(Instruction.Add, Local(), Const(i), Const(1)));
        LoopInvariantMotion.RunPass([pre, header]);
        Check(pre.Operations.Count == 7, "pressure veto");

        BasicBlock vs = new();
        void Store(IoVariable io, Operand loc) => vs.Append(new Operation(Instruction.Store,
            StorageKind.Output, null, Const((int)io), loc, Const(0), Const(1)));
        foreach (var io in new[] { IoVariable.Position, IoVariable.PointSize, IoVariable.ClipDistance,
                                   IoVariable.Layer, IoVariable.ViewportIndex }) Store(io, Const(2));
        Store(IoVariable.UserDefined, Const(31));
        Store(IoVariable.UserDefined, Const(2));
        Check(TranslatorContext.PruneOutputs([vs], 1u << 31) == 1u << 31 && vs.Operations.Count == 6,
            "location 31 and system outputs");
        Store(IoVariable.UserDefined, Local());
        Check(TranslatorContext.PruneOutputs([vs], 0) == uint.MaxValue && vs.Operations.Count == 7,
            "dynamic store veto");
        vs.Operations.RemoveLast();
        vs.Append(new Operation(Instruction.Load, StorageKind.Output, Local(), Const((int)IoVariable.UserDefined)));
        Check(TranslatorContext.PruneOutputs([vs], 0) == uint.MaxValue && vs.Operations.Count == 7,
            "output read veto");
        vs.Operations.RemoveLast();
        TranslatorContext.PruneOutputs([vs], 0);
        Check(vs.Operations.Count == 5, "empty mask retains built-ins");
        if (errors == 0) Console.WriteLine("C1 folding, pressure-aware LICM and vertex output masks: passed");
        return errors == 0 ? 0 : 1;
    }
}
