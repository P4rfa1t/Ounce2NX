using Ryujinx.Graphics.Shader;
using Ryujinx.Graphics.Shader.Translation;
using System;
using System.Buffers.Binary;
using System.Linq;
using System.Text.Json.Nodes;

static class UboBindlessTest
{
    private enum Read { Sample, Size, Depth, Samples, Image, ImageStore, UniformStore, Buffer, BufferSize }
    private enum Handle { Direct, Register, Indexed, Computed }

    public static int Run()
    {
        var bindings = new Accessor(Array.Empty<byte>(), Array.Empty<byte>(), new JsonObject(), null) { Glsl = true };
        bindings.CreateTextureBinding(1 << 20, false);
        bindings.CreateTextureBinding(1 << 12, false);
        bindings.CreateImageBinding(1 << 20, false);
        if (bindings.CreateTextureBinding(1, false).Binding != 0 ||
            bindings.CreateImageBinding(1, false).Binding != 0)
        {
            Console.Error.WriteLine("ubo-bindless: pool arrays consumed static bindings");
            return 1;
        }

        bool ok = true;
        foreach (Handle handle in Enum.GetValues<Handle>())
        {
            ok &= CheckPool(Translate(14, 0x118, Read.Sample, handle), handle, "texture(sampler2D(uvec2(", ", 0u)), vec2(1.0, 2.0))");
            ok &= CheckPool(Translate(14, 0x118, Read.Size, handle), handle, "textureSize(sampler2D(uvec2(", ", 0u)), 3).r");
            ok &= CheckPool(Translate(14, 0x118, Read.Depth, handle), handle, "textureSize(sampler3D(uvec2(", ", 0u)), 3).b");
            ok &= CheckPool(Translate(14, 0x118, Read.Samples, handle), handle, "textureSamples(sampler2DMS(uvec2(", ", 0u)))");
        }

        foreach (Handle handle in new[] { Handle.Direct, Handle.Register })
        {
            ShaderProgram table = Translate(2, 0x20, Read.Sample, handle);
            ok &= Check(table, "static bank-2 sampler",
                table.Info.Textures is [{ Binding: 0, CbufSlot: -1, HandleIndex: 8, ArrayLength: 1 }] &&
                !table.Code.Contains("uvec2(", StringComparison.Ordinal));
        }

        ShaderProgram image = Translate(2, 0x120, Read.Image, Handle.Register);
        ok &= Check(image, "bound bank-2 image",
            image.Info.Images is [{ Binding: 0, CbufSlot: 2, HandleIndex: 72, ArrayLength: 1 }] &&
            image.Code.Contains("imageLoad(", StringComparison.Ordinal) &&
            !image.Code.Contains("uvec2(", StringComparison.Ordinal));

        ShaderProgram buffer = Translate(2, 0x20, Read.Buffer, Handle.Register);
        ok &= Check(buffer, "bound buffer texture",
            buffer.Info.Textures is [{ ArrayLength: 1, Type: SamplerType.TextureBuffer }] &&
            buffer.Code.Contains("texelFetch(", StringComparison.Ordinal) &&
            !buffer.Code.Contains("uvec2(", StringComparison.Ordinal));

        ShaderProgram bufferSize = Translate(2, 0x20, Read.BufferSize, Handle.Register);
        ok &= Check(bufferSize, "scalar buffer width without LOD or swizzle",
            bufferSize.Code.Contains("intBitsToFloat(textureSize(fp_t_tcb_8))", StringComparison.Ordinal));

        ok &= CheckPool(Translate(14, 0x118, Read.Buffer, Handle.Computed), Handle.Computed,
            "texelFetch(samplerBuffer(uvec2(", ", 0u)), 0).x");

        ok &= CheckPool(Translate(14, 0x118, Read.Buffer, Handle.Register), Handle.Register,
            "texelFetch(samplerBuffer(uvec2(", ", 0u)), 0).x");
        ShaderProgram directImage = Translate(14, 0x118, Read.Image, Handle.Register);
        ok &= Check(directImage, "UBO image uses a native handle",
            directImage.Code.Contains("imageLoad(image2D(uvec2(", StringComparison.Ordinal));

        foreach (Read op in new[] { Read.Image, Read.ImageStore })
        {
            ShaderProgram pushed = Translate(24, 0x110, op, Handle.Direct);
            ok &= Check(pushed, "push block surface uses bank 24 and the image pool",
                pushed.Info.CBuffers.Any(b => b.Slot == 24) &&
                pushed.Info.Images is [{ ArrayLength: 1 << 20 }] &&
                pushed.Code.Contains("fp_c24.data[17].x") && !pushed.Code.Contains("uniform image"));

            ShaderProgram immediate = Translate(16, 0x20, op, Handle.Direct);
            ok &= Check(immediate, "immediate surface uses a game UBO handle",
                immediate.Code.Contains(op == Read.Image ? "imageLoad(image2D(uvec2(" : "imageStore(image2D(uvec2(", StringComparison.Ordinal) &&
                immediate.Code.Contains("fp_c16.data[2].x", StringComparison.Ordinal) &&
                !immediate.Code.Contains("uniform image", StringComparison.Ordinal));
        }

        ShaderProgram poolImage = Translate(14, 0x118, Read.Image, Handle.Computed);
        ok &= Check(poolImage, "computed image handle uses the descriptor pool",
            poolImage.Info.Images is [{ ArrayLength: 1 << 20 }] &&
            poolImage.Code.Contains("#extension GL_ARB_bindless_texture : require", StringComparison.Ordinal) &&
            poolImage.Code.Contains("imageLoad(image2D(uvec2(", StringComparison.Ordinal) &&
            !poolImage.Code.Contains("uniform image", StringComparison.Ordinal) &&
            !poolImage.Code.Contains("min(", StringComparison.Ordinal));

        ShaderProgram uniformStore = Translate(14, 0x118, Read.UniformStore, Handle.Register);
        ok &= Check(uniformStore, "SUST.P buffer store via R2UR with independent coordinates and RGBA",
            uniformStore.Code.Contains("imageStore(imageBuffer(uvec2(", StringComparison.Ordinal) &&
            uniformStore.Code.Contains("fp_c14.data[17].z", StringComparison.Ordinal) &&
            uniformStore.Code.Contains(", 3, vec4(1.0, 2.0, 3.0, 4.0))", StringComparison.Ordinal));

        ShaderProgram poolStore = Translate(14, 0x118, Read.ImageStore, Handle.Computed);
        ok &= Check(poolStore, "computed image store uses the descriptor pool",
            poolStore.Code.Contains("imageStore(image2D(uvec2(", StringComparison.Ordinal) &&
            !poolStore.Code.Contains("uniform image", StringComparison.Ordinal));

        foreach ((int textures, int samplers) in new[] { (1 << 19, 1 << 12), (1 << 20, 1 << 11) })
        {
            ShaderProgram smaller = Translate(14, 0x118, Read.Sample, Handle.Direct, textures, samplers);
            ok &= Check(smaller, "smaller pool split, clamp and combine",
                smaller.Info.Textures.Any(texture => texture.ArrayLength == textures) &&
                smaller.Info.Textures.Any(texture => texture.ArrayLength == samplers) &&
                smaller.Code.Contains("0xFFFFF", StringComparison.OrdinalIgnoreCase) &&
                smaller.Code.Contains(">> 20", StringComparison.Ordinal) &&
                smaller.Code.Contains("min(", StringComparison.Ordinal) &&
                smaller.Code.Contains("<< 20", StringComparison.Ordinal));
        }

        ShaderProgram indexed = Translate(14, 0x118, Read.Sample, Handle.Computed, poolHandles: false);
        ok &= Check(indexed, "separately indexed texture and sampler arrays",
            indexed.Code.Contains("uniform texture2D ", StringComparison.Ordinal) &&
            indexed.Code.Contains("uniform sampler ", StringComparison.Ordinal) &&
            !indexed.Code.Contains("uvec2(", StringComparison.Ordinal));

        if (ok)
        {
            Console.WriteLine("ubo-bindless: packed UBO and computed handles, sampling and TXQ, bank-2, image, buffer and indexed fallbacks passed");
        }

        return ok ? 0 : 1;
    }

    private static bool CheckPool(ShaderProgram program, Handle handle, string prefix, string suffix)
    {
        string glsl = program.Code;
        string uboRead = handle == Handle.Indexed ? "fp_c14.data[" : "fp_c14.data[17].z";
        return Check(program, $"{handle} {prefix}",
            glsl.Contains(prefix, StringComparison.Ordinal) &&
            glsl.Contains(suffix, StringComparison.Ordinal) &&
            glsl.Contains(uboRead, StringComparison.Ordinal) &&
            (handle != Handle.Computed || glsl.Contains(" + 7", StringComparison.Ordinal)) &&
            program.Info.CBuffers.Any(buffer => buffer.Slot == 14) &&
            program.Info.Textures.Count == 2 &&
            program.Info.Textures.Any(texture => texture.ArrayLength == 1 << 20) &&
            program.Info.Textures.Any(texture => texture.ArrayLength == 1 << 12) &&
            !glsl.Contains("0xFFFFFu", StringComparison.OrdinalIgnoreCase) &&
            !glsl.Contains(">> 20", StringComparison.Ordinal) &&
            !glsl.Contains("<< 20", StringComparison.Ordinal) &&
            !glsl.Contains("min(", StringComparison.Ordinal));
    }

    private static bool Check(ShaderProgram program, string expected, bool ok)
    {
        if (!ok)
        {
            Console.Error.WriteLine($"ubo-bindless: expected {expected}\n{program.Code}");
        }

        return ok;
    }

    private static ShaderProgram Translate(int bank, int byteOffset, Read read, Handle handle,
        int textures = 1 << 20, int samplers = 1 << 12, bool poolHandles = true)
    {
        const int headerSize = 0x80;
        byte[] code = new byte[headerSize + 9 * 16];
        BinaryPrimitives.WriteInt32LittleEndian(code, (int)ShaderStage.Fragment << 10);
        BinaryPrimitives.WriteInt32LittleEndian(code.AsSpan(0x48), 1); // R0 to color 0.

        const ulong always = 7UL << 12;
        const ulong noWriteBarrier = 7UL << 46;
        const ulong movControl = noWriteBarrier | (0xfUL << 8);
        ulong cbufWord = ((ulong)byteOffset << 38) | ((ulong)bank << 54);
        Emit(0, always | 0xa02 | (2UL << 16) | cbufWord, movControl); // MOV R2, c[bank][byteOffset]
        Emit(1, always | 0x802 | (3UL << 16) | (3UL << 32), movControl); // MOV R3, 3 (TXQ mip level)
        Emit(2, always | 0x802 | (4UL << 16) | (0x3f800000UL << 32), movControl); // MOV R4, 1.0f
        Emit(3, always | 0x802 | (5UL << 16) | (0x40000000UL << 32), movControl); // MOV R5, 2.0f

        int inst = 4;
        if (handle == Handle.Indexed)
        {
            Emit(inst++, always | 0xb82 | (2UL << 16) | (2UL << 24) | cbufWord,
                noWriteBarrier | (4UL << 9)); // LDC R2, c[bank][R2 + byteOffset]
        }
        else if (handle == Handle.Computed)
        {
            Emit(inst++, always | 0x810 | (2UL << 16) | (2UL << 24) | (7UL << 32),
                noWriteBarrier | 0xff | (7UL << 17) | (7UL << 20)); // IADD3 R2, R2, 7, RZ
        }

        bool immediate = handle == Handle.Direct;
        if (read == Read.Sample)
        {
            ulong source = immediate ? 0xb60UL | cbufWord : 0x361UL | (2UL << 32) | (1UL << 59);
            Emit(inst++, always | source | (4UL << 24) | (1UL << 61),
                (7UL << 17) | (1UL << 8) | 0xff); // TEX R0, (R4, R5), c[bank][byteOffset] or R2, 2D
        }
        else if (read == Read.UniformStore)
        {
            Emit(inst++, always | 0x802 | (6UL << 16) | (0x40400000UL << 32), movControl); // MOV R6, 3.0f
            Emit(inst++, always | 0x802 | (7UL << 16) | (0x40800000UL << 32), movControl); // MOV R7, 4.0f
            Emit(inst++, 0x020673c2, noWriteBarrier | 0xe0000); // R2UR UR6, R2
            Emit(inst++, 0x2000060403007f9b, noWriteBarrier | 0x08100f00); // SUST.P [R3], R4..R7, UR6
        }
        else if (read is Read.Image or Read.ImageStore)
        {
            ulong surface = immediate ? (read == Read.Image ? 0xb97UL : 0xb9bUL) | cbufWord
                                      : (read == Read.Image ? 0x998UL : 0x99cUL);
            if (read == Read.ImageStore)
            {
                surface |= 4UL << 32;
            }
            Emit(inst++, always | surface | (0xffUL << 24) | (3UL << 61),
                (1UL << 8) | 2); // SULD R0 or SUST R4, [RZ], R2, formatted 2D
        }
        else if (read == Read.Buffer)
        {
            Emit(inst++, always | 0x367 | (0xffUL << 24) | (2UL << 32),
                (1UL << 23) | (7UL << 17) | (1UL << 8) | 0xff); // TLD R0, [RZ], R2, 1D, LZ
        }
        else
        {
            ulong source = immediate ? 0xb6fUL | (3UL << 24) | cbufWord : 0x370UL | (2UL << 24);
            bool samples = read == Read.Samples;
            ulong mask = read is Read.Depth or Read.Samples ? 4UL : 1UL;
            Emit(inst++, always | source | (samples ? 1UL << 62 : 0),
                (mask << 8) | 0xff); // TXQ width, depth or sample count
        }

        Emit(inst, always | 0x94d, noWriteBarrier | (7UL << 23) | (1UL << 52)); // EXIT, wait for barrier 0

        var job = new JsonObject { ["stage"] = "ps" };
        if (read is Read.Buffer or Read.BufferSize)
        {
            job["sampler_types"] = new JsonObject { [(byteOffset / 4).ToString()] = nameof(SamplerType.TextureBuffer) };
        }

        var host = new JsonObject { ["QueryHostBindlessPoolHandles"] = poolHandles };
        var accessor = new Accessor(code, Array.Empty<byte>(), job, host)
        {
            Glsl = true,
            TexturePoolLength = textures,
            SamplerPoolLength = samplers,
        };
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
