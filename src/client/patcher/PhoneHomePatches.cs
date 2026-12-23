using Mono.Cecil;
using Mono.Cecil.Cil;

namespace Promod.Patcher;

// Always applied. Disables the stock client's external reporting and live
// localization requests while keeping the objects the game expects.
//
// - UnityBugReporter remains alive because the login screens use its Instance
//   without a null check. Its reporting methods return default values.
// - UnityBugReporterGUI, JiraManager.SendReport/CreateIssue and
//   DxDiag.GetDxDiag cannot create or attach reports.
// - I2.Loc.LanguageSource.Import_Google cannot fetch translations remotely.
internal static class PhoneHomePatches
{
    private static readonly HashSet<string> KeptReporterMethods = new(StringComparer.Ordinal)
    {
        ".ctor", ".cctor",
        "Start",                         // sets Instance and DontDestroyOnLoad; no I/O
        "get_Instance",
        "OnDestroy",                     // clears Instance; reporter is null so nothing else runs
        "DetermineIfIsNotReportedError", // pure string check
    };

    public static int Apply(ModuleDefinition module)
    {
        var count = 0;

        foreach (var method in RequireType(module, "UnityBugReporter").Methods
                     .Where(method => method.HasBody && !KeptReporterMethods.Contains(method.Name)))
        {
            ReturnDefault(method);
            count++;
        }
        foreach (var method in RequireType(module, "UnityBugReporterGUI").Methods
                     .Where(method => method.HasBody && !method.IsConstructor))
        {
            ReturnDefault(method);
            count++;
        }

        var jira = RequireType(module, "BugReporter.BugReporterShared.JiraManager");
        ReturnDefault(RequireMethod(jira, "SendReport", 1));
        ReturnDefault(RequireMethod(jira, "CreateIssue", 5));
        ReturnDefault(RequireMethod(RequireType(module, "DxDiag"), "GetDxDiag", 1));
        ReturnDefault(RequireMethod(RequireType(module, "I2.Loc.LanguageSource"), "Import_Google", 2));
        return count + 4;
    }

    // Replaces the body with "return default(T);". Methods with out/ref
    // parameters are refused: the callers would read an unassigned value.
    private static void ReturnDefault(MethodDefinition method)
    {
        if (method.Parameters.Any(parameter => parameter.ParameterType.IsByReference))
        {
            throw new InvalidOperationException($"refusing to stub {method.FullName}: it has by-ref parameters");
        }

        method.Body = new MethodBody(method);
        var il = method.Body.GetILProcessor();
        var returnType = method.ReturnType;
        if (returnType.MetadataType != MetadataType.Void)
        {
            if (returnType.IsValueType || returnType.IsGenericParameter)
            {
                var result = new VariableDefinition(returnType);
                method.Body.Variables.Add(result);
                method.Body.InitLocals = true;
                il.Append(il.Create(OpCodes.Ldloca_S, result));
                il.Append(il.Create(OpCodes.Initobj, returnType));
                il.Append(il.Create(OpCodes.Ldloc, result));
            }
            else
            {
                il.Append(il.Create(OpCodes.Ldnull));
            }
        }
        il.Append(il.Create(OpCodes.Ret));
    }

    private static TypeDefinition RequireType(ModuleDefinition module, string fullName) =>
        module.GetType(fullName) ?? throw new InvalidOperationException($"type not found: {fullName}");

    private static MethodDefinition RequireMethod(TypeDefinition type, string name, int parameterCount) =>
        type.Methods.SingleOrDefault(method => method.Name == name && method.Parameters.Count == parameterCount && method.HasBody)
        ?? throw new InvalidOperationException($"method not found: {type.FullName}.{name}/{parameterCount}");
}
