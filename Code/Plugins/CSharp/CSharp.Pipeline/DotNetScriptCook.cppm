// SPDX-License-Identifier: MIT
// Copyright (c) 2026-Present Robert Campbell

// CSharp.Pipeline - the `csharp.pipeline` module (tooling).
//
// The C# cook. A C# project (a .csproj, a ScriptAssemblyAsset) builds with `dotnet build`: every
// .cs under its folder, against the engine's managed runtime, into one assembly with its debug
// symbols; the runtime then describes every public class (its handlers, its inspector fields with
// their defaults, tooltips and replication). Each .cs asset's class cooks from that description.
// A build's errors come back at their source file and line.

module;
#include "Core/Prelude.h"

export module csharp.pipeline;

import foundation.core;
import foundation.script;
import foundation.script.resource;
import script.pipeline;

using namespace foundation::core;
using namespace foundation::script;

using namespace pipeline; // its bases

export namespace csharp
{
    /// The engine's managed runtime a project builds against (Engine.Runtime.dll), where the
    /// engine looks for it: DotNet/ beside the running executable.
    [[nodiscard]] String EngineRuntimeAssemblyPath();

    /// The C# classes `source` declares (`class Name`, after any modifiers), in order, each by its
    /// full type name (its namespace's and enclosing types' names before its own, joined by dots,
    /// as the runtime names it) and with the behavior kind it names among its bases
    /// (`class Mover : EntityBehavior`); None for one that names none here (a helper, or a class deriving from a kind through a base of its own, which
    /// only the built assembly knows).
    [[nodiscard]] Array<DeclaredScriptClass> ListCSharpClasses(StringView source);

    /// Parses a description the runtime wrote (Runtime.cs's DescribeAssembly) into `out`'s classes;
    /// a "warning" line goes to `sink` as a warning.
    void ParseAssemblyDescription(StringView text, ScriptAssemblySource& out, CookScriptErrorSink& sink);

    /// The build's errors and warnings in `output` (MSBuild's "file(line,col): error CODE: text"),
    /// each once, to `sink`, with a file under `root` named by its path relative to it.
    void ReportBuildOutput(StringView output, StringView root, CookScriptErrorSink& sink);

    /// Registers the C# cooks (the class cook and the project build), made from `allocator`, and the
    /// C# backend. Idempotent.
    void RegisterDotNetScriptCook(IAllocator& allocator);
}
