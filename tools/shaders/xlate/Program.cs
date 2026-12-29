// Ounce2NX shader translator: Ampere (NVN2) machine code -> GLSL for OpenGL (or SPIR-V),
// through the Ryujinx shader translation library (third_party/ryujinx-shader), so that uam
// can compile it for Maxwell. tools/shaders/o2n_shbuild.py writes the jobs and runs it.
// Usage: o2n_xlate <glsl|spirv> <jobs.json> <out dir> [host.json]
//   jobs: [{ "key", "stage": "vs|ps|cs|gs|hs|ds", "code": file (0x80-byte SPH + 128-bit
//            instructions for graphics; instructions for compute), "c1": file (the c1
//            constant segment), "stage_bank": n, "nvn2_cs": [..], "local": [x, y, z], "lmem": n,
//            "shared": bytes, "tess": {"domain", "spacing", "order", "points"} (domain shaders) }]
//   host:  optional 4th argument, a JSON object {"QueryHostSupportsX": bool, ...} that
//          overrides the library's default host answers.
//   out:  <key>.glsl or <key>.spv, and <key>.json (bindings and the translator's notes).
using Ryujinx.Graphics.Shader;
using Ryujinx.Graphics.Shader.Instructions;
using Ryujinx.Graphics.Shader.Translation;
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

sealed class Accessor : IGpuAccessor
{
    readonly byte[] _code;
    readonly JsonObject _job;
    public readonly List<string> Notes = new();
    // OpenGL style: one binding range per resource kind. Uniform buffers start
    // at 1: the library keeps binding 0 for its own support buffer
    // (ResourceManager adds it at SupportBuffer.Binding), and a game buffer
    // given 0 replaces it, so later support buffer loads index the wrong type.
    int _ubo = 1, _ssbo, _tex, _img;

    readonly byte[] _c1;
    readonly JsonObject _host;
    public int TexturePoolLength { get; init; } = 1 << 20;
    public int SamplerPoolLength { get; init; } = 1 << 12;
    public Accessor(byte[] code, JsonObject job, JsonObject host)
    {
        _code = code; _job = job; _host = host;
        _c1 = job["c1"] is JsonNode c ? File.ReadAllBytes((string)c) : Array.Empty<byte>();
    }
    bool H(string name, bool dflt) => _host != null && _host[name] is JsonNode n ? (bool)n : dflt;
    // The GLSL goes to uam, whose nvc0 backend flushes denormal inputs of graphics-stage float comparisons.
    public bool Glsl;
    public bool QueryHostFlushesGraphicsCompareDenormals() => H("QueryHostFlushesGraphicsCompareDenormals", Glsl);
    // uam's patched GLSL front end keeps !(a < b) unordered, and its != is unordered (TGSI FSNE).
    public bool QueryHostNegatedFloatCompareIsUnordered() => H("QueryHostNegatedFloatCompareIsUnordered", Glsl);
    // uam's GLSL has no separate textures and samplers; it has GL_ARB_bindless_texture, and the runtime binds the game's pools as deko3d's descriptor sets.
    public bool QueryHostBindlessPoolHandles() => H("QueryHostBindlessPoolHandles", Glsl);
    // The runtime's support buffer has render scale 1 everywhere, always (nvn_dk.c).
    public bool QueryHostNeverScalesRenderTargets() => H("QueryHostNeverScalesRenderTargets", Glsl);
    // Float temporaries without "precise" (uam may fuse a multiply and an add, and reassociate). Off by default; the host
    // file's QueryHostReducedPrecisionFragment asks for it in pixel shaders only, for an A/B pack (vertex positions stay
    // exact, so depth passes still match).
    // Short predicated blocks before their branch (ConditionalHoist); the host file's false builds without them.
    public bool QueryHostConditionalHoist() => H("QueryHostConditionalHoist", true);
    // Compute loops end after 2^20 rounds (GlslGenerator LoopGuardRounds): their bounds often come from storage buffer
    // data, and one that reads differently here than on the console must not keep the GPU busy. The host file sets it for
    // every stage.
    public bool QueryHostLoopGuard() => H("QueryHostLoopGuard", (string)_job["stage"] == "cs");
    public bool QueryHostReducedPrecision() =>
        H("QueryHostReducedPrecision", false) ||
        (H("QueryHostReducedPrecisionFragment", false) && (string)_job["stage"] == "ps");

    public int QueryConstantBuffer1Size() => _c1.Length;
    public uint ConstantBuffer1Read(int offset)
    {
        if (offset >= 0 && offset + 4 <= _c1.Length) return BitConverter.ToUInt32(_c1, offset);
        Notes.Add($"c1 read out of bounds +{offset:X} (length {_c1.Length})");
        return 0;
    }
    public int[] QueryAmpereComputeC0Layout() => _job["nvn2_cs"] is JsonArray l ? l.Select(v => (int)v).ToArray() : null;
    public int QueryAmpereStageBank() => _job["stage_bank"] is JsonNode b ? (int)b : -1;
    // Job "ubo_table_cbuf" (o2n_shbuild.py sbuf_retry): uniform-table loads read constant buffers, not storage bindings.
    public bool QueryComputeUniformTableAsConstant() => _job["ubo_table_cbuf"] is JsonNode n && (bool)n;
    // Patched uam uses native GPU addresses. Hosts with relocated pools can use the mapping-table window.
    public bool QueryHostRawWindow() => H("QueryHostRawWindow", !Glsl);
    // Texture handles whose array samples clamp the layer to the bound texture's last layer (pitch-linear textures
    // bound there): "layer_clamp": [8, ...].
    public bool QueryTextureClampLayer(int handle) => _job["layer_clamp"] is JsonArray a && a.Any(v => (int)v == handle);

    public bool QueryHostSupportsBgraFormat() => H("QueryHostSupportsBgraFormat", true);
    public bool QueryHostSupportsFragmentShaderInterlock() => H("QueryHostSupportsFragmentShaderInterlock", true);
    public bool QueryHostSupportsGeometryShader() => H("QueryHostSupportsGeometryShader", true);
    // False: uam's GLSL front end has no NV_geometry_shader_passthrough ("unrecognized layout identifier
    // `passthrough'"); the library then writes a plain geometry shader that copies every attribute of each
    // vertex of the input primitive, the same result when that primitive is the one the draw sends.
    public bool QueryHostSupportsGeometryShaderPassthrough() => H("QueryHostSupportsGeometryShaderPassthrough", false);
    // True: a pass-through geometry shader is written for uam's own pass-through mode instead ("#pragma
    // o2n_gs_passthrough": the hardware forwards each primitive, the shader writes only its viewport mask
    // and layer). Off until a console run shows the Switch 1 GPU draws such a module right; an A/B pack
    // turns it on with --host.
    public bool QueryHostGeometryShaderPassthroughPragma() => H("QueryHostGeometryShaderPassthroughPragma", false);
    // True: three 16-bit stores at c, c + 2 and c + 4 from one offset become one plain store and one
    // atomic and/or pair (GlobalToStorage), not three pairs. Off until a console run shows a merged
    // culling shader draws the same; an A/B pack turns it on with --host.
    public bool QueryHostMergeU16Triples() => H("QueryHostMergeU16Triples", false);

    // A geometry shader's input primitive. The header does not name it (the draw's primitive decides it),
    // and the library takes points without one: a geometry shader that reads triangles then reads one
    // vertex of each, and a pass-through one (header bit 24: each primitive goes on unchanged, to the
    // viewports or layer it picks) draws a point at each triangle's first vertex. Job "gs_input" names it;
    // without it a pass-through geometry shader takes triangles and any other the primitive with enough
    // vertices for its reads (InputVertices). Other stages keep points, the library's default.

    // How many vertices a geometry shader's input has, from its code. Before it reads vertex i the compiler
    // tests the primitive's vertex count (S2R SR_INVOCATION_INFO, byte 2 of it by PRMT) against i: count <= i
    // is out of range. The highest i tested is the last vertex. Vertex 0 is tested against RZ, another form
    // of ISETP, so a shader with that test alone, or with none, has 1. The output primitive says nothing
    // here: a point sprite also emits a strip of triangles.
    static int InputVertices(byte[] code)
    {
        const int S2r = 0x919, Prmt = 0x816, IsetpImm = 0x80c, InvocationInfo = 0x1d, Byte2 = 0x7772, Rz = 0xff;
        const int LessEqual = 3, Greater = 4, MaxVertices = 6;
        int info = Rz, count = Rz, last = 0;
        for (int i = 0x80; i + 16 <= code.Length; i += 16)
        {
            int op = BitConverter.ToUInt16(code, i) & 0xfff;
            int dst = code[i + 2], src = code[i + 3];
            uint imm = BitConverter.ToUInt32(code, i + 4);
            if (op == IsetpImm)
            {
                int control = BitConverter.ToUInt16(code, i + 8);
                bool unsigned = (control >> 9 & 1) == 0;
                int compare = control >> 12 & 7;
                if (src == count && count != Rz && unsigned && compare is LessEqual or Greater && imm < MaxVertices)
                    last = Math.Max(last, (int)imm);
                continue; // its result is a predicate
            }
            bool isInfo = op == S2r && code[i + 9] == InvocationInfo;
            bool isCount = op == Prmt && src == info && info != Rz && imm == Byte2;
            // Any other write of the two registers ends what they held. Most instructions have the field of the
            // result: one without a result has 0 there, a uniform one the number of a uniform register.
            if (!AmpereTable.WritesRd(op) || AmpereTable.HasUniformGuard(op)) continue;
            if (dst == info) info = Rz;
            if (dst == count) count = Rz;
            if (isInfo) info = dst;
            if (isCount) count = dst;
        }
        return last + 1;
    }

    public static readonly string[] GsInputNames = { "points", "lines", "lines_adjacency", "triangles", "triangles_adjacency" };
    public InputTopology GsInput()
    {
        if ((string)_job["stage"] != "gs") return InputTopology.Points;
        if (_job["gs_input"] is JsonNode n)
        {
            int i = Array.IndexOf(GsInputNames, (string)n);
            if (i < 0) throw new ArgumentException($"gs_input {(string)n}");
            return (InputTopology)i;
        }
        if (GsPassthrough) return InputTopology.Triangles;
        return InputVertices(_code) switch
        {
            1 => InputTopology.Points,
            2 => InputTopology.Lines,
            3 => InputTopology.Triangles,
            4 => InputTopology.LinesAdjacency,
            _ => InputTopology.TrianglesAdjacency,
        };
    }
    public bool GsPassthrough => (string)_job["stage"] == "gs" && _code.Length >= 4 && (BitConverter.ToUInt32(_code, 0) & (1u << 24)) != 0;
    // Job "gs_viewport_relative" (o2n_shbuild.py: NVN2 control section byte 0x5a): each viewport's copy of a
    // primitive goes to the layer of the viewport's index (NV_viewport_array2 viewport_relative; uam sets the
    // DKSH flag and deko3d the 3D engine's method 0x47c). Inferred from the shaders that set the byte; confirmed on
    // the console with one title's shadow cascades (4 viewports, one array layer each).
    // Job "gs_attributes" (o2n_shbuild.py, from programs.tsv): the locations a pass-through geometry shader forwards.
    public int QueryGeometryPassthroughMask() =>
        _job["gs_attributes"] is JsonArray a ? a.Aggregate(0, (m, v) => m | (1 << (int)v)) : -1;
    public bool QueryGeometryLayerViewportRelative() => _job["gs_viewport_relative"] is JsonNode n && (bool)n;
    // Job "tess" (o2n_shbuild.py tess_mode, from the NVN2 control sections): what a domain shader's patches are
    // cut into. The code does not say it.
    string Tess(string field) => _job["tess"] is JsonObject o && o[field] is JsonNode n ? (string)n : null;
    TessPatchType TessPatch() => Tess("domain") switch
    {
        "isolines" => TessPatchType.Isolines,
        "quads" => TessPatchType.Quads,
        null or "triangles" => TessPatchType.Triangles,
        string s => throw new ArgumentException("tess domain " + s),
    };
    TessSpacing TessSteps() => Tess("spacing") switch
    {
        "odd" => TessSpacing.FractionalOddSpacing,
        "even" => TessSpacing.FractionalEventSpacing,
        null or "equal" => TessSpacing.EqualSpacing,
        string s => throw new ArgumentException("tess spacing " + s),
    };
    // The library has no point mode; its layout line gets the word (GLSL only).
    static readonly Regex TessLayout = new(@"^layout \((?:isolines|triangles|quads), \w+, c?cw\b", RegexOptions.Multiline);
    public string TessPoints(string glsl)
    {
        if (_job["tess"] is not JsonObject o || o["points"] is not JsonNode n || !(bool)n) return glsl;
        if (!TessLayout.IsMatch(glsl)) throw new InvalidOperationException("no tessellation layout for the point mode");
        return TessLayout.Replace(glsl, "$0, point_mode", 1);
    }
    public GpuGraphicsState QueryGraphicsState() => new(
        false, GsInput(), Tess("order") == "cw", TessPatch(), TessSteps(), false, false, false, false,
        false, 1f, AlphaTestOp.Always, 0f, default, true, default, false, false, false, false);
    // Per-job override of the texture type for a handle (TXQ has no type): "sampler_types":
    // {"<handle>": "Texture3D", ...}. Default as the library: Texture2D.
    public SamplerType QuerySamplerType(int handle, int cbufSlot = -1) =>
        _job["sampler_types"] is JsonObject o && o[handle.ToString()] is JsonNode n
            ? Enum.Parse<SamplerType>((string)n) : SamplerType.Texture2D;
    // Per-job image formats by handle (from the runtime's logs/shader-images.txt): "image_formats":
    // {"<handle>": "R32Float", ...}; image slot r is handle 72 + 2r. The declared type only: uam keeps an
    // image load formatted (SULD.P), which the hardware converts by the format of the image bound.
    public TextureFormat QueryTextureFormat(int handle, int cbufSlot = -1) =>
        cbufSlot < 0 && _job["image_formats"] is JsonObject o && o[handle.ToString()] is JsonNode n
            ? Enum.Parse<TextureFormat>((string)n) : TextureFormat.R8G8B8A8Unorm;
    // False: every image gets a format qualifier, which uam's GLSL front end needs to compile an
    // image load (the shipped packs were all translated with this answer).
    public bool QueryHostSupportsImageLoadFormatted() => H("QueryHostSupportsImageLoadFormatted", false);
    public bool QueryHostSupportsLayerVertexTessellation() => H("QueryHostSupportsLayerVertexTessellation", true);
    public bool QueryHostSupportsNonConstantTextureOffset() => H("QueryHostSupportsNonConstantTextureOffset", true);
    // GLSL (and so uam) takes textureGatherOffsets' four offsets as constants only; one offset may be a register
    public bool QueryHostSupportsNonConstantTextureGatherOffsets() => H("QueryHostSupportsNonConstantTextureGatherOffsets", false);
    // GLSL takes one register offset on textureGatherOffset only: a texelFetchOffset, textureOffset and the like with
    // one gets it added to the coordinates instead (exact for texelFetch; for the others offset / textureSize at the
    // level the lookup names, the one textureQueryLod gives in pixel shaders, or the base level).
    public bool QueryHostSupportsNonConstantSampleOffset() => H("QueryHostSupportsNonConstantSampleOffset", !Glsl);
    public bool QueryHostSupportsScaledVertexFormats() => H("QueryHostSupportsScaledVertexFormats", true);
    public bool QueryHostSupportsSeparateSampler() => H("QueryHostSupportsSeparateSampler", true);
    public bool QueryHostSupportsShaderBallot() => H("QueryHostSupportsShaderBallot", true);
    public bool QueryHostSupportsShaderBarrierDivergence() => H("QueryHostSupportsShaderBarrierDivergence", true);
    public bool QueryHostSupportsShaderFloat64() => H("QueryHostSupportsShaderFloat64", true);
    public bool QueryHostSupportsShaderNonUniformIndexing() => H("QueryHostSupportsShaderNonUniformIndexing", false);
    public bool QueryHostSupportsSnormBufferTextureFormat() => H("QueryHostSupportsSnormBufferTextureFormat", true);
    public bool QueryHostSupportsTextureGatherOffsets() => H("QueryHostSupportsTextureGatherOffsets", true);
    // False: uam's GLSL front end has no EXT_texture_shadow_lod (no texture(sampler2DArrayShadow, vec4, float)).
    // The library then drops the LOD or bias of a 2D array or cube shadow lookup: exact for an explicit LOD 0 and in
    // shaders other than pixel shaders (their implicit LOD is the base level), and for any shadow texture with one level.
    public bool QueryHostSupportsTextureShadowLod() => H("QueryHostSupportsTextureShadowLod", false);
    public bool QueryHostSupportsTransformFeedback() => H("QueryHostSupportsTransformFeedback", true);
    public bool QueryHostSupportsViewportIndexVertexTessellation() => H("QueryHostSupportsViewportIndexVertexTessellation", true);
    public bool QueryHostSupportsViewportMask() => H("QueryHostSupportsViewportMask", true);
    public bool QueryHostSupportsDepthClipControl() => H("QueryHostSupportsDepthClipControl", true);

    public void Log(string message) => Notes.Add(message);
    public ReadOnlySpan<ulong> GetCode(ulong address, int minimumSize) =>
        address >= (ulong)_code.Length ? default
            : MemoryMarshal.Cast<byte, ulong>(new ReadOnlySpan<byte>(_code)[(int)address..]);
    public SetBindingPair CreateConstantBufferBinding(int index) => new(0, _ubo++);
    public SetBindingPair CreateStorageBufferBinding(int index) => new(0, _ssbo++);
    // Bindless pool arrays have no GLSL declarations. Use a separate binding range
    // so they leave uam's static texture and image slots available.
    int _pool = 1 << 24;
    public SetBindingPair CreateTextureBinding(int count, bool isBuffer)
    {
        if (count >= QuerySamplerArrayLengthFromPool() && QueryHostBindlessPoolHandles()) { int p = _pool; _pool += count; return new(0, p); }
        int b = _tex; _tex += count; return new(0, b);
    }
    public SetBindingPair CreateImageBinding(int count, bool isBuffer)
    {
        if (count == QueryTextureArrayLengthFromPool() && QueryHostBindlessPoolHandles())
        {
            int binding = _pool;
            _pool += count;
            return new(0, binding);
        }
        int imageBinding = _img;
        _img += count;
        return new(0, imageBinding);
    }
    public int QuerySamplerArrayLengthFromPool() => SamplerPoolLength;
    public int QueryTextureArrayLengthFromBuffer(int slot) => 32;
    public int QueryTextureArrayLengthFromPool() => TexturePoolLength;
    int Local(int i) => _job["local"] is JsonArray a && a.Count > i ? (int)a[i] : 1;
    public int QueryComputeLocalSizeX() => Local(0);
    public int QueryComputeLocalSizeY() => Local(1);
    public int QueryComputeLocalSizeZ() => Local(2);
    public int QueryComputeSharedMemorySize() => _job["shared"] is JsonNode n ? (int)n : 0;
    // Local memory per thread in bytes: NVN2 compute control +0x68 (job "lmem"). Without it Ryujinx
    // assumes 4 KiB, which uam lays out as 16 KiB per thread (one vec4 slot per word).
    public int QueryComputeLocalMemorySize() => _job["lmem"] is JsonNode n ? Math.Max(16, ((int)n + 15) & ~15) : 0x1000;
}

static class Program
{
    static ShaderStage StageOf(string s) => s switch
    {
        "vs" => ShaderStage.Vertex, "ps" => ShaderStage.Fragment, "cs" => ShaderStage.Compute,
        "gs" => ShaderStage.Geometry, "hs" => ShaderStage.TessellationControl,
        "ds" => ShaderStage.TessellationEvaluation, _ => throw new ArgumentException(s),
    };

    static int Main(string[] args)
    {
        if (args.Length == 1 && args[0] == "selftest")
        {
            return GeometryInputTest.Run() | HalfLaneTest.Run() | PredLutTest.Run() | TextureQuerySizeTest.Run() | UboBindlessTest.Run() | GlobalMemoryTest.Run();
        }

        bool glsl = args[0] == "glsl";
        var jobs = JsonNode.Parse(File.ReadAllText(args[1])).AsArray();
        JsonObject host = args.Length > 3 ? JsonNode.Parse(File.ReadAllText(args[3])).AsObject() : null;
        string outDir = args[2];
        Directory.CreateDirectory(outDir);
        int ok = 0, bad = 0;
        foreach (JsonObject job in jobs)
        {
            string key = (string)job["key"], stage = (string)job["stage"];
            try
            {
                byte[] code = File.ReadAllBytes((string)job["code"]);
                var acc = new Accessor(code, job, host) { Glsl = glsl };
                var flags = TranslationFlags.Ampere | (stage == "cs" ? TranslationFlags.Compute : 0) |
                            (Environment.GetEnvironmentVariable("O2N_DEBUGMODE") == "1" ? TranslationFlags.DebugMode : 0);
                var opts = new TranslationOptions(glsl ? TargetLanguage.Glsl : TargetLanguage.Spirv,
                                                  glsl ? TargetApi.OpenGL : TargetApi.Vulkan, flags);
                ShaderProgram p = Translator.CreateContext(0, acc, opts).Translate();
                if (glsl) File.WriteAllText(Path.Combine(outDir, key + ".glsl"), acc.TessPoints(p.Code));
                else File.WriteAllBytes(Path.Combine(outDir, key + ".spv"), p.BinaryCode);
                var res = new JsonObject
                {
                    ["key"] = key, ["stage"] = stage, ["program_stage"] = p.Info.Stage.ToString(),
                    ["notes"] = new JsonArray(acc.Notes.ConvertAll(n => (JsonNode)n).ToArray()),
                };
                var cb = new JsonArray(); foreach (var b in p.Info.CBuffers) cb.Add((JsonNode)new JsonObject { ["binding"] = b.Binding, ["slot"] = b.Slot });
                var sb = new JsonArray(); foreach (var b in p.Info.SBuffers) sb.Add((JsonNode)new JsonObject { ["binding"] = b.Binding, ["slot"] = b.Slot, ["cb_slot"] = b.SbCbSlot, ["cb_offset"] = b.SbCbOffset });
                var tx = new JsonArray(); foreach (var t in p.Info.Textures) tx.Add((JsonNode)new JsonObject { ["binding"] = t.Binding, ["type"] = t.Type.ToString(), ["cbuf_slot"] = t.CbufSlot, ["handle"] = t.HandleIndex, ["array"] = t.ArrayLength });
                var im = new JsonArray(); foreach (var t in p.Info.Images) im.Add((JsonNode)new JsonObject { ["binding"] = t.Binding, ["type"] = t.Type.ToString(), ["format"] = t.Format.ToString(), ["array"] = t.ArrayLength, ["cbuf_slot"] = t.CbufSlot, ["handle"] = t.HandleIndex });
                res["cbufs"] = cb; res["sbufs"] = sb; res["textures"] = tx; res["images"] = im;
                if (stage == "gs")
                {
                    res["gs_input"] = Accessor.GsInputNames[(int)acc.GsInput()];
                    res["gs_passthrough"] = acc.GsPassthrough;
                    res["gs_viewport_relative"] = acc.QueryGeometryLayerViewportRelative();
                    int gm = acc.QueryGeometryPassthroughMask();
                    res["gs_attributes"] = gm == -1 ? null : new JsonArray(Enumerable.Range(0, 32).Where(i => (gm >> i & 1) != 0).Select(i => (JsonNode)i).ToArray());
                }
                if (stage == "ds") res["tess"] = job["tess"]?.DeepClone();
                File.WriteAllText(Path.Combine(outDir, key + ".json"), res.ToJsonString(new System.Text.Json.JsonSerializerOptions { WriteIndented = true }));
                ok++;
            }
            catch (Exception e)
            {
                bad++;
                if (Environment.GetEnvironmentVariable("O2N_STACK") == "1") Console.Error.WriteLine(e.ToString());
                string where = (e.StackTrace ?? "").Split('\n').FirstOrDefault(l => l.Contains("Ryujinx"))?.Trim() ?? "";
                Console.Error.WriteLine($"FAIL\t{key}\t{stage}\t{e.GetType().Name}: {e.Message.Split('\n')[0]}\t{where}");
            }
        }
        Console.WriteLine($"translated: {ok} ok, {bad} failed");
        return bad == 0 ? 0 : 1;
    }
}
