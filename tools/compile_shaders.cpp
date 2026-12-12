/**
 * @file tools/compile_shaders.cpp
 * @brief Compile D3D11 bytecode and fingerprint its source dependencies for runtime fallback.
 */

// standard includes
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
#include <string_view>

// lib includes
#include <d3dcompiler.h>
#include <openssl/sha.h>
#include <wrl/client.h>

/** @brief Emit a C++ initializer containing exact bytecode or a source digest. */
static void emit(std::ostream &out, std::span<const unsigned char> bytes) {
  out << "{";
  for (unsigned char value : bytes) {
    out << static_cast<unsigned>(value) << ',';
  }
  out << "}";
}

/** @brief Compile from the shader directory with the same profiles and flags as the release host. */
int wmain(int argc, wchar_t **argv) {
  if (argc < 3) {
    return 1;
  }
  std::ofstream out {std::filesystem::path(argv[1]), std::ios::binary};
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out << "static constexpr std::pair<const char *, crypto::sha256_t> shader_sources[] = {\n";
  for (int i = 2; i < argc; ++i) {
    const std::filesystem::path path {argv[i]};
    std::ifstream input(path, std::ios::binary);
    if (!input) {
      return 1;
    }
    std::string text(std::istreambuf_iterator<char>(input), {});
    unsigned char hash[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char *>(text.data()), text.size(), hash);
    out << "{\"" << path.generic_string() << "\",";
    emit(out, hash);
    out << "},\n";
  }
  out << "};\n";
  const auto compile = [&](const char *name, const char *file, std::string_view mode) {
    const D3D_SHADER_MACRO defines[] {{"TONEMAP_HDR_TO_SDR", "1"}, {nullptr, nullptr}};
    const bool vertex = mode == "vertex";
    Microsoft::WRL::ComPtr<ID3DBlob> code, messages;
    const auto status = D3DCompileFromFile(std::filesystem::path(file).c_str(), mode == "tone_mapped" ? defines : nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, mode == "compute" ? "main_cs" : vertex ? "main_vs" :
                                                                                                                                                                                                       "main_ps",
                                           mode == "compute" ? "cs_5_0" : vertex ? "vs_5_0" :
                                                                                   "ps_5_0",
                                           D3DCOMPILE_ENABLE_STRICTNESS,
                                           0,
                                           &code,
                                           &messages);
    if (messages) {
      std::cerr << file << ": " << static_cast<const char *>(messages->GetBufferPointer());
    }
    if (FAILED(status)) {
      return false;
    }
    out << "static constexpr unsigned char " << name << "_bytes[] = ";
    emit(out, {static_cast<const unsigned char *>(code->GetBufferPointer()), code->GetBufferSize()});
    out << ";\n";
    return true;
  };
#define SHADER(name, file, mode) \
  if (!compile(#name, #file ".hlsl", #mode)) \
    return 1;
#include "src/platform/windows/shaders.inc"
#undef SHADER
  out.close();
  return 0;
}
