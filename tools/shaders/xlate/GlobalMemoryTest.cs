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
        var accessor = new Accessor(code, Array.Empty<byte>(), job, null) { Glsl = true };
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
            var window = new Accessor(code, Array.Empty<byte>(), job, host) { Glsl = true };
            shader = Translator.CreateContext(0, window, options).Translate();
            if (shader.Info.SBuffers.Count != 4 || shader.Code.Contains("o2nStore(") ||
                !shader.Code.Contains("atomicCompSwap(") || !shader.Code.Contains(op == 1 ? "min(" : "max("))
            {
                Console.Error.WriteLine(shader.Code);
                return 1;
            }
        }
        host["QueryHostThirdRawWindow"] = true;
        var third = new Accessor(code, Array.Empty<byte>(), job, host) { Glsl = true };
        shader = Translator.CreateContext(0, third, options).Translate();
        if (shader.Info.SBuffers.Count != 5 || shader.Code.Contains("o2nStore(") ||
            shader.Code.Split("atomicCompSwap(").Length < 4)
        {
            Console.Error.WriteLine(shader.Code);
            return 1;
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
        // The same LDG is eligible with a shared-memory sink, but a later
        // global store (even via a different descriptor) may alias it.
        job["shared"] = 16;
        Emit(0, 0xa02 | (2UL << 16) | (0x210UL << 38), control | 0xf00);
        Emit(1, 0xa02 | (3UL << 16) | (0x214UL << 38), control | 0xf00);
        Emit(2, 0x381 | (2UL << 24) | (4UL << 16), control | 0x900);
        Emit(3, 0x388 | (255UL << 24) | (4UL << 32), control | 0x800);
        foreach (string sink in new[] { "shared", "store", "atomic", "alias" })
        {
            bool mutable = sink != "shared";
            if (sink == "store") Emit(3, 0x386 | (2UL << 24) | (4UL << 32), control | 0x900 | (1UL << 52));
            if (sink == "atomic") Emit(3, 0x3a8 | (2UL << 24) | (4UL << 32), control | 0x100 | (1UL << 52));
            if (sink == "alias")
            {
                Emit(3, 0xa02 | (2UL << 16) | (0x310UL << 38), control | 0xf00);
                Emit(4, 0x386 | (2UL << 24) | (4UL << 32), control | 0x900 | (1UL << 52));
            }
            foreach (bool enabled in new[] { false, true })
            {
                job["ubo_table_cbuf"] = enabled;
                var acc = new Accessor(code, Array.Empty<byte>(), job, null) { Glsl = true };
                shader = Translator.CreateContext(0, acc, options).Translate();
                bool promoted = enabled && !mutable;
                if (acc.UniformTableCandidate == mutable || shader.Info.SBuffers.Count != (promoted ? 0 : sink == "alias" ? 2 : 1) ||
                    shader.Code.Contains("c3.data[0].x") != promoted)
                {
                    Console.Error.WriteLine($"uniform table sink={sink} enabled={enabled} candidate={acc.UniformTableCandidate} sb={shader.Info.SBuffers.Count}\n{shader.Code}");
                    return 1;
                }
            }
        }
        Console.WriteLine("compute uniform table: read-only and mutable bindings passed");
        Console.WriteLine("global-memory: native compute load, atomic, store and embedded pointer passed");
        return 0;

        void Emit(int i, ulong low, ulong high)
        {
            BinaryPrimitives.WriteUInt64LittleEndian(code.AsSpan(i * 16), low | always);
            BinaryPrimitives.WriteUInt64LittleEndian(code.AsSpan(i * 16 + 8), high);
        }
    }
}
