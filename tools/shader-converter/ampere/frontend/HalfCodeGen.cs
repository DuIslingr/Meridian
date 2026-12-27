using Spv.Generator;
using static Spv.Specification;

namespace Ryujinx.Graphics.Shader.CodeGen.Spirv
{
    // Types of the packed half instructions (HalfFusedMultiplyAdd2x16, HalfShuffle2x16).
    partial class CodeGenContext
    {
        private bool _hasFloat16;

        /// f16vec2; the module declares Float16 the first time one is used.
        public Instruction TypeHalf2()
        {
            if (!_hasFloat16)
            {
                AddCapability(Capability.Float16);
                _hasFloat16 = true;
            }

            return TypeVector(TypeFloat(16), 2);
        }
    }
}
