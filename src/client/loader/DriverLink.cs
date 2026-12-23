using System;
using System.IO;
using Newtonsoft.Json.Linq;
using UnityEngine;

namespace Promod.Client
{
    // Server links (navalpromod://host:port, JoinLink.cs). The link handler
    // leaves the address in NAPromod/join-link.txt; the game looks for it
    // once a second, takes it (the file is deleted), checks it again and
    // opens a dialog: nothing is asked of the server until the player says
    // Join. A server with a password gets a password box in the same dialog,
    // and a wrong password asks again. In a session the link waits behind a
    // "Leave and join" line; in a battle it waits until the battle is left.
    internal sealed partial class Driver
    {
        internal enum LinkStage { None, Confirm, Checking, Password, Joining, Failed }

        private string linkAddress;                 // "host:port", checked
        private LinkStage linkStage;
        private LinkStage linkShown;                // fixed at each frame's Layout event
        private string linkPassword = string.Empty;
        private string linkMessage;                 // why the last try did not join
        private string linkName;                    // the server's name, once asked
        private bool linkFocus;                     // the password box takes the keyboard once
        private float nextLinkLook;
        // The link's join, told how it went (Driver.SendJoin, JoinFailed).
        private Action<string, string> joinDone;

        private bool LinkOpen { get { return linkStage != LinkStage.None; } }

        private void WatchLinks()
        {
            LinkNotice();
            if (Time.unscaledTime < nextLinkLook) return;
            nextLinkLook = Time.unscaledTime + 1f;
            string path;
            try { path = Path.Combine(Log.Folder, JoinLink.PendingFile); }
            catch (Exception) { return; }
            if (!File.Exists(path)) return;
            string text = null;
            try
            {
                if (new FileInfo(path).Length <= JoinLink.MaxPendingBytes) text = File.ReadAllText(path);
                File.Delete(path);
            }
            catch (IOException) { return; }                  // the handler is still writing it: next second
            catch (UnauthorizedAccessException) { return; }
            string address = JoinLink.ReadPending(text, JoinLink.UnixNow());
            if (address == null)
            {
                Log.Info("server link ignored: " + JoinLink.PendingFile + " is not one the link handler wrote in the last "
                         + (JoinLink.PendingSeconds / 60) + " minutes");
                return;
            }
            // The open dialog keeps its server: a second link never changes the
            // address under the player's eyes (Cancel, then click the new one).
            if (LinkOpen || joining)
            {
                Log.Info("server link " + address + " ignored: " + (LinkOpen ? "another server link is open" : "a join is under way"));
                return;
            }
            Log.Info("server link: " + address + " (asking the player)");
            OpenLink(address);
        }

        private void OpenLink(string address)
        {
            linkAddress = address;
            linkStage = LinkStage.Confirm;
            linkPassword = string.Empty;
            linkMessage = null;
            linkName = null;
        }

        private void CloseLink()
        {
            linkAddress = null;
            linkStage = LinkStage.None;
            linkPassword = string.Empty;
            linkMessage = null;
            linkName = null;
        }

        // Join: the server's info, read now (it says whether a password is needed).
        private void AcceptLink()
        {
            if (token != null) return;   // still in a session: "Leave and join" first
            if (Profile.CleanName(profile.Name).Length == 0)
            {
                browser.Direct(linkAddress);
                OpenPage(BrowserPage.Captain);
                browserError = Lang.T("link.nickname_first", linkAddress);
                CloseLink();
                return;
            }
            string url = Http.ServerUrl(linkAddress, DefaultPort);
            if (url == null)
            {
                linkStage = LinkStage.Failed;
                linkMessage = Lang.T("browser.not_a_server_address", P(linkAddress));
                return;
            }
            string address = linkAddress;
            linkStage = LinkStage.Checking;
            linkMessage = null;
            Http.Get(url + "/promod/info", delegate(JObject body, string error, int status, float ms)
            {
                if (linkAddress != address || linkStage != LinkStage.Checking) return;   // closed meanwhile
                if (error != null)
                {
                    linkStage = LinkStage.Failed;
                    linkMessage = Lang.T("link.no_answer", error);
                    return;
                }
                profile.Tls.Learn(Rules.ServerUrl(address, DefaultPort), body["tlsPort"]);
                JObject info = ServerInfo.Clean(body);
                linkName = info != null ? info.Value<string>("name") : null;
                string why = info != null ? Version.Incompatible(info, GameFiles.Build) : null;
                if (why != null)
                {
                    linkStage = LinkStage.Failed;
                    linkMessage = why;
                    return;
                }
                if (info != null && info.Value<bool>("password") && linkPassword.Length == 0)
                {
                    linkStage = LinkStage.Password;
                    linkFocus = true;
                    return;
                }
                SendLinkJoin();
            });
        }

        private void SendLinkJoin()
        {
            if (joining)
            {
                linkStage = LinkStage.Failed;
                linkMessage = Lang.T("link.another_join");
                return;
            }
            string address = linkAddress;
            bool withPassword = linkPassword.Length > 0;
            linkStage = LinkStage.Joining;
            linkMessage = null;
            joinDone = delegate(string error, string code)
            {
                if (linkAddress != address) return;
                if (error == null) { CloseLink(); return; }
                browserError = string.Empty;   // the dialog says it
                Changed();
                linkPassword = string.Empty;
                if (code == "password")
                {
                    linkStage = LinkStage.Password;
                    linkFocus = true;
                    linkMessage = withPassword ? Lang.T("link.wrong_password")
                                               : Lang.T("link.needs_password");
                    return;
                }
                linkStage = LinkStage.Failed;
                linkMessage = error;
            };
            Join(address, linkPassword);
        }

        // -- drawing --------------------------------------------------------

        // The dialog's controls are those of the stage at
        // the Layout event (Driver.Draw calls this first).
        private void FixLinkStage()
        {
            if (Event.current.type == EventType.Layout) linkShown = linkStage;
        }

        private void LinkDialog()
        {
            if (linkShown == LinkStage.None) return;
            GUILayout.Label("<b><size=24>" + Lang.T("link.join_this_server") + "</size></b>", wrap);
            GUILayout.Space(6);
            GUILayout.Label((linkName != null ? "<b>" + P(linkName) + "</b>   " : string.Empty) + "<color=grey>" + P(linkAddress) + "</color>", wrap);
            GUILayout.Label(Lang.T("link.you_opened"), wrap);
            if (JoinLink.LocalNetwork(linkAddress))
                GUILayout.Label("<color=orange>" + Lang.T("link.local_address") + "</color>", wrap);
            if (!string.IsNullOrEmpty(linkMessage)) GUILayout.Label("<color=orange>" + P(linkMessage) + "</color>", wrap);
            GUILayout.FlexibleSpace();
            switch (linkShown)
            {
                case LinkStage.Confirm:
                    LinkButtons(Lang.T("browser.join"), true, AcceptLink);
                    break;
                case LinkStage.Checking:
                    GUILayout.Label(Lang.T("link.asking"), wrap);
                    LinkButtons(null, false, null);
                    break;
                case LinkStage.Password:
                    GUILayout.BeginHorizontal();
                    GUILayout.Label(Lang.T("link.server_password"), W(170));
                    GUI.SetNextControlName("promod-link-password");
                    bool enter = Event.current.type == EventType.KeyDown
                                 && (Event.current.keyCode == KeyCode.Return || Event.current.keyCode == KeyCode.KeypadEnter)
                                 && GUI.GetNameOfFocusedControl() == "promod-link-password";
                    linkPassword = GUILayout.PasswordField(linkPassword, '*', 64, W(260), H(32));
                    if (linkFocus && Event.current.type == EventType.Repaint) { GUI.FocusControl("promod-link-password"); linkFocus = false; }
                    GUILayout.EndHorizontal();
                    GUILayout.Space(6);
                    if (enter && linkPassword.Length > 0) { Event.current.Use(); SendLinkJoin(); }
                    LinkButtons(Lang.T("browser.join"), linkPassword.Length > 0, SendLinkJoin);
                    break;
                case LinkStage.Joining:
                    GUILayout.Label(Lang.T("browser.joining", P(linkName ?? linkAddress)), wrap);
                    break;
                case LinkStage.Failed:
                    LinkButtons(Lang.T("link.try_again"), true, delegate { linkStage = LinkStage.Confirm; AcceptLink(); });
                    break;
            }
        }

        private void LinkButtons(string action, bool enabled, Action onAction)
        {
            GUILayout.BeginHorizontal();
            if (action != null)
            {
                bool was = GUI.enabled;
                GUI.enabled = was && enabled;
                GUI.backgroundColor = enabled ? Blinking(Color.green) : Color.white;
                if (GUILayout.Button(action, W(160), H(38)) && onAction != null) onAction();
                GUI.backgroundColor = Color.white;
                GUI.enabled = was;
            }
            if (GUILayout.Button(Lang.T("browser.cancel"), W(120), H(38)))
            {
                Log.Info("server link " + linkAddress + " cancelled by the player");
                CloseLink();
            }
            GUILayout.EndHorizontal();
        }

        // In a session: the link waits behind one row of the lobby panel,
        // outside a battle (the plain lobby only names it).
        private void LinkNotice()
        {
            bool waits = LinkOpen && token != null && !PromodClient.InBattle();
            panel.Link(waits ? P(linkAddress) : null, LeaveForLink, CloseLink);
        }

        private void LeaveForLink() { Disconnect(null); }

        // The selected server's invite (the website's join page), for Discord and chats.
        private bool CopyInvite(string address)
        {
            string invite = JoinLink.InviteFor(address);
            if (invite == null) return false;
            GUIUtility.systemCopyBuffer = invite;
            Log.Info("invite link copied: " + invite);
            return true;
        }
    }
}
