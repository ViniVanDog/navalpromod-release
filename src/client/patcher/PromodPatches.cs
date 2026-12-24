using Mono.Cecil;
using Mono.Cecil.Cil;
using Mono.Cecil.Rocks;

namespace Promod.Patcher;

// Routes the client's backend paths to the Promod loader (Promod.Client.dll,
// PromodClient). Each patch names the stock method it changes and fails if
// that method is not shaped as expected, so a different build is refused
// instead of half-patched.
internal static class PromodPatches
{
    private const string LoaderType = "Promod.Client.PromodClient";

    public static void Apply(ModuleDefinition module, ModuleDefinition loader)
    {
        var client = loader.GetType(LoaderType) ?? throw new InvalidOperationException($"{LoaderType} not found in the loader");
        MethodReference Hook(string name, int parameters) => module.ImportReference(
            client.Methods.SingleOrDefault(m => m.Name == name && m.IsStatic && m.Parameters.Count == parameters)
            ?? throw new InvalidOperationException($"{LoaderType}.{name}/{parameters} not found"));

        AttachAtStart(module, Hook("Attach", 0));
        TakeOverLogin(module, Hook("OnLoginScreen", 1));
        RouteLeaveBattle(module, BoolHook(client, module, "LeaveBattle", 0));
        RouteKickMe(module, BoolHook(client, module, "Kicked", 1));
        AnyNationFlag(module, Hook("FindFlagData", 2));
        NoBroadsideCloud(module);

        var panel = loader.GetType("Promod.Client.PromodPanel") ?? throw new InvalidOperationException("Promod.Client.PromodPanel not found in the loader");
        GuardHudInput(module, module.ImportReference(
            panel.Methods.SingleOrDefault(m => m.Name == "HandleBattlePanelInput" && m.IsStatic && !m.HasParameters
                && m.ReturnType.FullName == "System.Boolean")
            ?? throw new InvalidOperationException("PromodPanel.HandleBattlePanelInput() not found")));
    }

    private static MethodReference BoolHook(TypeDefinition client, ModuleDefinition module, string name, int parameters) =>
        module.ImportReference(client.Methods.SingleOrDefault(m => m.Name == name && m.IsStatic
            && m.Parameters.Count == parameters && m.ReturnType.FullName == "System.Boolean")
            ?? throw new InvalidOperationException($"{LoaderType}.{name}/{parameters} returning bool not found"));

    // FlagController.LoadDLCFlag(nation, id) looks the flag up for the team's
    // nation only; through the loader, an id of 1000 or more names any
    // nation's flag (nation*1000 + id).
    private static void AnyNationFlag(ModuleDefinition module, MethodReference find)
    {
        var load = RequireMethod(RequireType(module, "NavalAction.Client.Battle.Ship.FlagController"), "LoadDLCFlag", 2);
        var calls = load.Body.Instructions.Where(i => i.OpCode == OpCodes.Call && i.Operand is MethodReference m
            && m.Name == "FindFlagData" && m.DeclaringType.Name == "FlagsData" && m.Parameters.Count == 2).ToList();
        if (calls.Count != 2)
            throw new InvalidOperationException($"FlagController.LoadDLCFlag: expected two FlagsData.FindFlagData calls, found {calls.Count}");
        foreach (var call in calls) call.Operand = find;
    }

    // IngameHUDInputHandler(UUI).Update(): while the lobby panel is open in
    // battle (F8) it owns the mouse; the HUD must not lock the cursor or
    // move the camera until it closes.
    private static void GuardHudInput(ModuleDefinition module, MethodReference handle)
    {
        foreach (var name in new[] { "IngameHUDInputHandler", "IngameHUDInputHandlerUUI" })
        {
            var update = RequireMethod(RequireType(module, name), "Update", 0);
            update.Body.SimplifyMacros();
            var il = update.Body.GetILProcessor();
            var first = update.Body.Instructions[0];
            il.InsertBefore(first, il.Create(OpCodes.Call, handle));
            il.InsertBefore(first, il.Create(OpCodes.Brfalse, first));
            il.InsertBefore(first, il.Create(OpCodes.Ret));
            update.Body.OptimizeMacros();
        }
    }

    // ClientApplicationStateManager.Start(): the loader attaches first.
    private static void AttachAtStart(ModuleDefinition module, MethodReference attach)
    {
        var start = RequireMethod(RequireType(module, "NavalAction.Client.Battle.Bootstrap.ClientApplicationStateManager"), "Start", 0);
        var il = start.Body.GetILProcessor();
        il.InsertBefore(start.Body.Instructions[0], il.Create(OpCodes.Call, attach));
    }

    // LoginUUI.Start(): everything up to the shard list runs as shipped
    // (DesignDB, language, the bug reporter stub). The rest of Start, the
    // shard list and the Steam login, is taken out: Start hands the screen to
    // the loader's server browser instead.
    private static void TakeOverLogin(ModuleDefinition module, MethodReference onLoginScreen)
    {
        var login = RequireType(module, "LoginUUI");
        var start = RequireMethod(login, "Start", 0);
        var body = start.Body;
        var calls = body.Instructions.Where(i => i.OpCode == OpCodes.Call
            && i.Operand is MethodReference m && m.Name == "SwitchToShardSelectionState" && m.DeclaringType.Name == "LoginUUI").ToList();
        if (calls.Count != 1)
        {
            throw new InvalidOperationException($"LoginUUI.Start: expected one SwitchToShardSelectionState call, found {calls.Count}");
        }
        var split = calls[0].Previous;
        if (split?.OpCode != OpCodes.Ldarg_0)
        {
            throw new InvalidOperationException("LoginUUI.Start: SwitchToShardSelectionState is not called on this");
        }
        body.SimplifyMacros();
        var all = body.Instructions.ToList();
        var at = all.IndexOf(split);
        var head = all.Take(at).ToHashSet();
        var tail = all.Skip(at).ToList();
        // The tail must stand alone: no jumps across the split, no locals, no
        // exception blocks, and it must end the method.
        static IEnumerable<Instruction> Targets(Instruction i) => i.Operand switch
        {
            Instruction t => new[] { t },
            Instruction[] ts => ts,
            _ => Array.Empty<Instruction>(),
        };
        if (head.Any(i => Targets(i).Any(t => !head.Contains(t))) || tail.Any(i => Targets(i).Any(head.Contains)))
            throw new InvalidOperationException("LoginUUI.Start: a branch crosses the shard-list split");
        if (tail.Any(i => i.Operand is VariableDefinition || i.OpCode.Code is Code.Ldloc or Code.Stloc or Code.Ldloca))
            throw new InvalidOperationException("LoginUUI.Start: the shard-list tail uses locals");
        if (body.HasExceptionHandlers)
            throw new InvalidOperationException("LoginUUI.Start: unexpected exception handlers");
        if (tail[^1].OpCode != OpCodes.Ret)
            throw new InvalidOperationException("LoginUUI.Start: the shard-list tail does not end the method");

        foreach (var instruction in tail) body.Instructions.Remove(instruction);
        var il = body.GetILProcessor();
        il.Append(il.Create(OpCodes.Ldarg_0));
        il.Append(il.Create(OpCodes.Call, onLoginScreen));
        il.Append(il.Create(OpCodes.Ret));
        body.OptimizeMacros();
    }

    // BackendBattleAdapter.DoLeaveBattle(handler): Leave, the end screen and
    // the lost-connection fallback all end here. Promod has no backend to tell:
    // the loader takes over (returns true).
    private static void RouteLeaveBattle(ModuleDefinition module, MethodReference leave)
    {
        var method = RequireMethod(RequireType(module, "Assets.Scripts.Common.Backend.BackendBattleAdapter"), "DoLeaveBattle", 1);
        Prepend(method, il => new[] { il.Create(OpCodes.Call, leave) });
    }

    // BackendMonitorAdapter.KickMe(reason, technicalInfo): the client's own
    // "corrupted data" kick asks the backend to drop it; the loader goes back
    // to the menu instead.
    private static void RouteKickMe(ModuleDefinition module, MethodReference kicked)
    {
        var method = RequireMethod(RequireType(module, "Assets.Scripts.Common.Backend.BackendMonitorAdapter"), "KickMe", 2);
        Prepend(method, il => new[] { il.Create(OpCodes.Ldarg_1), il.Create(OpCodes.Call, kicked) });
    }

    // ShipFiringSmoke.Spawn(mortar, localShip, share of guns fired): the big
    // cloud left after a whole broadside, up to 45 s, one on top of another.
    // None for anyone: it hides ships and costs frames. Each gun keeps its
    // own flash and puff of smoke (CannonShots).
    private static void NoBroadsideCloud(ModuleDefinition module)
    {
        var method = RequireMethod(RequireType(module, "ShipFiringSmoke"), "Spawn", 3);
        if (method.ReturnType.MetadataType != MetadataType.Void)
            throw new InvalidOperationException($"{method.FullName}: expected a void method");
        method.Body = new MethodBody(method);
        method.Body.GetILProcessor().Append(Instruction.Create(OpCodes.Ret));
    }

    // if (hook(...)) return;  before the stock body (void methods only).
    private static void Prepend(MethodDefinition method, Func<ILProcessor, Instruction[]> hook)
    {
        if (method.ReturnType.MetadataType != MetadataType.Void)
            throw new InvalidOperationException($"{method.FullName}: expected a void method");
        method.Body.SimplifyMacros();
        var il = method.Body.GetILProcessor();
        var first = method.Body.Instructions[0];
        foreach (var instruction in hook(il)) il.InsertBefore(first, instruction);
        il.InsertBefore(first, il.Create(OpCodes.Brfalse, first));
        il.InsertBefore(first, il.Create(OpCodes.Ret));
        method.Body.OptimizeMacros();
    }

    private static TypeDefinition RequireType(ModuleDefinition module, string fullName) =>
        module.GetType(fullName) ?? throw new InvalidOperationException($"type not found: {fullName}");

    private static MethodDefinition RequireMethod(TypeDefinition type, string name, int parameterCount) =>
        type.Methods.SingleOrDefault(method => method.Name == name && method.Parameters.Count == parameterCount && method.HasBody)
        ?? throw new InvalidOperationException($"method not found: {type.FullName}.{name}/{parameterCount}");
}
