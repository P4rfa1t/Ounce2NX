using Ryujinx.Graphics.Shader;
using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json.Nodes;

static class ResourceLimitTest
{
    const ulong Control = 7UL << 46;
    const ulong Mov = Control | 0xf00 | (1UL << 52); // wait for the previous TEX
    const ulong Tex = (7UL << 17) | 0x1ff;
    const ulong C2 = 2UL << 54;

    // A fragment shader with a single live output (R0).
    static ShaderProgram Fragment(List<(ulong Low, ulong High)> ops)
    {
        ops.Add((0x94d, Control | (7UL << 23) | (1UL << 52)));
        byte[] code = new byte[0x80 + ops.Count * 16];
        BinaryPrimitives.WriteInt32LittleEndian(code, (int)ShaderStage.Fragment << 10);
        BinaryPrimitives.WriteInt32LittleEndian(code.AsSpan(0x48), 1);
        for (int i = 0; i < ops.Count; i++)
        {
            BinaryPrimitives.WriteUInt64LittleEndian(code.AsSpan(0x80 + i * 16), ops[i].Low | 0x7000);
            BinaryPrimitives.WriteUInt64LittleEndian(code.AsSpan(0x88 + i * 16), ops[i].High);
        }
        var job = new JsonObject { ["stage"] = "ps", ["key"] = "test" };
        return Program.Translate(code, [], job, null, true, false, false).Item1;
    }

    static ShaderProgram Combined(int count)
    {
        List<(ulong, ulong)> ops = [(0x802, Mov), (0x10802, Mov)];
        for (int i = 1; i <= count; i++)
        {
            // Combine a texture word with an immediate sampler, then use
            // the sample as the next coordinate so every read stays live.
            ops.Add((0x20a02 | C2 | (0x168UL << 38), Mov));
            ops.Add((0x2020812 | ((ulong)i << 52), Control | (7UL << 17) | 0xfcff));
            ops.Add((0x361 | (2UL << 32) | (1UL << 59) | (1UL << 61), Tex));
        }
        return Fragment(ops);
    }

    public static int Run()
    {
        var depth = Fragment([(0xb6f | C2 | (0x120UL << 38) | (255UL << 24), 0x4ff)]);
        var offset = Fragment([(0x20a02 | (3UL << 54), Mov),
            (0xb60 | C2 | (0x20UL << 38) | (255UL << 24) | (2UL << 32) | (1UL << 61),
             Tex | (1UL << 23) | (1UL << 12))]);
        var full = Combined(32);
        var overflow = Combined(33);
        // Elimination consumes the first bank-2 handle. Fifteen live
        // uniform banks plus support must still fit in the hardware table.
        List<(ulong, ulong)> ops = [(0x20a02 | C2 | (0x20UL << 38), Mov),
            (0x361 | (255UL << 24) | (2UL << 32) | (1UL << 59) | (1UL << 61), Tex)];
        for (ulong bank = 3; bank <= 17; bank++)
            ops.Add((0xa21 | (bank << 54), Control | (1UL << 52)));
        var uniforms = Fragment(ops);
        bool ok = true;
        Check(depth.Code.Contains("sampler3D") && depth.Code.Contains(".b"), "immediate TXQ");
        Check(offset.Code.Contains("textureSize(") && !offset.Code.Contains("textureQueryLod(") &&
              !offset.Code.Contains("textureLodOffset("), "explicit LOD offset");
        Check(full.Info.Textures.Count == 32 && !full.Code.Contains("sampler2D(uvec2("), "32 static samplers");
        Check(overflow.Code.Contains("sampler2D(uvec2(") && overflow.Info.CBuffers.Any(b => b.Slot == 2) &&
              !Program.NeedsPoolSamplers(overflow.Info.Textures), "combined sampler overflow");
        Check(uniforms.Info.CBuffers.Count == 15 && uniforms.Info.CBuffers.All(b => b.Binding is > 0 and < 16) &&
              !uniforms.Code.Contains("binding = 16,") && !uniforms.Code.Contains("uniform _fp_c2\n"), "uniform compaction");
        if (ok) Console.WriteLine("resource limits: immediate TXQ, offsets, sampler and UBO pressure passed");
        return ok ? 0 : 1;

        void Check(bool passed, string name)
        {
            if (passed) return;
            Console.Error.WriteLine($"resource limits: failed {name}");
            ok = false;
        }
    }
}
