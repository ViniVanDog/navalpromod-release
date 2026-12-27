using System.Security.Cryptography;
using Mono.Cecil;

namespace Promod.Patcher;

// Patches a copy of the game for Promod: always from the shipped assembly,
// kept as Client_Data/Managed/Assembly-CSharp.pristine.dll (made on the first
// run), and only the known Steam build. Used by promod-patcher and the
// installer. Never patch the Steam folder itself.
public static class PromodPatcher
{
    // Assembly-CSharp.dll of the last Steam build of Naval Action.
    public const string KnownAssemblySha256 = "3074d0e8030b1ac4044c4d4eb67940fdc5205739a8ca8cd922736b32b8d1bc5c";
    public const string LoaderFile = "Promod.Client.dll";
    public const string Summary = "loader attach, login menu, leave battle, kick, battle HUD input guard, any nation's flag, aim reports";

    private static string Managed(string game)
    {
        var managed = Path.Combine(game, "Client_Data", "Managed");
        if (!File.Exists(Path.Combine(managed, "Assembly-CSharp.dll")))
        {
            throw new InvalidOperationException($"{game} is not a Naval Action folder (no Client_Data/Managed/Assembly-CSharp.dll)");
        }
        return managed;
    }

    public static string Patch(string game, string loaderPath, bool allowUnknown = false)
    {
        var managed = Managed(game);
        var target = Path.Combine(managed, "Assembly-CSharp.dll");
        var pristine = Path.Combine(managed, "Assembly-CSharp.pristine.dll");
        if (!File.Exists(pristine))
        {
            if (Sha256(target) != KnownAssemblySha256 && !allowUnknown)
            {
                throw new InvalidOperationException("Assembly-CSharp.dll is not the known Steam build and there is no " +
                                                    "Assembly-CSharp.pristine.dll; verify the game files in Steam first");
            }
            File.Copy(target, pristine);
        }
        var hash = Sha256(pristine);
        if (hash != KnownAssemblySha256 && !allowUnknown)
        {
            throw new InvalidOperationException($"Assembly-CSharp.pristine.dll has SHA-256 {hash}, not the known Steam build");
        }

        var installedLoader = Path.Combine(managed, LoaderFile);
        File.Copy(loaderPath, installedLoader, overwrite: true);

        var resolver = new DefaultAssemblyResolver();
        resolver.AddSearchDirectory(managed);
        int stubs;
        using (var loader = AssemblyDefinition.ReadAssembly(installedLoader, new ReaderParameters { AssemblyResolver = resolver }))
        using (var assembly = AssemblyDefinition.ReadAssembly(pristine, new ReaderParameters { AssemblyResolver = resolver }))
        {
            var module = assembly.MainModule;
            stubs = PhoneHomePatches.Apply(module);
            PromodPatches.Apply(module, loader.MainModule);
            var temporary = target + ".promod-tmp";
            assembly.Write(temporary);
            File.Move(temporary, target, overwrite: true);
        }
        var done = $"patched {target}\n  phone-home: {stubs} methods stubbed\n  Promod: {Summary}";
        // A build Promod does not know: what of the game the loader uses and this build lacks.
        return hash == KnownAssemblySha256 ? done : done + "\n  " + LoaderReferences.Report(LoaderReferences.Missing(installedLoader, managed));
    }

    public static string Restore(string game)
    {
        var managed = Managed(game);
        var pristine = Path.Combine(managed, "Assembly-CSharp.pristine.dll");
        if (!File.Exists(pristine))
        {
            return "nothing to restore: no Assembly-CSharp.pristine.dll";
        }
        File.Copy(pristine, Path.Combine(managed, "Assembly-CSharp.dll"), overwrite: true);
        File.Delete(Path.Combine(managed, LoaderFile));
        return "restored the shipped Assembly-CSharp.dll";
    }

    public static string Sha256(string path)
    {
        using var stream = File.OpenRead(path);
        return Convert.ToHexString(SHA256.HashData(stream)).ToLowerInvariant();
    }
}
