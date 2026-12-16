using Ryujinx.Graphics.Shader;
using Ryujinx.Graphics.Shader.Translation;
using System;
using System.Buffers.Binary;
using System.Text.Json.Nodes;

static class PackedHalfTest
{
    public static int Run()
    {
        int failures = 0;
        byte[] code = new byte[6 * 16];
        const ulong control = 7UL << 46;
        void Emit(int i, ulong low, ulong high)
        {
            BinaryPrimitives.WriteUInt64LittleEndian(code.AsSpan(i * 16), low | (7UL << 12));
            BinaryPrimitives.WriteUInt64LittleEndian(code.AsSpan(i * 16 + 8), high | control);
        }

        // MOV from three different constant words, then store the result to shared memory.
        for (ulong i = 0; i < 3; i++)
        {
            Emit((int)i, 0xa02 | (i << 16) | (i << 40) | (3UL << 54), 0xf00);
        }
        Emit(4, 0x388 | (255UL << 24) | (3UL << 32), 0x800);
        Emit(5, 0x94d, 7UL << 23);

        string Translate(bool enabled)
        {
            var job = new JsonObject { ["stage"] = "cs", ["shared"] = 16 };
            var acc = new Accessor(code, Array.Empty<byte>(), job, null) { Glsl = true, PackedFp16 = enabled };
            var options = new TranslationOptions(TargetLanguage.Glsl, TargetApi.OpenGL,
                TranslationFlags.Compute | TranslationFlags.Ampere);
            return Translator.CreateContext(0, acc, options).Translate().Code;
        }

        foreach (var (opcode, name) in new[] { (0x230UL, "o2nHadd2"), (0x232UL, "o2nHmul2"), (0x231UL, "o2nHfma2") })
        {
            // A/B/C swizzles and signs, SAT, F32/merge fields, RELU, FTZ and lane rotation.
            foreach (int bit in new[] { 0, 60, 61, 62, 63, 72, 73, 74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84, 86 })
            {
                ulong low = opcode | (3UL << 16) | (1UL << 32);
                ulong high = opcode == 0x231 ? 2UL : 0UL;
                if (bit >= 64) high |= 1UL << (bit - 64);
                else if (bit != 0) low |= 1UL << bit;
                Check(low, high, bit == 0);
            }
            Check(opcode | (3UL << 16) | (1UL << 32) | (3UL << 60), 2, false);
            foreach (int shift in new[] { 74, 78, 81 })
            {
                Check(opcode | (3UL << 16) | (1UL << 32), 2 | (3UL << (shift - 64)), false);
            }
            if (opcode == 0x231) Check(0x235 | (3UL << 16) | (1UL << 32), 2, false);

            void Check(ulong low, ulong high, bool native)
            {
                Emit(3, low, high);
                string scalar = Translate(false);
                string packed = Translate(true);
                if (!scalar.Contains("unpackHalf2x16") || scalar.Contains(name + "(") ||
                    (native ? !scalar.Contains(" packHalf2x16(") || !packed.Contains(name + "(") ||
                                packed.Contains("unpackHalf2x16") : scalar != packed))
                {
                    Console.Error.WriteLine($"{name} {low:x16} {high:x16}\n{scalar}\n{packed}");
                    failures++;
                }
            }
        }
        if (failures != 0) return 1;
        Console.WriteLine("packed half: add, multiply, FMA and scalar fallbacks passed");
        return 0;
    }
}
