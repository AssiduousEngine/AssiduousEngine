// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// WGSL cook: translates one HLSL shader stage to browser-conformant WGSL.
//
//   HLSL --DXC--> SPIR-V (vulkan1.1 + engine Standard binding shifts)
//        --naga--> WGSL
//        --tint--> validated (Chrome/Dawn conformance oracle)
//
// Cook time only (the export path), never at runtime: it shells out to the vendored naga and tint
// executables through core::RunProcess (paths baked in as BUILDSYSTEM_NAGA_PATH and
// BUILDSYSTEM_TINT_PATH by ThirdParty::ShaderCookTools in ThirdParty/CMakeLists.txt). naga is the
// version-matched translator (the same naga is wgpu-native's WGSL validator); tint errors on WGSL
// uniformity violations naga only warns on, so it is the second gate that catches
// browser-incompatible shaders at cook time.
//
// The intermediate SPIR-V and WGSL are written to a caller-provided scratch directory, since naga
// reads an input file and writes an output file (no stdin/stdout streaming for the emit path).

module;
#include "Core/Prelude.h"
#include <atomic>

export module foundation.shaders:wgsl_cook;

import foundation.core;
import :types;
import :compiler;
import :flags;
import :variants;

using namespace foundation::core;

export namespace foundation::shaders
{
    // Where translation stopped (Ok on success).
    enum class WgslCookStage
    {
        Ok,
        Compile,   // DXC HLSL -> SPIR-V failed
        Translate, // naga SPIR-V -> WGSL failed (or naga could not be run)
        Validate,  // tint rejected the WGSL (browser-incompatible) or could not be run
    };

    struct WgslCookResult
    {
        bool success = false;
        WgslCookStage failedStage = WgslCookStage::Ok;
        String wgsl;  // the translated WGSL, on success
        String error; // the tool diagnostic (DXC / naga / tint), on failure
    };

    // naga writes a float literal in full decimal digits ("1000000000000000000000000000000f" for
    // 1e30), and WebKit's WGSL parser (Safari's WebGPU, and every browser on iOS) refuses one that
    // long, so the shader fails to compile there and the game draws nothing. A literal whose
    // whole-number part has more than nine digits (and no fraction or exponent of its own) is
    // written with an exponent and one digit before the point instead: the same value, since naga
    // writes the shortest digits that read back as the same f32. Everything else is left as it is.
    [[nodiscard]] inline String ShortenLongFloatLiterals(StringView wgsl)
    {
        const auto isDigit = [](utf8char c) { return c >= u8'0' && c <= u8'9'; };
        const auto isWord = [&](utf8char c)
        { return isDigit(c) || (c >= u8'a' && c <= u8'z') || (c >= u8'A' && c <= u8'Z') || c == u8'_' || c == u8'.'; };
        String out;
        usize i = 0;
        while (i < wgsl.Size())
        {
            const bool starts = isDigit(wgsl[i]) && (i == 0 || !isWord(wgsl[i - 1]));
            if (!starts)
            {
                out.PushBack(wgsl[i]);
                ++i;
                continue;
            }
            usize end = i;
            while (end < wgsl.Size() && isDigit(wgsl[end]))
                ++end;
            const usize digits = end - i;
            const bool floatSuffix = end < wgsl.Size() && wgsl[end] == u8'f' &&
                                     (end + 1 == wgsl.Size() || !isWord(wgsl[end + 1]));
            if (digits <= 9 || !floatSuffix || wgsl[i] == u8'0')
            {
                out.Append(wgsl.SubStr(i, end - i));
                i = end;
                continue;
            }
            // The significant digits (trailing zeros dropped) and the power of ten of the first.
            usize significant = digits;
            while (significant > 1 && wgsl[i + significant - 1] == u8'0')
                --significant;
            out.PushBack(wgsl[i]);
            if (significant > 1)
            {
                out.PushBack(u8'.');
                out.Append(wgsl.SubStr(i + 1, significant - 1));
            }
            AppendFormat(out, u8"e{}f", digits - 1);
            i = end + 1;
        }
        return out;
    }

    // A cook-time tool's file name on this platform: `naga` and `tint` beside a tool on Linux and
    // macOS, `naga.exe` and `tint.exe` on Windows.
    [[nodiscard]] inline String CookToolFileName(StringView tool)
    {
        String name(tool);
#if PLATFORM_WINDOWS
        name.Append(u8".exe");
#endif
        return name;
    }

    // Where a cook-time tool runs from: `directory`'s copy when it has one (the editor's download
    // carries naga and tint beside its executables), else `builtPath`, the vendored copy in the
    // source tree the build named (empty when none was found for this host).
    [[nodiscard]] inline String ResolveCookTool(StringView directory, StringView tool, StringView builtPath)
    {
        if (!directory.IsEmpty())
        {
            String beside = PathJoin(directory, CookToolFileName(tool).AsView());
            if (FileExists(beside.AsView()))
            {
                return beside;
            }
        }
        return String(builtPath);
    }

    // How long naga or tint may take on one shader before the cook gives it up: a translation takes
    // well under a second, and a hung tool would otherwise stall the cook for good.
    inline constexpr u32 kToolTimeoutMilliseconds = 120000;

    // Translates HLSL shader stages to WGSL at cook time. Borrows a DXC Compiler (the SPIR-V front
    // end) and writes intermediates into `scratchDir` (must exist and be writable). naga and tint
    // default to the vendored binaries; a host with no vendored binary for its platform leaves the
    // path empty and Translate reports the tool missing (at the Translate stage for naga, at the
    // Validate stage for tint when validation is requested). Skipping validation is an explicit
    // opt-out, never silent.
    class WgslTranslator
    {
    public:
        WgslTranslator(Compiler& compiler, StringView scratchDir)
            : m_compiler(&compiler), m_scratchDir(scratchDir)
        {
            // Beside the running executable first (a downloaded editor carries them there), then the
            // vendored copies in the source tree the build found, which a downloaded editor's
            // machine does not have.
            StringView builtNaga;
            StringView builtTint;
#ifdef BUILDSYSTEM_NAGA_PATH
            builtNaga = StringView(reinterpret_cast<const char8_t*>(BUILDSYSTEM_NAGA_PATH));
#endif
#ifdef BUILDSYSTEM_TINT_PATH
            builtTint = StringView(reinterpret_cast<const char8_t*>(BUILDSYSTEM_TINT_PATH));
#endif
            const String executableDirectory = GetExecutableDirectory();
            m_naga = ResolveCookTool(executableDirectory.AsView(), u8"naga", builtNaga);
            m_tint = ResolveCookTool(executableDirectory.AsView(), u8"tint", builtTint);
        }

        void SetNagaPath(StringView p) { m_naga = String(p); }
        void SetTintPath(StringView p) { m_tint = String(p); }
        // Run tint over naga's output (default true). Off translates only, with no conformance gate.
        void SetValidateWithTint(bool v) { m_validate = v; }

        // A translator like this one over another compiler, for another thread.
        [[nodiscard]] WgslTranslator Over(Compiler& compiler) const
        {
            WgslTranslator other(*this);
            other.m_compiler = &compiler;
            return other;
        }

        [[nodiscard]] bool HasNaga() const noexcept { return !m_naga.IsEmpty(); }
        [[nodiscard]] bool HasTint() const noexcept { return !m_tint.IsEmpty(); }

        // `entryPoint` is the stage's function in `hlsl`; the WGSL keeps its name (naga carries the
        // SPIR-V entry name through), so a pipeline asks for the same name on every backend.
        [[nodiscard]] WgslCookResult Translate(StringView hlsl, ShaderStage stage,
                                               StringView entryPoint,
                                               ShaderFlags flags = ShaderFlags::None,
                                               Span<const StringView> includePaths = {})
        {
            WgslCookResult result;

            if (m_naga.IsEmpty())
            {
                result.failedStage = WgslCookStage::Translate;
                result.error = String(u8"naga-cli not vendored for this host (BUILDSYSTEM_NAGA_PATH "
                                      u8"unset) - cannot translate to WGSL");
                return result;
            }

            // 1. DXC: HLSL -> SPIR-V with the WebGPU compile settings (the vulkan1.1 target env and
            //    the engine-wide Standard binding shifts), as ShaderSystem feeds the WebGPU backend.
            Array<ShaderDefine> defines;
            AppendDefines(flags, defines);
            // Browsers have no push constants and reject WGSL var<push_constant>. Compile the
            // PUSH_CONSTANT blocks as ordinary cbuffers (register(b0, spaceN)) so naga emits a
            // @group(spaceN) @binding(0) var<uniform> the browser accepts; the WebGPU backend feeds
            // it per draw through its push-constant emulation (see push_constant.hlsli).
            defines.PushBack(ShaderDefine{u8"PUSH_CONSTANT_AS_CBUFFER", u8"1"});
            CompileOptions opts{};
            opts.shaderModel = u8"6_0";
            opts.optimizationLevel = 3;
            opts.spirvTargetEnvironment = u8"vulkan1.1";
            opts.bindingShifts = BindingShifts::Standard();
            opts.bindingShiftSets = 4;
            opts.defines = Span<const ShaderDefine>(defines.Data(), defines.Size());
            opts.includePaths = includePaths;
            opts.preserveInterface = ParsePreserveInterfaceDirective(hlsl);

            CompileResult cr{};
            const Status st =
                m_compiler->compile(reinterpret_cast<const u8*>(hlsl.Data()), hlsl.Size(), stage,
                                    entryPoint, ShaderTarget::SPIRV, opts, cr);
            if (st != ErrorCode::Ok || !cr.success)
            {
                result.failedStage = WgslCookStage::Compile;
                result.error = cr.messages != nullptr
                                   ? String(reinterpret_cast<const char8_t*>(cr.messages))
                                   : String(u8"DXC compile failed");
                m_compiler->freeResult(cr);
                return result;
            }

            const u64 id = s_counter.fetch_add(1, std::memory_order_relaxed);
            const String spvPath = ScratchPath(id, u8".spv");
            const String wgslPath = ScratchPath(id, u8".wgsl");

            const Status wroteSpv =
                WriteFile(spvPath.AsView(),
                          Span<const byte>(reinterpret_cast<const byte*>(cr.bytecode),
                                           cr.bytecodeSize));
            m_compiler->freeResult(cr);
            if (!wroteSpv.IsOk())
            {
                result.failedStage = WgslCookStage::Translate;
                result.error = String(u8"could not write intermediate SPIR-V to the scratch dir");
                return result;
            }

            // 2. naga: SPIR-V -> WGSL (writes wgslPath). --keep-coordinate-space is required:
            // without it naga bakes a clip-space Y adjustment into the WGSL that wgpu's runtime
            // SPIR-V frontend does not apply, so the cooked-WGSL path renders mirrored relative to
            // both the SPIR-V path and Vulkan (Render.Backend.Tests probes this). With the flag,
            // every WebGPU shader path shares Vulkan's raster orientation and the renderer needs
            // no Y-flip compensation (NeedsClipSpaceYFlip is false).
            const StringView nagaArgs[] = {u8"--keep-coordinate-space", spvPath.AsView(),
                                           wgslPath.AsView()};
            const ProcessResult np =
                RunProcess(m_naga.AsView(), Span<const StringView>(nagaArgs, 3), kToolTimeoutMilliseconds);
            if (!np.Ok())
            {
                result.failedStage = WgslCookStage::Translate;
                if (np.Ran())
                {
                    result.error = np.output;
                }
                else
                {
                    result.error = String(np.timedOut ? u8"naga did not finish in time: " : u8"could not run naga: ");
                    result.error += m_naga;
                }
                Cleanup(spvPath, wgslPath);
                return result;
            }

            const Result<Array<byte>> wgslBytes = ReadFile(wgslPath.AsView());
            if (!wgslBytes.HasValue())
            {
                result.failedStage = WgslCookStage::Translate;
                result.error = String(u8"naga reported success but produced no WGSL output");
                Cleanup(spvPath, wgslPath);
                return result;
            }
            const Array<byte>& wb = wgslBytes.Value();
            result.wgsl = ShortenLongFloatLiterals(StringView(reinterpret_cast<const char8_t*>(wb.Data()), wb.Size()));
            // tint validates what ships.
            if (!WriteFile(wgslPath.AsView(), Span<const byte>(reinterpret_cast<const byte*>(result.wgsl.Data()), result.wgsl.Size())).IsOk())
            {
                result.failedStage = WgslCookStage::Translate;
                result.error = String(u8"could not write the WGSL back to the scratch dir");
                Cleanup(spvPath, wgslPath);
                return result;
            }

            // 3. tint: validate the WGSL against the Chrome/Dawn frontend (uniformity and the
            // rest). When validation is requested but no tint is vendored for this host, fail
            // rather than skip: unvalidated WGSL is the class of output the browser rejects at
            // runtime, and tint is vendored to gate it at cook time. A host that has no tint opts
            // out explicitly (SetValidateWithTint(false) or ShaderCookOptions::validateWgsl =
            // false) and owns the risk.
            if (m_validate && m_tint.IsEmpty())
            {
                result.failedStage = WgslCookStage::Validate;
                result.error = String(u8"tint is not vendored for this host - WGSL validation is "
                                      u8"unavailable (pass validateWgsl=false to cook unvalidated "
                                      u8"WGSL at your own risk)");
                Cleanup(spvPath, wgslPath);
                return result;
            }
            if (m_validate && !m_tint.IsEmpty())
            {
                const StringView tintArgs[] = {u8"--format", u8"wgsl", wgslPath.AsView()};
                const ProcessResult tp =
                    RunProcess(m_tint.AsView(), Span<const StringView>(tintArgs, 3), kToolTimeoutMilliseconds);
                if (!tp.Ok())
                {
                    result.failedStage = WgslCookStage::Validate;
                    if (tp.Ran())
                    {
                        result.error = tp.output;
                    }
                    else
                    {
                        result.error = String(tp.timedOut ? u8"tint did not finish in time: " : u8"could not run tint: ");
                        result.error += m_tint;
                    }
                    Cleanup(spvPath, wgslPath);
                    return result;
                }
            }

            Cleanup(spvPath, wgslPath);
            result.success = true;
            result.failedStage = WgslCookStage::Ok;
            return result;
        }

    private:
        [[nodiscard]] String ScratchPath(u64 id, StringView ext) const
        {
            String s(m_scratchDir);
            s += u8"/wgslcook_";
            char8_t digits[24];
            int n = 0;
            if (id == 0)
            {
                digits[n++] = u8'0';
            }
            else
            {
                char8_t tmp[24];
                int t = 0;
                while (id != 0 && t < 24)
                {
                    tmp[t++] = static_cast<char8_t>(u8'0' + (id % 10));
                    id /= 10;
                }
                while (t != 0)
                {
                    digits[n++] = tmp[--t];
                }
            }
            s += StringView(digits, static_cast<usize>(n));
            s += ext;
            return s;
        }

        static void Cleanup(const String& a, const String& b)
        {
            (void)FileDelete(a.AsView());
            (void)FileDelete(b.AsView());
        }

        Compiler* m_compiler;
        String m_scratchDir;
        String m_naga;
        String m_tint;
        bool m_validate = true;
        // Every translator's, so two over one scratch folder never share a path.
        inline static std::atomic<u64> s_counter{0};
    };
}
