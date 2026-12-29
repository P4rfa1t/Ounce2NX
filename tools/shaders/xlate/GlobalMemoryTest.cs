using Ryujinx.Graphics.Shader;
using Ryujinx.Graphics.Shader.Translation;
using System;
using System.Buffers.Binary;
using System.Text.Json.Nodes;

static class GlobalMemoryTest
{
    public static int Run()
    {
        // Synthetic compute program. The address has no driver descriptor.
        // Check the LDG -> ATOMG -> STG chain, including both address halves.
        byte[] code = new byte[6 * 16];
        const ulong always = 7UL << 12;
        const ulong control = 7UL << 46;
        Emit(0, 0x802 | (2UL << 16) | (256UL << 32), control | 0xf00);
        Emit(1, 0x802 | (3UL << 16) | (5UL << 32), control | 0xf00);
        Emit(2, 0x381 | (2UL << 24), 0x900);
        Emit(3, 0x3a8 | (4UL << 16) | (2UL << 24), 0x100 | (1UL << 52));
        Emit(4, 0x386 | (2UL << 24) | (4UL << 32) | (4UL << 40), control | 0x900 | (1UL << 52));
        Emit(5, 0x94d, control | (7UL << 23));

        var job = new JsonObject { ["stage"] = "cs" };
        var accessor = new Accessor(code, job, null) { Glsl = true };
        var options = new TranslationOptions(TargetLanguage.Glsl, TargetApi.OpenGL,
            TranslationFlags.Compute | TranslationFlags.Ampere);
        var shader = Translator.CreateContext(0, accessor, options).Translate();
        if (shader.Info.SBuffers.Count != 0 ||
            !shader.Code.Contains("o2nLoad(uint(a1), uint(a0))") ||
            !shader.Code.Contains("o2nAtomicAdd(uint(a1), uint(a0), uint(a2))") ||
            !shader.Code.Contains("o2nStore(uint(a1), uint(a0), uint(a2))"))
        {
            Console.Error.WriteLine(shader.Code);
            return 1;
        }
        var host = new JsonObject { ["QueryHostRawWindow"] = true };
        foreach (ulong op in new ulong[] { 1, 2 })
        {
            Emit(3, 0x3a8 | (4UL << 16) | (2UL << 24), 0x300 | (op << 23) | (1UL << 52));
            shader = Translator.CreateContext(0, accessor, options).Translate();
            if (shader.Info.SBuffers.Count != 0 ||
                !shader.Code.Contains(op == 1 ? "o2nAtomicMinS32(" : "o2nAtomicMaxS32("))
            {
                Console.Error.WriteLine(shader.Code);
                return 1;
            }

            var window = new Accessor(code, job, host) { Glsl = true };
            shader = Translator.CreateContext(0, window, options).Translate();
            if (shader.Info.SBuffers.Count != 4 || shader.Code.Contains("o2nStore(") ||
                !shader.Code.Contains("atomicCompSwap(") || !shader.Code.Contains(op == 1 ? "min(" : "max("))
            {
                Console.Error.WriteLine(shader.Code);
                return 1;
            }
        }

        // Byte and halfword stores replace only their bits in the aligned word.
        foreach (ulong width in new ulong[] { 0, 2 })
        {
            Emit(4, 0x386 | (2UL << 24) | (4UL << 32) | (6UL << 40), control | 0x100 | (width << 9) | (1UL << 52));
            shader = Translator.CreateContext(0, accessor, options).Translate();
            if (shader.Info.SBuffers.Count != 0 || shader.Code.Contains("o2nStore(") ||
                !shader.Code.Contains("o2nLoad(") || !shader.Code.Contains("o2nAtomicCompareAndSwap(") ||
                !shader.Code.Contains("bitfieldInsert("))
            {
                Console.Error.WriteLine(shader.Code);
                return 1;
            }
        }

        // A game UBO holds an address, not a driver SSBO descriptor.
        // The high word must survive the addition of the dynamic byte
        // offset and the second word of this 64-bit load.
        Emit(0, 0xab9 | (4UL << 16) | (0x40UL << 38) | (16UL << 54), control | (5UL << 9));
        Emit(1, 0xa02 | (2UL << 16) | (3UL << 54), control | 0xf00);
        const ulong uniformAddress = 1UL << 27;
        Emit(2, 0x981 | (2UL << 24) | (4UL << 32), uniformAddress | 0xb00);
        Emit(3, 0x986 | (2UL << 24) | (8UL << 40), control | uniformAddress | 0xb04 | (1UL << 52));
        Emit(4, 0x94d, control | (7UL << 23));
        shader = Translator.CreateContext(0, accessor, options).Translate();
        if (shader.Info.SBuffers.Count != 0 ||
            !shader.Code.Contains("o2nLoad(") || !shader.Code.Contains("o2nStore(") ||
            !shader.Code.Contains("c16.data[4].x") || !shader.Code.Contains("c16.data[4].y") ||
            !shader.Code.Contains("c3.data[0].x") || !shader.Code.Contains(" < "))
        {
            Console.Error.WriteLine(shader.Code);
            return 1;
        }
        Console.WriteLine("global-memory: native loads, stores, atomics, subword CAS, embedded pointer and mapped atomics passed");
        return 0;

        void Emit(int i, ulong low, ulong high)
        {
            BinaryPrimitives.WriteUInt64LittleEndian(code.AsSpan(i * 16), low | always);
            BinaryPrimitives.WriteUInt64LittleEndian(code.AsSpan(i * 16 + 8), high);
        }
    }
}
