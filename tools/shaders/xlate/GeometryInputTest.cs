using Ryujinx.Graphics.Shader;
using System;
using System.Text.Json.Nodes;

static class GeometryInputTest
{
    public static int Run()
    {
        var job = new JsonObject { ["stage"] = "gs" };
        byte[] code = new byte[0x80 + 10 * 16];
        code[15] = 7;
        void Op(int i, int opcode, int dst, uint src)
        {
            var word = code.AsSpan(0x80 + i * 16);
            BitConverter.TryWriteBytes(word, opcode | (dst << 16));
            BitConverter.TryWriteBytes(word[4..], src);
        }
        for (int i = 0; i < 3; i++)
        {
            Op(i, 0x923, i + 4, 0);
            Op(i + 3, 0x321, 0, (uint)(i + 4));
        }
        Op(6, 0x919, 1, 0);
        code[0x80 + 6 * 16 + 9] = 0x1d;
        Op(7, 0x816, 0, 0x7772);
        code[0x80 + 7 * 16 + 3] = 1;
        Op(8, 0x80c, 0, 1);
        Op(9, 0x80c, 0, 2);
        var a = new Accessor(code, job, null);
        bool ok = a.GsInput() == InputTopology.Triangles;
        job["gs_input"] = "points";
        ok &= a.GsInput() == InputTopology.Points;
        job.Remove("gs_input");
        Op(5, 0x321, 0, 4);
        ok &= a.GsInput() == InputTopology.Points;
        // A point sprite may emit a triangle strip without testing the input count.
        Op(5, 0x321, 0, 6);
        Op(9, 0, 0, 0);
        ok &= a.GsInput() == InputTopology.Points;
        Op(9, 0x80c, 0, 2);
        Op(2, 0x923, 5, 0);
        ok &= a.GsInput() == InputTopology.Points;
        Console.WriteLine($"Geometry input: {(ok ? "passed" : "FAILED")}");
        return ok ? 0 : 1;
    }
}
