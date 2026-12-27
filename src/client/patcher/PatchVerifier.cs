using Mono.Cecil;
using Mono.Cecil.Cil;

namespace Promod.Patcher;

// promod-patcher --game <folder> --verify: reads the patched
// Assembly-CSharp.dll back and checks every change PromodPatches and
// PhoneHomePatches make, in the shape they make it, and that each hook
// resolves to a method of the installed loader. One line per check; any
// failure names the hook. Used by client/tests/patcher.sh.
internal static class PatchVerifier
{
    private const string Client = "Promod.Client.PromodClient";
    private const string Aim = "Promod.Client.GunAim";
    private const string Demos = "Promod.Client.DemoHooks";
    private const string Panel = "Promod.Client.PromodPanel";

    public static (string Report, bool Ok) Verify(string game)
    {
        var managed = Path.Combine(game, "Client_Data", "Managed");
        var resolver = new DefaultAssemblyResolver();
        resolver.AddSearchDirectory(managed);
        var parameters = new ReaderParameters { AssemblyResolver = resolver };
        using var assembly = AssemblyDefinition.ReadAssembly(Path.Combine(managed, "Assembly-CSharp.dll"), parameters);
        var module = assembly.MainModule;
        var lines = new List<string>();
        var ok = true;
        void Check(string what, Func<string?> test)
        {
            string? problem;
            try { problem = test(); }
            catch (Exception error) { problem = error.Message; }
            lines.Add((problem is null ? "ok    " : "FAIL  ") + what + (problem is null ? "" : ": " + problem));
            ok &= problem is null;
        }

        Check("loader attaches at start (ClientApplicationStateManager.Start)", () =>
            FirstCall(Method(module, "NavalAction.Client.Battle.Bootstrap.ClientApplicationStateManager", "Start", 0), Client, "Attach"));
        Check("login screen goes to the Promod menu (LoginUUI.Start)", () =>
        {
            var login = Type(module, "LoginUUI");
            var start = Method(login, "Start", 0);
            if (!Calls(start, Client, "OnLoginScreen")) return "no call to PromodClient.OnLoginScreen";
            if (login.Methods.Any(m => m.Name == "PromodStockLogin")) return "the shard login is still reachable (PromodStockLogin)";
            return Calls(start, "LoginUUI", "SwitchToShardSelectionState") || Calls(start, "LoginUUI", "StartSteamLogin")
                ? "Start still opens the shard list or the Steam login" : null;
        });
        Check("leave battle goes to the loader (BackendBattleAdapter.DoLeaveBattle)", () =>
            Guard(Method(module, "Assets.Scripts.Common.Backend.BackendBattleAdapter", "DoLeaveBattle", 1), Client, "LeaveBattle", 0));
        Check("kick goes to the loader (BackendMonitorAdapter.KickMe)", () =>
            Guard(Method(module, "Assets.Scripts.Common.Backend.BackendMonitorAdapter", "KickMe", 2), Client, "Kicked", 1));
        Check("any nation's flag (FlagController.LoadDLCFlag)", () =>
        {
            var load = Method(module, "NavalAction.Client.Battle.Ship.FlagController", "LoadDLCFlag", 2);
            var ours = load.Body.Instructions.Count(i => IsCall(i, Client, "FindFlagData"));
            var stock = load.Body.Instructions.Count(i => IsCall(i, "FlagsData", "FindFlagData"));
            return ours == 2 && stock == 0 ? null : $"{ours} loader and {stock} stock FindFlagData calls (want 2 and 0)";
        });
        foreach (var hud in new[] { "IngameHUDInputHandler", "IngameHUDInputHandlerUUI" })
            Check($"battle HUD input waits for the Promod panel ({hud}.Update)", () =>
                Guard(Method(module, hud, "Update", 0), Panel, "HandleBattlePanelInput", 0));
        Check("no lingering cloud after a broadside (ShipFiringSmoke.Spawn)", () =>
        {
            var body = Method(module, "ShipFiringSmoke", "Spawn", 3).Body.Instructions;
            return body.Count == 1 && body[0].OpCode.Code == Code.Ret ? null : "the cloud is still made";
        });
        Check("helm messages report the aim (ClientShipController.SendInputContent, ClientShipInput.UpdateInput)", () =>
        {
            var send = Method(module, "NavalAction.Client.Battle.Ship.ClientShipController", "SendInputContent", 4).Body.Instructions.ToList();
            var report = send.FindIndex(i => IsCall(i, Aim, "Report"));
            var pack = send.FindIndex(i => IsCall(i, Aim, "Pack"));
            if (report < 0 || pack < report || send.Any(i => i.Operand is MethodReference m && m.Name == "PackContent")) return "no report before the message is packed";
            var shot = Method(module, "NavalAction.Client.Battle.Manager.ClientShipsManager", "SendEventImpl", 1).Body.Instructions;
            if (shot[0].OpCode.Code != Code.Ldarg_1 || !IsCall(shot[1], Aim, "Event")) return "SendEventImpl does not begin with GunAim.Event(event)";
            var keys = Method(module, "ClientShipInput", "MakeForceFire", 1).Body.Instructions;
            if (keys[0].OpCode.Code != Code.Ldarg_1 || !IsCall(keys[1], Aim, "Broadside")) return "MakeForceFire does not begin with GunAim.Broadside(side)";
            if (keys.Where((i, at) => i.OpCode.Code == Code.Ret && !IsCall(keys[at - 1], Aim, "BroadsideDone")).Any()) return "MakeForceFire returns without GunAim.BroadsideDone()";
            var update = Method(module, "ClientShipInput", "UpdateInput", 0).Body.Instructions;
            return IsCall(update[^2], Aim, "AfterInput") && update.Count(i => i.OpCode.Code == Code.Ret) == 2   // and the demo's, at its start
                ? null : "UpdateInput does not end with GunAim.AfterInput";
        });
        Check("demos see every battle message, and playing one connects nowhere and steers in the player's place (BattleDispatcher.Deliver, RakNetClientConnectionManager)", () =>
        {
            const string connection = "NavalAction.Client.Battle.Network.RakNetClientConnectionManager";
            var deliver = Method(module, "NavalAction.Common.Battle.BattleDispatcher", "Deliver", 1).Body.Instructions;
            var send = Method(module, connection, "SendData", 2).Body.Instructions;
            if (deliver[0].OpCode.Code != Code.Ldarg_1 || !IsCall(deliver[1], Demos, "Received")) return "Deliver does not begin with DemoHooks.Received(message)";
            if (send[0].OpCode.Code != Code.Ldarg_1 || !IsCall(send[1], Demos, "Sent")) return "SendData does not begin with DemoHooks.Sent(message)";
            var input = Guard(Method(module, "ClientShipInput", "UpdateInput", 0), Demos, "Watching", 1);
            if (input != null) return input;
            return Guard(Method(module, connection, "Connect", 2), Demos, "Connecting", 0);
        });
        Check("phone-home methods stubbed (bug reporter, Jira, DxDiag, Google import)", () =>
        {
            var kept = new HashSet<string> { ".ctor", ".cctor", "Start", "get_Instance", "OnDestroy", "DetermineIfIsNotReportedError" };
            var stubbed = Type(module, "UnityBugReporter").Methods.Where(m => m.HasBody && !kept.Contains(m.Name))
                .Concat(Type(module, "UnityBugReporterGUI").Methods.Where(m => m.HasBody && !m.IsConstructor))
                .Concat(new[]
                {
                    Method(module, "BugReporter.BugReporterShared.JiraManager", "SendReport", 1),
                    Method(module, "BugReporter.BugReporterShared.JiraManager", "CreateIssue", 5),
                    Method(module, "DxDiag", "GetDxDiag", 1),
                    Method(module, "I2.Loc.LanguageSource", "Import_Google", 2),
                }).ToList();
            var live = stubbed.Where(m => m.Body.Instructions.Any(i =>
                i.OpCode.Code is Code.Call or Code.Callvirt or Code.Newobj)).Select(m => m.DeclaringType.Name + "." + m.Name).ToList();
            return live.Count == 0 ? null : "still calling out: " + string.Join(", ", live);
        });
        Check("every hook resolves to the installed loader", () =>
        {
            var hooks = module.Types.SelectMany(AllTypes).SelectMany(t => t.Methods).Where(m => m.HasBody)
                .SelectMany(m => m.Body.Instructions).Select(i => i.Operand).OfType<MethodReference>()
                .Where(r => r.DeclaringType.Namespace == "Promod.Client").Distinct().ToList();
            if (hooks.Count == 0) return "no call into Promod.Client at all";
            var missing = hooks.Where(r => r.Resolve() is null).Select(r => r.FullName).ToList();
            return missing.Count == 0 ? null : "not in the loader: " + string.Join(", ", missing);
        });
        return (string.Join("\n", lines), ok);
    }

    private static IEnumerable<TypeDefinition> AllTypes(TypeDefinition type) =>
        new[] { type }.Concat(type.NestedTypes.SelectMany(AllTypes));

    private static TypeDefinition Type(ModuleDefinition module, string name) =>
        module.GetType(name) ?? throw new InvalidOperationException($"type not found: {name}");

    private static MethodDefinition Method(ModuleDefinition module, string type, string name, int parameters) =>
        Method(Type(module, type), name, parameters);

    private static MethodDefinition Method(TypeDefinition type, string name, int parameters) =>
        type.Methods.SingleOrDefault(m => m.Name == name && m.Parameters.Count == parameters && m.HasBody)
        ?? throw new InvalidOperationException($"method not found: {type.FullName}.{name}/{parameters}");

    private static bool IsCall(Instruction instruction, string type, string name) =>
        instruction.OpCode.Code is Code.Call or Code.Callvirt && instruction.Operand is MethodReference m
        && m.Name == name && (m.DeclaringType.FullName == type || m.DeclaringType.Name == type);

    private static bool Calls(MethodDefinition method, string type, string name) =>
        method.Body.Instructions.Any(i => IsCall(i, type, name));

    // The method's first instruction calls the hook.
    private static string? FirstCall(MethodDefinition method, string type, string name) =>
        IsCall(method.Body.Instructions[0], type, name) ? null : $"first instruction is {method.Body.Instructions[0]}, not {type}.{name}";

    // "if (hook(args)) return;" before the stock body: the argument loads,
    // the call, then a branch-if-false over a ret.
    private static string? Guard(MethodDefinition method, string type, string name, int arguments)
    {
        var body = method.Body.Instructions;
        if (body.Count < arguments + 3) return "body too short for the guard";
        if (!IsCall(body[arguments], type, name)) return $"instruction {arguments} is {body[arguments]}, not {type}.{name}";
        var branch = body[arguments + 1];
        if (branch.OpCode.Code is not (Code.Brfalse or Code.Brfalse_S)) return $"no branch after the hook: {branch}";
        if (body[arguments + 2].OpCode.Code != Code.Ret) return $"no return after the hook: {body[arguments + 2]}";
        return branch.Operand == body[arguments + 3] ? null : "the branch does not skip to the stock body";
    }
}
