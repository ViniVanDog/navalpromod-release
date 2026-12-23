using System;
using System.Linq;
using System.Reflection;
using Matrix;
using Naval.Chat;
using NavalAction.Client.Battle;
using NavalAction.Common.Battle.Message;
using UnityEngine;

namespace Promod.Client
{
    // The battle's chat, in the game's own window. That window takes its battle
    // size, place and channel only once logged in to the open world's chat
    // server, which Promod has none of. So the one channel it needs is made
    // here, fed by the battle server, and the window told it is in a battle.
    // No login is pretended: mail, friends and clan stay asleep.
    // Enter opens it and sends, Esc closes (the game's); Tab changes between team and all.
    internal sealed class PromodBattleChat : MonoBehaviour
    {
        private const string Room = "Battle@na.net";          // the game's name for it: ChatControl looks for this one
        private const string RoomsKey = "userPrerences";      // (the game's spelling) the channels a player keeps open
        private const BindingFlags Hidden = BindingFlags.Instance | BindingFlags.NonPublic;

        private ClientBattleChatManager server;
        private PrivateChannel channel;
        private ChatControl window;
        private ChatDestinationElement label;
        private bool all, failed;
        private bool hadRooms;
        private string rooms;

        internal static PromodBattleChat Attach(GameObject host)
        {
            JabberManagerClient.IsChatForceHidden = true;     // shown from here, once it is set up
            return host.AddComponent<PromodBattleChat>();
        }

        internal Func<string> PlayerName = () => "";
        internal Func<bool> Covered = () => false;   // the lobby panel is open over the battle
        internal bool Shown { get { return window != null && window.gameObject.activeInHierarchy; } }
        internal bool Typing { get { return Shown && window.chatInput.isSelected; } }
        internal ChatControl Window { get { return window; } }
        // The lines in the window as it draws them.
        internal string Drawn { get { return !Shown ? "" : string.Join("\n", window.GetComponentsInChildren<ChatJMessage>().Select(m => m.content.text).ToArray()); } }

        private void Awake() { hadRooms = PlayerPrefs.HasKey(RoomsKey); rooms = PlayerPrefs.GetString(RoomsKey); }

        private void Update()
        {
            ClientBattleChatManager now = PromodClient.InBattle() && BattleClient.Instance != null ? BattleClient.Instance.GetClientBattleChatManager() : null;
            if (!ReferenceEquals(now, server)) Follow(now);
            // Gone with the battle's scene: what it wrote over on the way out.
            if (!ReferenceEquals(window, null) && window == null) { window = null; KeepRooms(); }
            JabberManagerClient client = JabberManagerClient.Instance;
            GUIManager gui = GUIManager.Instance;
            if (server == null || failed || client == null || gui == null) return;
            bool show = ScreenManager.Instance != null && ScreenManager.Instance.CurrentState == ScreenManager.EState.INGAME_HUD
                        && IngameHUDProvider.Instance != null && IngameHUDProvider.Instance.ShowHUD && !LoadingScreen.IsActive && !gui.IsActiveMenu && !Covered();
            if (show && (window == null || !gui.IsActiveChat))
            {
                try { Show(client); }
                catch (Exception error) { failed = true; gui.HideChat(); Log.Info("battle chat: " + error); }
            }
            else if (!show && gui.IsActiveChat) Hide(gui);
        }

        // After the game's own input box, which knows only the team.
        private void LateUpdate()
        {
            if (!Shown || failed) return;
            if (Input.GetKeyUp(KeyCode.Tab) && window.chatInput.isSelected) all = !all;
            Destination();
        }

        private void OnApplicationQuit()
        {
            // Closed now and not after us, so that the player's channels can be put back.
            if (window != null) DestroyImmediate(window.gameObject);
            KeepRooms();
        }

        private void Follow(ClientBattleChatManager next)
        {
            if (!ReferenceEquals(server, null)) server.OnMessage -= Received;
            server = next; channel = null; all = false; failed = false;
            if (window != null && GUIManager.Instance != null) { Hide(GUIManager.Instance); GUIManager.Instance.DestroyChatObject(); }
            if (next != null) next.OnMessage += Received;
        }

        // The battle's channel, and what the window reads of the login it never had.
        private PrivateChannel Channel(JabberManagerClient client)
        {
            if (channel != null) return channel;
            client.UserName = PlayerName();
            client.userJid = new Jid("promod@na.net");
            client.role = eChatRole.USER; client.readOnly = false;
            client.gameState = eGameState.INSTANCE;
            MUCRoomsManager made = new MUCRoomsManager(null, "na.net", null, client.userJid, eChatRole.USER);
            Find(typeof(JabberManagerClient), HiddenMembers.ChatRooms).SetValue(client, made);
            PrivateChannel battle = made.CreatePrivateChannel(Room, 99, true);
            battle.InputMode = eChatInputMode.BATTLE;
            battle.OnSendMessage += Send;
            return channel = battle;
        }

        private void Show(JabberManagerClient client)
        {
            PrivateChannel battle = Channel(client);
            client.ShowGUI();
            if (window != null) return;
            ChatControl made = ChatControl.Instance;
            if (made == null) throw new InvalidOperationException("the game's chat window did not open");
            window = made;
            // The battle's size, place and look, then its one tab: the order the game has.
            Call(made, HiddenMembers.ChatSceneChanged);
            Call(made, HiddenMembers.ChatCreateTab, battle);
            ChatChannelControl tab = made.currentChannelControl;
            tab.closeButton.gameObject.SetActive(false);
            if (BlinkGenerator.Instance != null) tab.Init(battle);
            made.SelectByJid(Room, tab);
            // A name opens the open world's menu (mail, friends, clan): not here.
            foreach (ChatSenderElement name in made.GetComponentsInChildren<ChatSenderElement>(true)) name.enabled = false;
            label = made.chatInput.GetComponentInChildren<ChatDestinationElement>(true);
            Destination();
        }

        private void Hide(GUIManager gui)
        {
            if (window != null && window.chatInput.isSelected) window.chatInput.Clean();
            gui.HideChat();
            // The box no longer runs, so it cannot let go of the ship's keys itself.
            lock (cInput.LockingList) if (cInput.LockingList.ContainsKey("chatInput")) cInput.LockingList["chatInput"] = false;
            ChatControl.isFocused = ChatControl.isScroll = false;
        }

        private static FieldInfo destinationField;

        private void Destination()
        {
            // Looked up once: this runs every frame of a battle.
            FieldInfo field = destinationField ?? (destinationField = Find(typeof(ChatInput), HiddenMembers.ChatDestination));
            GameChat.MessageType wanted = all ? GameChat.MessageType.ALL : GameChat.MessageType.TEAM;
            if (window.chatInput.MessageDestination != wanted) field.SetValue(window.chatInput, wanted);
            string text = all ? Lang.T("chat.all") : Lang.T("chat.team");
            if (label != null && label.destination.text != text) label.destination.text = text;
        }

        private void Received(string name, string text, MessageAction kind, eChatRole role)
        {
            // The game's option against talk from the other side.
            if (kind == MessageAction.ALL_CHAT && GameOptions.instance != null
                && !GameOptions.instance.GetBool(GameOptions.eGenericOptions.BlockNationCommunication, true, true)) return;
            text = BrowserRules.ChatShown(text);
            if (text.Length == 0 || JabberManagerClient.Instance == null) return;
            BattleChat.MessageType type = kind == MessageAction.TEAM_CHAT ? BattleChat.MessageType.TEAM : kind == MessageAction.SYSTEM_CHAT ? BattleChat.MessageType.SYSTEM : BattleChat.MessageType.ALL;
            JabberMessage line = new JabberMessage("", text, type, role, "");
            // Set as it is: the game's own way there and back loses an underscore.
            line.name = kind == MessageAction.SYSTEM_CHAT ? Lang.T("chat.server") : BrowserRules.ChatShown(name);
            Channel(JabberManagerClient.Instance).ReceiveMessage(line);
        }

        private void Send(string text, GameChat.MessageType type)
        {
            text = BrowserRules.ChatText(text);
            // It is shown when the server sends it back, as everyone else sees it.
            if (text.Length > 0 && server != null) server.SendChatMessage(text, type, PlayerName(), eChatRole.USER);
        }

        // The window saves its open channels as it closes, over the player's own from the open
        // world: the same setting as in their normal game.
        private void KeepRooms()
        {
            if (PlayerPrefs.HasKey(RoomsKey) == hadRooms && PlayerPrefs.GetString(RoomsKey) == rooms) return;
            if (hadRooms) PlayerPrefs.SetString(RoomsKey, rooms); else PlayerPrefs.DeleteKey(RoomsKey);
        }

        private static FieldInfo Find(Type type, string member)
        {
            FieldInfo field = type.GetField(HiddenMembers.Name(member), Hidden);
            if (field == null) throw new MissingFieldException(type.Name, HiddenMembers.Name(member));
            return field;
        }
        private static void Call(object target, string member, params object[] given)
        {
            MethodInfo method = target.GetType().GetMethod(HiddenMembers.Name(member), Hidden);
            if (method == null) throw new MissingMethodException(target.GetType().Name, HiddenMembers.Name(member));
            method.Invoke(target, given);
        }

        // What Enter, Tab and Esc do, for the demonstration.
        internal void Open() { if (Shown) window.chatInput.ResetInput(); }
        internal void Switch() { all = !all; }
        internal void Submit(string text) { if (Shown) window.SendChatMessageWithCheckSum(text); }
        internal void Close() { if (Shown) window.chatInput.Clean(); }
    }
}
