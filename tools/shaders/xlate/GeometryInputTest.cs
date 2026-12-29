using Ryujinx.Graphics.Shader;
using System;
using System.Collections.Generic;
using System.Text.Json.Nodes;

// The input primitive of a geometry shader (Accessor.GsInput), read from the vertex count tests in its code.
static class GeometryInputTest
{
    private const byte Info = 4, Count = 5, Other = 9;
    private const int LessEqual = 3, Greater = 4, NotEqual = 5;

    public static int Run()
    {
        bool ok = true;
        void Check(string name, InputTopology expected, params (ulong, ulong)[] code)
        {
            InputTopology got = Input(code, null);
            if (got != expected)
            {
                Console.Error.WriteLine($"geometry-input: {name}: {got}, expected {expected}");
                ok = false;
            }
        }

        (ulong, ulong)[] Tests(params int[] vertices)
        {
            var code = new List<(ulong, ulong)> { ReadInfo(Info), CountByte(Count, Info), TestFirst(Count) };
            foreach (int vertex in vertices) code.Add(Test(Count, vertex));
            return code.ToArray();
        }

        Check("no vertex count", InputTopology.Points);
        Check("vertex 0", InputTopology.Points, Tests());
        Check("vertices 0 and 1", InputTopology.Lines, Tests(1));
        Check("vertices 0 to 2", InputTopology.Triangles, Tests(1, 2));
        Check("vertices in another order", InputTopology.Triangles, Tests(2, 1));
        Check("vertices 0 to 3", InputTopology.LinesAdjacency, Tests(1, 2, 3));
        Check("every other vertex of 6", InputTopology.TrianglesAdjacency, Tests(2, 4));
        Check("the opposite test", InputTopology.Triangles, ReadInfo(Info), CountByte(Count, Info), Test(Count, 2, Greater));
        // Register 0 is also what an instruction without a result has in the place of its result: a test, a branch.
        Check("the count in register 0", InputTopology.Triangles,
              ReadInfo(Info), CountByte(0, Info), TestFirst(0), Test(0, 1), Branch, Test(0, 2));
        Check("the info in register 0", InputTopology.Triangles,
              ReadInfo(0), TestFirst(Other), Branch, CountByte(Count, 0), Test(Count, 1), Test(Count, 2));
        Check("one register for both", InputTopology.Triangles, ReadInfo(0), CountByte(0, 0), TestFirst(0), Test(0, 1), Test(0, 2));
        Check("a uniform register of the same number", InputTopology.Triangles,
              ReadInfo(Info), MoveUniform(Info), CountByte(Count, Info), MoveUniform(Count), Test(Count, 2));
        // Tests of other values.
        Check("another register", InputTopology.Points, ReadInfo(Info), CountByte(Count, Info), Test(Other, 2));
        Check("the count byte of another value", InputTopology.Points, ReadInfo(Info), CountByte(Count, Other), Test(Count, 2));
        Check("the count overwritten", InputTopology.Points, ReadInfo(Info), CountByte(Count, Info), Move(Count), Test(Count, 2));
        Check("the info overwritten", InputTopology.Points, ReadInfo(Info), Move(Info), CountByte(Count, Info), Test(Count, 2));
        Check("a signed test", InputTopology.Points, ReadInfo(Info), CountByte(Count, Info), Test(Count, 2, LessEqual, true));
        Check("a test for a number", InputTopology.Points, ReadInfo(Info), CountByte(Count, Info), Test(Count, 2, NotEqual));
        Check("a number above every primitive's", InputTopology.Points, ReadInfo(Info), CountByte(Count, Info), Test(Count, 32));

        ok &= Input(Tests(1, 2), "points") == InputTopology.Points;   // the job's name wins
        Console.WriteLine($"geometry-input: {(ok ? "passed" : "FAILED")}");
        return ok ? 0 : 1;
    }

    private static InputTopology Input((ulong, ulong)[] code, string named)
    {
        byte[] bytes = new byte[0x80 + code.Length * 16];
        for (int i = 0; i < code.Length; i++)
        {
            BitConverter.TryWriteBytes(bytes.AsSpan(0x80 + i * 16), code[i].Item1);
            BitConverter.TryWriteBytes(bytes.AsSpan(0x88 + i * 16), code[i].Item2);
        }
        var job = new JsonObject { ["stage"] = "gs" };
        if (named != null) job["gs_input"] = named;
        return new Accessor(bytes, Array.Empty<byte>(), job, null).GsInput();
    }

    // S2R dst, SR_INVOCATION_INFO
    private static (ulong, ulong) ReadInfo(byte dst) => (0x7919 | (ulong)dst << 16, 0x1d00);
    // PRMT dst, src, 0x7772, RZ
    private static (ulong, ulong) CountByte(byte dst, byte src) => (0x7772_0000_7816 | (ulong)dst << 16 | (ulong)src << 24, 0xff);
    // ISETP.LE.U32.AND P0, PT, count, vertex, PT
    private static (ulong, ulong) Test(byte count, int vertex, int compare = LessEqual, bool signed = false) =>
        (0x780c | (ulong)count << 24 | (ulong)vertex << 32, 0x3f0_0070 | (ulong)compare << 12 | (signed ? 1UL << 9 : 0));
    // ISETP.LE.U32.AND P0, PT, count, RZ, PT
    private static (ulong, ulong) TestFirst(byte count) => (0xff_0000_720c | (ulong)count << 24, 0x3f0_3070);
    // MOV dst, 3
    private static (ulong, ulong) Move(byte dst) => (0x3_0000_7802 | (ulong)dst << 16, 0xf00);
    // UMOV dst, 3
    private static (ulong, ulong) MoveUniform(byte dst) => (0x3_0000_7882 | (ulong)dst << 16, 0xf00);
    // BRA to the next instruction
    private static readonly (ulong, ulong) Branch = (0x7947, 0x383_ffff);
}
