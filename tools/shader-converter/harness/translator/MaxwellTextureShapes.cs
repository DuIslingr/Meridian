// SPDX-License-Identifier: MIT
using Ryujinx.Graphics.Shader.Decoders;
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;

namespace Ryujinx.Graphics.Shader
{
    /// The shapes in which a Switch 1 program samples its textures: what a query of a texture's size, which does not name the shape, is about.
    public static class MaxwellTextureShapes
    {
        /// code: the instructions, from the first scheduling word on. Handles as TXQ has them.
        public static Dictionary<int, SamplerType> Find(ReadOnlySpan<byte> code)
        {
            Dictionary<int, SamplerType> shapes = [];
            ReadOnlySpan<ulong> words = MemoryMarshal.Cast<byte, ulong>(code);

            for (int index = 0; index < words.Length; index++)
            {
                if ((index & 3) == 0)
                {
                    continue;   // scheduling
                }

                ulong word = words[index];
                (int handle, SamplerType type) = InstTable.GetOp(0, word).Name switch
                {
                    InstName.Tex when new InstTex(word) is var op => (op.TidB, Of(op.Dim)),
                    InstName.Tld when new InstTld(word) is var op => (op.TidB, Of(op.Dim) | (op.Ms ? SamplerType.Multisample : 0)),
                    InstName.Tld4 when new InstTld4(word) is var op => (op.TidB, Of(op.Dim)),
                    InstName.Tmml when new InstTmml(word) is var op => (op.TidB, Of(op.Dim)),
                    InstName.Txd when new InstTxd(word) is var op => (op.TidB, Of(op.Dim)),
                    InstName.Tld4s when new InstTld4s(word) is var op => (op.TidB, SamplerType.Texture2D),
                    InstName.Texs when new InstTexs(word) is var op => (op.TidB, Of(op.Target)),
                    InstName.Tlds when new InstTlds(word) is var op => (op.TidB, Of(op.Target)),
                    _ => (0, SamplerType.None),
                };

                if (type != SamplerType.None)
                {
                    shapes.TryAdd(handle, type);
                }
            }

            return shapes;
        }

        // 1D textures are sampled as 2D ones (InstEmit.Sample1DAs2D).
        private static SamplerType Of(TexDim dim) => dim switch
        {
            TexDim.Array1d or TexDim.Array2d => SamplerType.Texture2D | SamplerType.Array,
            TexDim._3d or TexDim.Array3d => SamplerType.Texture3D,
            TexDim.Cube => SamplerType.TextureCube,
            TexDim.ArrayCube => SamplerType.TextureCube | SamplerType.Array,
            _ => SamplerType.Texture2D,
        };

        private static SamplerType Of(TexsTarget target) => target switch
        {
            TexsTarget.Texture2DArray or TexsTarget.Texture2DArrayLodZero or TexsTarget.Texture2DArrayLodZeroDepthCompare => SamplerType.Texture2D | SamplerType.Array,
            TexsTarget.Texture3D or TexsTarget.Texture3DLodZero => SamplerType.Texture3D,
            TexsTarget.TextureCube or TexsTarget.TextureCubeLodLevel => SamplerType.TextureCube,
            _ => SamplerType.Texture2D,
        };

        private static SamplerType Of(TldsTarget target) => target switch
        {
            TldsTarget.Texture3DLodZero => SamplerType.Texture3D,
            TldsTarget.Texture2DArrayLodZero => SamplerType.Texture2D | SamplerType.Array,
            TldsTarget.Texture2DLodZeroMultisample => SamplerType.Texture2D | SamplerType.Multisample,
            _ => SamplerType.Texture2D,
        };
    }
}
