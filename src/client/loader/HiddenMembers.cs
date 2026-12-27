namespace Promod.Client
{
    // The game's private members the loader reaches by name, as "Type::member".
    // The compiler does not check these, so `promod-patcher --check-loader`
    // and an install on an unknown build look each one up in the game's
    // assemblies (patcher/LoaderReferences.cs reads this class). A new one
    // goes here, never as a name of its own where it is used.
    internal static class HiddenMembers
    {
        internal const string PlayerName = "NavalAction.Client.Battle.Bootstrap.ClientApplicationStateManager::currentPlayerName";
        internal const string Permissions = "NavalAction.Client.Battle.Bootstrap.ClientApplicationStateManager::currentPermissionStrings";
        internal const string IsAdmin = "NavalAction.Client.Battle.Bootstrap.ClientApplicationStateManager::isAdmin";
        internal const string ConnectionLost = "NavalAction.Client.Battle.BattleClient::bShowDisconnectedMessage";
        internal const string Dispatcher = "NavalAction.Client.Battle.Network.RakNetClientConnectionManager::dispatcher";
        internal const string WaterTime = "NavalAction.Client.Battle.Manager.ClientEnvironmentManager::syncedWaterTime";
        internal const string InputSide = "ClientShipInput::currentSide";
        internal const string InputDecks = "ClientShipInput::firingDecksMask";
        internal const string InputSail = "ClientShipInput::sailState";
        internal const string InputCrosshair = "ClientShipInput::canDrawCrosshair";
        internal const string InputUp = "ClientShipInput::fireZoneTargetVerticalAngle";
        internal const string InputUpScaled = "ClientShipInput::fireZoneTargetScaledVerticalAngle";
        internal const string InputAcross = "ClientShipInput::fireZoneTargetScaledHorizontalAngle";
        internal const string InputAngles = "ClientShipInput::UpdateCannonsAngles";
        internal const string ArcShown = "NavalAction.Client.Battle.Ship.ClientFireZone::prevVisState";
        internal const string ArcSpread = "NavalAction.Common.Battle.Ship.FireZone::horizontalCannonDispersionModifier";
        internal const string CameraFrustum = "NavalAction.Client.Battle.CameraShipSystem.CameraManager::mainCameraFrustum";
        internal const string ChatRooms = "JabberManagerClient::mucRoomManager";
        internal const string ChatSceneChanged = "ChatControl::OnSceneChanged";
        internal const string ChatCreateTab = "ChatControl::CreatePrivateChannelTab";
        internal const string ChatDestination = "ChatInput::messageDestination";

        // The member's own name, for GetField and GetMethod.
        internal static string Name(string member) { return member.Substring(member.IndexOf("::") + 2); }
    }
}
