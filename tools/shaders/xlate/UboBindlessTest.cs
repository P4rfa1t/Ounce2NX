using Ryujinx.Graphics.Shader;
using Ryujinx.Graphics.Shader.Translation;
using System;
using System.Buffers.Binary;
using System.Linq;
using System.Text.Json.Nodes;

static class UboBindlessTest
{
    private enum Query { None, Size, Samples }

    public static int Run()
    {
        bool ok = true;
        foreach (bool immediate in new[] { false, true })
        {
            ok &= CheckPool(Translate(14, 0x118, Query.None, immediate), "texture(sampler2D(uvec2(");
            ok &= CheckPool(Translate(14, 0x118, Query.Size, immediate), "textureSize(sampler2D(uvec2(");
            ok &= CheckPool(Translate(14, 0x118, Query.Samples, immediate), "textureSamples(sampler2DMS(uvec2(");
        }

        ShaderProgram table = Translate(2, 0x20, Query.None, immediate: false);
        if (table.Info.Textures.Count != 1 ||
            table.Info.Textures[0] is not { Binding: 0, CbufSlot: -1, HandleIndex: 8, ArrayLength: 1 } ||
            table.Code.Contains("sampler2D(uvec2(", StringComparison.Ordinal))
        {
            Console.Error.WriteLine($"ubo-bindless: expected a bound bank-2 sampler at binding 0\n{table.Code}");
            ok = false;
        }

        if (ok)
        {
            Console.WriteLine("ubo-bindless: Ampere UBO sampling and TXQ, bank-2 binding passed");
        }

        return ok ? 0 : 1;
    }

    private static bool CheckPool(ShaderProgram program, string expected)
    {
        string glsl = program.Code;
        if (glsl.Contains(expected, StringComparison.Ordinal) &&
            (glsl.Contains("floatBitsToInt(fp_c14.data[17].z)", StringComparison.Ordinal) ||
             glsl.Contains("floatBitsToUint(fp_c14.data[17].z)", StringComparison.Ordinal)) &&
            program.Info.CBuffers.Any(buffer => buffer.Slot == 14) &&
            program.Info.Textures.All(texture => texture.CbufSlot < 0 || texture.ArrayLength >= 4096))
        {
            return true;
        }

        Console.Error.WriteLine($"ubo-bindless: expected {expected} with a bank-14 UBO and pool bindings\n{glsl}");
        return false;
    }

    private static ShaderProgram Translate(int bank, int byteOffset, Query query, bool immediate)
    {
        const int headerSize = 0x80;
        byte[] code = new byte[headerSize + 4 * 16];
        BinaryPrimitives.WriteInt32LittleEndian(code, (int)ShaderStage.Fragment << 10);
        BinaryPrimitives.WriteInt32LittleEndian(code.AsSpan(0x48), 1); // R0 to color 0.

        const ulong always = 7UL << 12;
        const ulong noWriteBarrier = 7UL << 46;
        const ulong movControl = noWriteBarrier | (0xfUL << 8);
        Emit(0, always | 0xa02 | (2UL << 16) | ((ulong)byteOffset << 38) | ((ulong)bank << 54),
            movControl); // MOV R2, c[bank][byteOffset]
        Emit(1, always | 0x802 | (3UL << 16), movControl); // MOV R3, 0 (TXQ mip level)

        ulong handleWord = ((ulong)(byteOffset / 4) << 40) | ((ulong)bank << 54);
        if (query == Query.None)
        {
            ulong source = immediate ? 0xb60UL | handleWord : 0x361UL | (2UL << 32) | (1UL << 59);
            Emit(2, always | source | (0xffUL << 24) | (1UL << 61),
                (7UL << 17) | (1UL << 8) | 0xff); // TEX R0, (0, 0), c[bank][byteOffset] or R2, 2D
        }
        else
        {
            ulong source = immediate ? 0xb6fUL | (3UL << 24) | handleWord : 0x370UL | (2UL << 24);
            bool samples = query == Query.Samples;
            Emit(2, always | source | (samples ? 1UL << 62 : 0),
                ((samples ? 4UL : 1UL) << 8) | 0xff); // TXQ width or sample count
        }

        Emit(3, always | 0x94d, noWriteBarrier | (7UL << 23) | (1UL << 52)); // EXIT, wait for barrier 0

        var accessor = new Accessor(code, Array.Empty<byte>(), new JsonObject { ["stage"] = "ps" }, null) { Glsl = true };
        var options = new TranslationOptions(TargetLanguage.Glsl, TargetApi.OpenGL, TranslationFlags.Ampere);
        return Translator.CreateContext(0, accessor, options).Translate();

        void Emit(int index, ulong low, ulong high)
        {
            int offset = headerSize + index * 16;
            BinaryPrimitives.WriteUInt64LittleEndian(code.AsSpan(offset), low);
            BinaryPrimitives.WriteUInt64LittleEndian(code.AsSpan(offset + 8), high);
        }
    }
}
