// Built against the baseline and staged compiler. Exercise raw D3D9 state
// rather than hand-writing an expected SPIR-V shader.
#include "d3d9_fixed_function.cpp"
#include <fstream>

int main(int argc, char** argv) {
  if (argc != 2) return 1;
  using namespace dxvk;
  Config config;
  D3D9Options options(nullptr, config);
  for (unsigned op = D3DTOP_SELECTARG1; op <= D3DTOP_LERP; ++op) {
    for (unsigned pos = 0; pos < TextureArgCount; ++pos) {
      D3D9FFShaderKeyFS key;
      auto& stage = key.Stages[0].Contents;
      stage.ColorOp = op;
      stage.AlphaOp = D3DTOP_SELECTARG1;
      stage.ColorArg0 = pos == 0 ? D3DTA_TEXTURE : D3DTA_TFACTOR;
      stage.ColorArg1 = pos == 1 ? D3DTA_TEXTURE : D3DTA_DIFFUSE;
      stage.ColorArg2 = pos == 2 ? D3DTA_TEXTURE : D3DTA_CURRENT;
      stage.AlphaArg0 = D3DTA_TFACTOR;
      stage.AlphaArg1 = D3DTA_DIFFUSE;
      stage.AlphaArg2 = D3DTA_CONSTANT | D3DTA_COMPLEMENT;
      if (op == D3DTOP_BUMPENVMAP || op == D3DTOP_BUMPENVMAPLUMINANCE) {
        auto& next = key.Stages[1].Contents;
        next.ColorOp = next.AlphaOp = D3DTOP_SELECTARG1;
        next.ColorArg1 = next.AlphaArg1 = D3DTA_TEXTURE;
      }
      for (unsigned path = 0; path < 3; ++path) {
        auto variant = key;
        auto& first = variant.Stages[0].Contents;
        if (path == 1) {
          first.AlphaOp = first.ColorOp;
          first.AlphaArg0 = first.ColorArg0;
          first.AlphaArg1 = first.ColorArg1;
          first.AlphaArg2 = first.ColorArg2;
        } else if (path == 2) {
          first.AlphaOp = first.ColorOp;
          first.AlphaArg0 = first.ColorArg0 | D3DTA_COMPLEMENT;
          first.AlphaArg1 = first.ColorArg1 | D3DTA_ALPHAREPLICATE;
          first.AlphaArg2 = first.ColorArg2;
          first.ColorOp = D3DTOP_SELECTARG1;
        }
        std::string name = std::to_string(op) + "-" + std::to_string(pos) + "-" + std::to_string(path);
        D3D9FFShaderCompiler compiler(nullptr, variant, name, &options);
        std::ofstream stream(std::string(argv[1]) + "/" + name + ".spv", std::ios::binary);
        compiler.compile()->dump(stream);
        if (!stream) return 2;
      }
    }
  }
}
