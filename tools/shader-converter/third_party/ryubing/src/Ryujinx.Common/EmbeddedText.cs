// Stands in for Ryujinx.Common's EmbeddedResources (which pulls in the logger and NuGet packages): the GLSL helper texts only.
using System;
using System.IO;
using System.Linq;
namespace Ryujinx.Common
{
    public static class EmbeddedResources
    {
        public static string ReadAllText(string filename)
        {
            string name = filename.Replace('/', '.');
            var asm = AppDomain.CurrentDomain.GetAssemblies().First(a => a.GetName().Name == "Ryujinx.Graphics.Shader");
            using var r = new StreamReader(asm.GetManifestResourceStream(name) ?? asm.GetManifestResourceStream("Ryujinx.Graphics.Shader." + name));
            return r.ReadToEnd();
        }
    }
}
