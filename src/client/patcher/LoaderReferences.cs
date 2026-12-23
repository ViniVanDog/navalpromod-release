using Mono.Cecil;

namespace Promod.Patcher;

// The game's types, methods and fields the loader (Promod.Client.dll) calls,
// checked against a game folder's own assemblies. The loader is built
// against the known build; on another build a member it uses may be gone
// or changed, which the game would only notice when that part of Promod
// first runs (a MissingMethodException in the log, a screen that stops
// working). This finds them all before the game starts, also the private
// ones the loader looks up by name (its class HiddenMembers lists them). The framework's own assemblies (mscorlib, System*)
// are left out: the loader is built against the same Mono profile.
public static class LoaderReferences
{
    // The members `loaderPath` uses that the assemblies in `managed` do not
    // have, as "Type::Member" (sorted, each once).
    public static IReadOnlyList<string> Missing(string loaderPath, string managed)
    {
        var resolver = new DefaultAssemblyResolver();
        resolver.AddSearchDirectory(managed);
        using var loader = AssemblyDefinition.ReadAssembly(loaderPath, new ReaderParameters { AssemblyResolver = resolver });
        var module = loader.MainModule;
        var missing = new SortedSet<string>(StringComparer.Ordinal);
        foreach (var type in module.GetTypeReferences())
        {
            if (!FromTheGame(type)) continue;
            if (TryResolve(type.Resolve) == null) missing.Add(type.FullName);
        }
        foreach (var member in module.GetMemberReferences())
        {
            var declaring = member.DeclaringType;
            if (declaring == null || declaring.IsArray || !FromTheGame(declaring.GetElementType())) continue;
            object? found = member switch
            {
                MethodReference method => TryResolve(method.Resolve),
                FieldReference field => TryResolve(field.Resolve),
                _ => member,
            };
            if (found == null) missing.Add(declaring.GetElementType().FullName + "::" + member.Name);
        }
        foreach (string member in Hidden(module))
            if (!HasHidden(resolver, member)) missing.Add(member + " (private)");
        return missing.ToList();
    }

    // The loader's own list of the private members it looks up by name
    // (loader/HiddenMembers.cs): its string constants, "Type::member".
    private static IReadOnlyList<string> Hidden(ModuleDefinition loader) =>
        loader.GetType("Promod.Client.HiddenMembers")?.Fields.Where(field => field.HasConstant).Select(field => field.Constant as string)
            .OfType<string>().ToList() ?? new List<string>();

    // Whether the game has the member as the loader's lookup finds it: an
    // instance member, not public, of that type itself.
    private static bool HasHidden(IAssemblyResolver resolver, string member)
    {
        int at = member.IndexOf("::", StringComparison.Ordinal);
        string name = member[(at + 2)..];
        AssemblyDefinition game;
        try { game = resolver.Resolve(new AssemblyNameReference("Assembly-CSharp", null)); }
        catch (AssemblyResolutionException) { return false; }
        var type = game.MainModule.GetType(member[..at]);
        return type != null && (type.Fields.Any(field => field.Name == name && !field.IsStatic && !field.IsPublic)
                                || type.Methods.Any(method => method.Name == name && !method.IsStatic && !method.IsPublic));
    }

    // One line for the installer and the patcher.
    public static string Report(IReadOnlyList<string> missing)
    {
        if (missing.Count == 0) return "Promod's loader: every game member it uses is in this build";
        const int shown = 12;
        return $"WARNING: this game build lacks {missing.Count} game members Promod's loader uses; the parts of Promod that use them "
               + "will fail when they run:\n    " + string.Join("\n    ", missing.Take(shown))
               + (missing.Count > shown ? $"\n    ... and {missing.Count - shown} more" : "");
    }

    private static bool FromTheGame(TypeReference type)
    {
        string? scope = type.Scope switch
        {
            AssemblyNameReference assembly => assembly.Name,
            ModuleDefinition => null,   // the loader's own
            _ => type.Scope?.Name,
        };
        return scope != null && scope != "mscorlib" && scope != "netstandard"
            && !scope.Equals("System", StringComparison.Ordinal) && !scope.StartsWith("System.", StringComparison.Ordinal);
    }

    private static T? TryResolve<T>(Func<T> resolve) where T : class
    {
        try { return resolve(); }
        catch (AssemblyResolutionException) { return null; }
    }
}
