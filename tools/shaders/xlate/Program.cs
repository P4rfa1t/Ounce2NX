// Ounce2NX shader translator: Ampere (NVN2) machine code -> GLSL for OpenGL (or SPIR-V),
// through the Ryujinx shader translation library (third_party/ryujinx-shader), so that uam
// can compile it for Maxwell. tools/shaders/o2n_shbuild.py writes the jobs and runs it.
// Usage: o2n_xlate <glsl|spirv> <jobs.json> <out dir> [host.json]
//        o2n_xlate worker [host.json] (UTF-8 JSON lines, ready: 1 on startup)
//        o2n_xlate --o2n-output-version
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
using System.IO.Compression;
using System.Linq;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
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
    public Accessor(byte[] code, byte[] c1, JsonObject job, JsonObject host)
    {
        _code = code; _job = job; _host = host;
        _c1 = c1;
    }
    bool H(string name, bool dflt) => _host != null && _host[name] is JsonNode n ? (bool)n : dflt;
    // The GLSL goes to uam, whose nvc0 backend flushes denormal inputs of graphics-stage float comparisons.
    public bool Glsl;
    public bool QueryHostFlushesGraphicsCompareDenormals() => H("QueryHostFlushesGraphicsCompareDenormals", Glsl);
    // uam's patched GLSL front end keeps !(a < b) unordered, and its != is unordered (TGSI FSNE).
    public bool QueryHostNegatedFloatCompareIsUnordered() => H("QueryHostNegatedFloatCompareIsUnordered", Glsl);
    // uam's GLSL has no separate textures and samplers; it has GL_ARB_bindless_texture, and the runtime binds the game's pools as deko3d's descriptor sets.
    public bool PreferPoolSamplers { get; init; }
    public bool QueryPreferPoolSamplers() => PreferPoolSamplers;
    public bool QueryHostBindlessPoolHandles() => H("QueryHostBindlessPoolHandles", Glsl);
    // The runtime's support buffer has render scale 1 everywhere, always (nvn_dk.c).
    public bool QueryHostNeverScalesRenderTargets() => H("QueryHostNeverScalesRenderTargets", Glsl);
    // Short predicated blocks before their branch (ConditionalHoist); the host file's false builds without them.
    public bool QueryHostConditionalHoist() => (string)_job["tune_variant"] != "no-conditional-hoist" &&
        H("QueryHostConditionalHoist", true);
    // Compute loops end after 2^20 rounds (GlslGenerator LoopGuardRounds): their bounds often come from storage buffer
    // data, and one that reads differently here than on the console must not keep the GPU busy. The host file sets it for
    // every stage.
    public bool QueryHostLoopGuard() => H("QueryHostLoopGuard", (string)_job["stage"] == "cs");
    // Preserve the old broad host overrides for experiments without the selective CLI flag.
    public bool RelaxFragmentPrecise { get; init; }
    public bool QueryHostReducedPrecision() => !RelaxFragmentPrecise &&
        (H("QueryHostReducedPrecision", false) ||
         (H("QueryHostReducedPrecisionFragment", false) && (string)_job["stage"] == "ps"));

    public bool QueryHostFoldImmutableC1() => Glsl &&
        ((string)_job["tune_variant"] == "c1-fold" || H("QueryHostFoldImmutableC1", false));
    public bool QueryHostLoopInvariantMotion() => Glsl &&
        ((string)_job["tune_variant"] == "licm" || H("QueryHostLoopInvariantMotion", false));
    public uint QueryHostUsedOutputsMask() => Glsl && (string)_job["stage"] == "vs" &&
        !((bool?)_job["xfb"] ?? false) && !H("QueryTransformFeedbackEnabled", false)
        ? (uint?)_job["used_outputs_mask"] ?? (uint?)_host?["used_outputs_mask"] ?? uint.MaxValue
        : uint.MaxValue;

    public int QueryConstantBuffer1Size() => _c1.Length;
    public uint ConstantBuffer1Read(int offset)
    {
        if (offset >= 0 && offset + 4 <= _c1.Length) return BitConverter.ToUInt32(_c1, offset);
        Notes.Add($"c1 read out of bounds +{offset:X} (length {_c1.Length})");
        return 0;
    }
    public int[] QueryAmpereComputeC0Layout() => _job["nvn2_cs"] is JsonArray l ? l.Select(v => (int)v).ToArray() : null;
    public int QueryAmpereStageBank() => _job["stage_bank"] is JsonNode b ? (int)b : -1;
    public bool PackedFp16 { get; init; }
    public bool QueryHostPackedFp16() => Glsl && PackedFp16;
    public bool UniformTableCandidate { get; private set; }
    public void ReportComputeUniformTableCandidate() => UniformTableCandidate = true;
    public bool QueryComputeUniformTableAsConstant() => (_job["ubo_table_cbuf"] is JsonNode n && (bool)n) ||
        ((string)_job["stage"] == "cs" && H("QueryComputeUniformTableAsConstant", false));
    // Raw global memory through the runtime's window binding (nvn_dk.c raw_stage): GLSL has no pointers.
    public bool QueryHostRawWindow() => H("QueryHostRawWindow", false);
    public bool QueryHostThirdRawWindow() => H("QueryHostThirdRawWindow", false);
    // Texture handles whose array samples clamp to the last layer (pitch-linear textures bound there): "layer_clamp": [8, ...].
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
    // atomic and/or pair (GlobalToStorage), not three pairs. Opt in with
    // --merge-u16-triples or the host file.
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
    readonly HashSet<int> _depthQueries = new();
    public Dictionary<int, SamplerType> InferredTypes { get; init; }
    public void NoteDepthQuery(int handle) => _depthQueries.Add(handle);

    public Dictionary<int, SamplerType> InferDepthTypes(ShaderProgramInfo info)
    {
        if (_depthQueries.Count == 0) return null;
        var result = new Dictionary<int, SamplerType>();
        foreach (int handle in _depthQueries)
        {
            var shapes = info.Images.Concat(info.Textures)
                .Where(t => t.CbufSlot < 0 && t.HandleIndex == handle && t.Type != SamplerType.Texture2D)
                .Select(t => t.Type).Distinct().ToArray();
            // For a size-only query the descriptor supplies depth/layers.
            // Use the same third-component overload as native pool TXQ.
            if (shapes.Length == 0 && info.Textures.Any(t => t.CbufSlot < 0 && t.HandleIndex == handle))
                result.Add(handle, SamplerType.Texture3D);
            else if (shapes.Length == 1 && (shapes[0] == SamplerType.Texture3D ||
                shapes[0] == (SamplerType.Texture2D | SamplerType.Array)))
                result.Add(handle, shapes[0]);
        }
        return result.Count == 0 ? null : result;
    }

    public SamplerType QuerySamplerType(int handle, int cbufSlot = -1) =>
        _job["sampler_types"] is JsonObject o && o[handle.ToString()] is JsonNode n
            ? Enum.Parse<SamplerType>((string)n)
            : InferredTypes != null && InferredTypes.TryGetValue(handle, out var type) ? type : SamplerType.Texture2D;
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
    public bool QueryHostSupportsNonConstantTextureOffset() => H("QueryHostSupportsNonConstantTextureOffset", false);
    public bool QueryHostSupportsNonConstantGatherOffset() => H("QueryHostSupportsNonConstantGatherOffset", true);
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

    // Bump when the front end changes generated code or binding metadata.
    const int XLATE_FORMAT_VERSION = 12;

    static int Main(string[] args)
    {
        args ??= Array.Empty<string>();
        bool relaxFragmentPrecise = args.Contains("--relax-frag-precise");
        bool packedFp16 = args.Contains("--packed-fp16");
        var overrides = new JsonObject();
        foreach (var (flag, name, value) in new[]
        {
            ("--c1-fold", "QueryHostFoldImmutableC1", true),
            ("--licm", "QueryHostLoopInvariantMotion", true),
            ("--no-conditional-hoist", "QueryHostConditionalHoist", false),
            ("--compute-cbuf-opt", "QueryComputeUniformTableAsConstant", true),
            ("--merge-u16-triples", "QueryHostMergeU16Triples", true),
        })
        {
            if (args.Contains(flag))
            {
                overrides[name] = value;
                args = args.Where(a => a != flag).ToArray();
            }
        }
        int mask = Array.IndexOf(args, "--used-outputs-mask");
        if (mask >= 0)
        {
            string maskValue = mask + 1 < args.Length ? args[mask + 1] : null;
            if (maskValue?.StartsWith("0x", StringComparison.OrdinalIgnoreCase) == true)
                maskValue = maskValue[2..];
            if (!uint.TryParse(maskValue, System.Globalization.NumberStyles.HexNumber, null, out uint used))
            {
                Console.Error.WriteLine("--used-outputs-mask requires a 32-bit hex value");
                return 2;
            }
            overrides["used_outputs_mask"] = used;
            args = args.Where((_, i) => i != mask && i != mask + 1).ToArray();
        }
        if (relaxFragmentPrecise || packedFp16 || overrides.Count != 0)
        {
            args = args.Where(arg => arg != "--relax-frag-precise" && arg != "--packed-fp16").ToArray();
            if (args.Length == 0 || args[0] is not ("glsl" or "worker"))
            {
                Console.Error.WriteLine("Shader optimization flags are supported by glsl and worker.");
                return 2;
            }
        }

        if (args.Length == 1 && args[0] == "--o2n-output-version")
        {
            Console.WriteLine(XLATE_FORMAT_VERSION);
            return 0;
        }

        if (args.Length == 1 && args[0] == "selftest")
        {
            return GeometryInputTest.Run() | HalfLaneTest.Run() | PredLutTest.Run() | TextureQuerySizeTest.Run() | UboBindlessTest.Run() |
                   FragmentPrecisionTest.Run() | GlobalMemoryTest.Run() | PackedHalfTest.Run() | PipelineTest.Run() | ResourceLimitTest.Run();
        }

        bool worker = args.Length is 1 or 2 && args[0] == "worker";
        if (!worker && (args.Length is < 3 or > 4))
        {
            Console.Error.WriteLine("Usage: o2n_xlate glsl|spv <jobs.json> <output> [host.json] [--relax-frag-precise] [--packed-fp16] " +
                "[--merge-u16-triples] [--c1-fold] [--licm] [--no-conditional-hoist] [--compute-cbuf-opt] [--used-outputs-mask HEX]");
            return 2;
        }

        int hostIndex = worker ? 1 : 3;
        string hostPath = hostIndex < args.Length ? args[hostIndex] : null;
        JsonObject host;
        JsonArray jobs = null;
        string outDir = worker ? null : args[2];
        try
        {
            host = string.IsNullOrWhiteSpace(hostPath) ? new JsonObject() :
                JsonNode.Parse(File.ReadAllText(hostPath)) as JsonObject ?? throw new JsonException("Expected a JSON object.");
            foreach (var pair in overrides) host[pair.Key] = pair.Value?.DeepClone();
            if (!worker)
            {
                if (args[0] is not ("glsl" or "spv")) throw new ArgumentException("Expected glsl or spv.");
                jobs = JsonNode.Parse(File.ReadAllText(args[1])) as JsonArray ??
                    throw new JsonException("Expected a jobs array.");
                Directory.CreateDirectory(outDir);
            }
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or ArgumentException or JsonException or InvalidOperationException)
        {
            Console.Error.WriteLine($"Invalid translator input: {e.Message}");
            return 2;
        }
        if (worker) return Worker(host, relaxFragmentPrecise, packedFp16);

        bool glsl = args[0] == "glsl";
        int ok = 0, bad = 0;
        foreach (JsonNode item in jobs)
        {
            string key = "", stage = "";
            try
            {
                var job = item as JsonObject ?? throw new JsonException("Expected a job object.");
                key = RequiredString(job, "key");
                stage = RequiredString(job, "stage");
                if (Path.GetFileName(key) != key || key.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0)
                    throw new JsonException("Invalid job key.");
                byte[] code = File.ReadAllBytes(RequiredString(job, "code"));
                byte[] c1 = job["c1"] is JsonNode c ? File.ReadAllBytes((string)c) : Array.Empty<byte>();
                var (program, bindings) = Translate(code, c1, job, host, glsl, relaxFragmentPrecise, packedFp16);
                if (glsl) File.WriteAllText(Path.Combine(outDir, key + ".glsl"), program.Code);
                else File.WriteAllBytes(Path.Combine(outDir, key + ".spv"), program.BinaryCode);
                File.WriteAllText(Path.Combine(outDir, key + ".json"), bindings);
                ok++;
            }
            catch (Exception e)
            {
                bad++;
                var (message, where) = Failure(e);
                Console.Error.WriteLine($"FAIL\t{key}\t{stage}\t{message}\t{where}");
            }
        }
        Console.WriteLine($"translated: {ok} ok, {bad} failed");
        return bad == 0 ? 0 : 1;
    }

    static string RequiredString(JsonObject job, string name)
    {
        if (job?[name] is JsonValue value && value.TryGetValue<string>(out string text) &&
            !string.IsNullOrWhiteSpace(text)) return text;
        throw new JsonException($"Expected a non-empty string for {name}.");
    }

    internal static bool NeedsPoolSamplers(IEnumerable<TextureDescriptor> textures) =>
        textures.Any(t => t.Binding < (1 << 24) && t.Binding + t.ArrayLength > 32);

    internal static (ShaderProgram, string) Translate(byte[] code, byte[] c1, JsonObject job, JsonObject host, bool glsl,
                                                      bool relaxFragmentPrecise, bool packedFp16)
    {
        string key = (string)job["key"], stage = (string)job["stage"];
        Accessor MakeAccessor(bool preferPool, Dictionary<int, SamplerType> inferred = null) => new Accessor(code, c1, job, host)
        {
            PreferPoolSamplers = preferPool,
            InferredTypes = inferred,
            Glsl = glsl,
            PackedFp16 = packedFp16,
            RelaxFragmentPrecise = relaxFragmentPrecise,
        };
        var flags = TranslationFlags.Ampere | (stage == "cs" ? TranslationFlags.Compute : 0) |
                    (relaxFragmentPrecise ? TranslationFlags.RelaxFragmentPrecise : 0) |
                    (Environment.GetEnvironmentVariable("O2N_DEBUGMODE") == "1" ? TranslationFlags.DebugMode : 0);
        var opts = new TranslationOptions(glsl ? TargetLanguage.Glsl : TargetLanguage.Spirv,
                                          glsl ? TargetApi.OpenGL : TargetApi.Vulkan, flags);
        var acc = MakeAccessor(false);
        ShaderProgram p = Translator.CreateContext(0, acc, opts).Translate();
        // Resolve untyped TXQ and static sampler pressure once, after all
        // instructions (including later surface uses) have been decoded.
        var inferred = glsl ? acc.InferDepthTypes(p.Info) : null;
        bool preferPool = glsl && acc.QueryHostBindlessPoolHandles() && NeedsPoolSamplers(p.Info.Textures);
        if (preferPool || inferred != null)
        {
            acc = MakeAccessor(preferPool, inferred);
            p = Translator.CreateContext(0, acc, opts).Translate();
        }
        if (glsl && (p.Code.Contains("gl_BaryCoordEXT") || p.Code.Contains("gl_BaryCoordNoPerspEXT")))
            throw new NotSupportedException("Fragment barycentric coordinates require primitive inputs unavailable in uam GLSL.");
        var res = new JsonObject
        {
            ["key"] = key, ["stage"] = stage, ["program_stage"] = p.Info.Stage.ToString(),
            ["notes"] = new JsonArray(acc.Notes.ConvertAll(n => (JsonNode)n).ToArray()),
        };
        if (acc.UniformTableCandidate) res["ubo_table_candidate"] = true;
        var cb = new JsonArray(); foreach (var b in p.Info.CBuffers) cb.Add((JsonNode)new JsonObject { ["binding"] = b.Binding, ["slot"] = b.Slot });
        var sb = new JsonArray(); foreach (var b in p.Info.SBuffers) sb.Add((JsonNode)new JsonObject { ["binding"] = b.Binding, ["slot"] = b.Slot, ["cb_slot"] = b.SbCbSlot, ["cb_offset"] = b.SbCbOffset });
        var tx = new JsonArray(); foreach (var t in p.Info.Textures) tx.Add((JsonNode)new JsonObject { ["binding"] = t.Binding, ["type"] = t.Type.ToString(), ["cbuf_slot"] = t.CbufSlot, ["handle"] = t.HandleIndex, ["array"] = t.ArrayLength });
        var im = new JsonArray(); foreach (var t in p.Info.Images) im.Add((JsonNode)new JsonObject { ["binding"] = t.Binding, ["type"] = t.Type.ToString(), ["format"] = t.Format.ToString(), ["cbuf_slot"] = t.CbufSlot, ["handle"] = t.HandleIndex, ["array"] = t.ArrayLength });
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
        if (glsl && stage == "ds") p = new ShaderProgram(p.Info, p.Language, acc.TessPoints(p.Code));
        return (p, res.ToJsonString(new System.Text.Json.JsonSerializerOptions { WriteIndented = true }));
    }

    static (string, string) Failure(Exception error)
    {
        if (Environment.GetEnvironmentVariable("O2N_STACK") == "1") Console.Error.WriteLine(error);
        string where = (error.StackTrace ?? "").Split('\n').FirstOrDefault(l => l.Contains("Ryujinx"))?.Trim() ?? "";
        return ($"{error.GetType().Name}: {error.Message.Split('\n')[0]}", where);
    }

    static byte[] ReadInput(JsonObject job, string name, Dictionary<string, FileStream> parts)
    {
        if (job[name + "_part"] == null)
        {
            var file = job[name + "_file"] ?? job[name];
            return file == null ? Array.Empty<byte>() : File.ReadAllBytes((string)file);
        }

        string path = RequiredString(job, name + "_part");
        if (!parts.TryGetValue(path, out FileStream stream))
        {
            if (parts.Count >= 64)
            {
                foreach (FileStream old in parts.Values) old.Dispose();
                parts.Clear();
            }
            parts.Add(path, stream = File.OpenRead(path));
        }
        long offset = (long)job[name + "_off"];
        int length = (int)job[name + "_len"];
        if (offset < 0 || length < 0 || offset > stream.Length || length > stream.Length - offset)
            throw new JsonException($"Invalid range for {name}.");
        byte[] data = new byte[length];
        stream.Position = offset;
        stream.ReadExactly(data);
        return data;
    }

    static int Worker(JsonObject host, bool relaxFragmentPrecise, bool packedFp16)
    {
        var utf8 = new UTF8Encoding(false);
        using var input = new StreamReader(Console.OpenStandardInput(), utf8);
        using var output = new StreamWriter(Console.OpenStandardOutput(), utf8) { AutoFlush = true, NewLine = "\n" };
        Console.SetOut(Console.Error);
        var parts = new Dictionary<string, FileStream>();
        try
        {
            output.WriteLine("{\"ready\":1}");
            while (input.ReadLine() is string line)
            {
                JsonObject result;
                try
                {
                    var job = JsonNode.Parse(line) as JsonObject ?? throw new JsonException("Expected a job object.");
                    RequiredString(job, "key");
                    RequiredString(job, "stage");
                    string gzPath = RequiredString(job, "glsl_gz"), jsonPath = RequiredString(job, "bindings");
                    byte[] code = ReadInput(job, "code", parts), c1 = ReadInput(job, "c1", parts);
                    var (program, bindings) = Translate(code, c1, job, host, true, relaxFragmentPrecise, packedFp16);
                    byte[] glsl = utf8.GetBytes(program.Code);
                    try
                    {
                        using (var file = File.Create(gzPath + ".tmp"))
                        using (var gzip = new GZipStream(file, CompressionLevel.Fastest))
                        {
                            gzip.Write(glsl);
                        }
                        File.WriteAllText(jsonPath + ".tmp", bindings);
                        File.Move(gzPath + ".tmp", gzPath, true);
                        File.Move(jsonPath + ".tmp", jsonPath, true);
                    }
                    finally
                    {
                        File.Delete(gzPath + ".tmp");
                        File.Delete(jsonPath + ".tmp");
                    }
                    result = new JsonObject
                    {
                        ["sha1"] = Convert.ToHexStringLower(SHA1.HashData(glsl)), ["raw_len"] = glsl.Length,
                    };
                }
                catch (Exception error)
                {
                    var (message, where) = Failure(error);
                    result = new JsonObject { ["error"] = message, ["where"] = where };
                }
                output.WriteLine(result.ToJsonString());
            }
            return 0;
        }
        finally
        {
            foreach (FileStream stream in parts.Values) stream.Dispose();
        }
    }
}
