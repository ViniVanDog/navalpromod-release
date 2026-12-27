using System;
using System.Collections.Generic;
using System.Net;
using System.Net.Sockets;
using Newtonsoft.Json.Linq;

namespace Promod.Client
{
    // A Promod session's HTTP side, with no Unity: the join, the lobby poll,
    // actions (one at a time, the latest kept while a call is out, sent once
    // more after a request that got no answer), the end of the session, and the
    // battle hand-offs. Driver.cs wires it to the game (BestHTTP, the panel, the
    // battle); client/tests drives it against real lobbies.
    internal sealed class LobbySession
    {
        public const string SessionHeader = "X-Promod-Session";

        public delegate void Answer(JObject body, string error, int status);
        // POST url with a JSON body (and the X-Promod-Session header when
        // session is not null); the answer may come on a later frame. status 0:
        // no HTTP answer at all.
        public delegate void Post(string url, JObject body, string session, Answer answer);

        private readonly Post post;
        private readonly Func<double> now;

        public LobbySession(Post post, Func<double> now)
        {
            this.post = post;
            this.now = now;
        }

        public string Url { get; private set; }
        public string Address { get; private set; }
        public string Token { get; private set; }
        public string Name { get; private set; }
        public string ArenaSha { get; private set; }
        public JToken LandWanted { get; private set; }   // the arena pieces the server lacks (LandSender)
        public JObject State { get; private set; }   // the last lobby state
        public string Error = string.Empty;          // shown in the lobby

        // The game's side: the panel and the battle.
        public Action Sending;                   // an action leaves
        public Action<string> Failed;            // an action or poll failed (error)
        public string FailedAction;              // the action of the call that last failed; null for a poll (read in Failed)
        public Action<JObject> StateReplied;     // a new lobby state
        // Fittings and perks: the panel's, not the lobby state. With the call it answers: the player's
        // loadouts learn only what that call asked for (Profile.Learn).
        public Action<JObject, JObject> EquipmentReplied;
        public Action<string> Ended;             // the server ended the session (why)
        public Func<JObject> DemoSeal;           // the recording's seal, when it is time to say it (DemoRecorder)

        private string notice;     // what the last lobby state said is wrong
        private bool busy;
        // Actions wait here, in order, while a call is out. A newer action of the
        // same kind (and ship) takes its older one's place: the last pick, fit or
        // vote counts, and a fit is not lost to a Ready pressed right after it.
        private readonly List<JObject> queued = new List<JObject>();
        private JObject retried;   // an action sent again after a failed request
        private JObject outstanding;   // the call out now (busy)
        private readonly List<Leaving> leaving = new List<Leaving>();   // sessions left, each waiting on the call it had out
        private double nextPoll;
        private int enteredSeq;
        private SlotCareers careers = new SlotCareers();

        // An HTTP answer as the client reads it: a JSON body, an error when the
        // body says ok:false or is not JSON ("HTTP <status>"). The error is the
        // server's errorId in this language when the client knows it (with
        // errorArgs), else the server's own "error" text.
        public static void Interpret(int status, string text, out JObject body, out string error)
        {
            body = null;
            error = null;
            try { body = Limits.ParseObject(text); }
            catch (Exception) { error = "HTTP " + status; }
            JValue ok = body != null ? body["ok"] as JValue : null;
            if (ok != null && ok.Type == JTokenType.Boolean && !(bool)ok)
                error = Limits.Cut(Lang.Server(TextOf(body["errorId"]), body["errorArgs"] as JArray, TextOf(body["error"])), Limits.MaxMessage) ?? ("HTTP " + status);
        }

        private static string TextOf(JToken token)
        {
            JValue value = token as JValue;
            return value != null && value.Type == JTokenType.String ? (string)value : null;
        }

        public static JObject JoinBody(string name, int flag, string key, JObject loadouts, string password,
                                       string steamId, string steamTicket, string gameBuild = null)
        {
            JObject body = new JObject();
            body["protocol"] = Version.Protocol;
            body["battleSizes"] = true;   // shows teams of any size, repeated ships and free pick
            if (!string.IsNullOrEmpty(gameBuild)) body["gameBuild"] = gameBuild;
            body["name"] = name;
            body["flag"] = flag;
            body["key"] = key;
            body["profile"] = loadouts;
            if (!string.IsNullOrEmpty(password)) body["password"] = password;
            if (steamId != null)
            {
                body["steamId"] = steamId;
                body["steamTicket"] = steamTicket;
            }
            return body;
        }

        // The refused join's "code" ("password", "full", "steam", ...), or
        // null: the dialog for a server link asks for the password again.
        public string RefusalCode;

        // done(null) once joined, done(error) when refused.
        public void Join(string url, string address, JObject body, Action<string> done)
        {
            RefusalCode = null;
            post(url + "/promod/join", body, null, delegate(JObject reply, string error, int status)
            {
                if (error != null)
                {
                    RefusalCode = reply != null ? Limits.Cut(TextOf(reply["code"]), 40) : null;
                    done(error);
                    return;
                }
                string token = TextOf(reply["token"]), known = TextOf(reply["name"]);
                if (!ValidToken(token)) { done(Lang.T("connection.unreadable_answer")); return; }
                Url = url;
                Address = address;
                Token = token;
                Name = PlainText(known) && known.Length <= MostName ? known : body.Value<string>("name");
                ArenaSha = ArenaPackName(reply["arenaPack"]);
                LandWanted = reply["landWanted"];
                State = null;
                Error = string.Empty; notice = null;
                enteredSeq = 0;
                careers = new SlotCareers();
                nextPoll = 0;
                busy = false;
                queued.Clear();
                done(null);
            });
        }

        // The session's token goes into a header of every call: visible ASCII
        // (the lobby's own is 32 letters, digits, - and _).
        public const int MostToken = 256, MostName = 64;
        public static bool ValidToken(string token)
        {
            if (string.IsNullOrEmpty(token) || token.Length > MostToken) return false;
            foreach (char c in token) if (c <= ' ' || c > '~') return false;
            return true;
        }

        // Some text, with no control characters.
        private static bool PlainText(string text)
        {
            if (string.IsNullOrEmpty(text)) return false;
            foreach (char c in text) if (char.IsControl(c)) return false;
            return true;
        }

        // The join's "arenaPack": a sha256 in lower-case hex, used as a file
        // name and in a URL; anything else is no pack (the game's terrain).
        public static string ArenaPackName(JToken given)
        {
            string sha = TextOf(given);
            if (sha == null || sha.Length == 0) return null;
            if (ArenaPack.ValidSha(sha)) return sha;
            Log.Info("the server named an arena pack that is not a sha256 (" + Limits.Cut(sha, 80) + "); playing without it");
            return null;
        }

        // Every frame: polls the lobby when no call is out and the phase's
        // poll interval has passed, sending the queued action instead if any.
        public void Tick()
        {
            if (Token == null || busy || now() < nextPoll) return;
            JObject next = new JObject();
            if (queued.Count > 0)
            {
                next = queued[0];
                queued.RemoveAt(0);
            }
            Call(next);
        }

        public void Act(string action, JObject extra = null)
        {
            JObject data = extra ?? new JObject();
            data["action"] = action;
            Send(data);
        }

        // An action from either lobby; the next free moment if a call is out.
        public void Send(JObject data)
        {
            if (Token == null || data.Value<string>("action") == null) return;
            Error = string.Empty;
            if (Sending != null) Sending();
            if (busy) Enqueue(data);
            else Call(data);
        }

        // Leaves the server (it answers or not; the session is over here, at once).
        // A fit still out or waiting is not lost: it goes with the old session's
        // token, its answer comes to late (the player's loadouts learn from it),
        // and the leave follows the last of them. Nothing here waits on them.
        public void End(Action<JObject, JObject> late = null)
        {
            if (Token != null)
            {
                Leaving now = new Leaving { Url = Url, Token = Token, Late = late,
                                            Fits = late != null ? queued.FindAll(Kept) : new List<JObject>() };
                if (busy && late != null && (Kept(outstanding) || now.Fits.Count > 0)) { now.Waiting = outstanding; leaving.Add(now); }   // after the call out: its answer first
                else now.Next(post);
            }
            Token = null;
            State = null;
            queued.Clear();
            busy = false;
            outstanding = null;
        }

        // The modules and books of a fit of this ship still waiting to go; null if none waits.
        public JObject WaitingFit(string preset)
        {
            JObject waiting = queued.Find(data => IsFit(data) && data.Value<string>("preset") == preset);
            return waiting != null ? waiting["values"] as JObject : null;
        }

        private static bool IsFit(JObject data) { return data != null && data.Value<string>("action") == "fit"; }

        // What the player's loadouts learn from (a fit, or perks): still sent when they leave.
        private static bool Kept(JObject data) { return IsFit(data) || data != null && data.Value<string>("action") == "perks"; }

        // The fits of a session left, in order, then its leave.
        private sealed class Leaving
        {
            public string Url, Token;
            public List<JObject> Fits;
            public Action<JObject, JObject> Late;   // the answer, and the call it answers
            public JObject Waiting;   // the call that was out at End

            public void Next(Post post)
            {
                if (Fits.Count == 0) { post(Url + "/promod/leave", new JObject(), Token, delegate { }); return; }
                JObject fit = Fits[0];
                Fits.RemoveAt(0);
                post(Url + "/promod/call", fit, Token, delegate(JObject reply, string error, int status)
                {
                    Answered(fit, reply, error);
                    Next(post);
                });
            }

            // A refused fit (an error, ok:false) is not learnt.
            public void Answered(JObject asked, JObject reply, string error)
            {
                if (error == null && reply != null && reply["equipment"] != null && Late != null) Late(LobbyShape.Fit(LobbyState.CleanInPlace(reply)), asked);
            }
        }

        // The server hands a seat in the battle over with a "battle" object;
        // each hand-off has a new seq, so a battle left is never re-entered.
        public JObject PendingBattle()
        {
            JObject battle = State != null ? State["battle"] as JObject : null;
            if (battle == null) return null;
            JValue seq = battle["seq"] as JValue;
            if (!Limits.IsWhole(seq) || (long)seq <= enteredSeq || (long)seq > int.MaxValue) return null;
            string why = BadTicket(battle, LobbyHost(Url));
            if (why == null) return battle;
            if (refusedSeq != (long)seq)
            {
                refusedSeq = (long)seq;
                Log.Info("battle hand-off " + seq + " refused: " + why);
            }
            return null;
        }

        private long refusedSeq = -1;

        // Why a hand-off cannot be entered (null: it can): the battle server
        // is an IP address the game can connect to, a port 1-65535, and the
        // text fields are text.
        // The joined lobby's host name or address, from its URL; null if none.
        public static string LobbyHost(string url)
        {
            Uri uri;
            if (url == null || !Uri.TryCreate(url, UriKind.Absolute, out uri)) return null;
            return uri.Host.Trim('[', ']');
        }

        // A lobby on the player's own PC or network: an address that isn't
        // public, localhost, or a name with no dot or under .local, .lan or
        // .home.arpa. Only such a lobby may send the player to a battle at a
        // private or loopback address.
        public static bool LocalLobby(string host)
        {
            if (string.IsNullOrEmpty(host)) return false;
            IPAddress ip;
            if (IPAddress.TryParse(host, out ip)) return !Rules.IsPublic(ip);
            string name = host.TrimEnd('.').ToLowerInvariant();
            return name == "localhost" || name.IndexOf('.') < 0 || name.EndsWith(".local", StringComparison.Ordinal) || name.EndsWith(".lan", StringComparison.Ordinal)
                || name.EndsWith(".home.arpa", StringComparison.Ordinal) || name.EndsWith(".localhost", StringComparison.Ordinal);
        }

        private static bool Hex(string text)
        {
            foreach (char c in text)
                if (!(c >= '0' && c <= '9' || c >= 'a' && c <= 'f' || c >= 'A' && c <= 'F')) return false;
            return true;
        }

        // Scene and generation name game files and folders: letters, digits, _ and -.
        private static bool PlainName(string text)
        {
            if (string.IsNullOrEmpty(text) || text.Length > 64) return false;
            foreach (char c in text)
                if (!(c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' || c == '_' || c == '-')) return false;
            return true;
        }

        // lobbyHost: the joined lobby's host (LobbyHost); null skips the
        // private-address check (tests of the fields alone).
        public static string BadTicket(JObject battle, string lobbyHost = null)
        {
            string host = TextOf(battle["host"]);
            IPAddress ip;
            if (host == null || host.Length > 45 || !IPAddress.TryParse(host, out ip) || host.IndexOf('%') >= 0
                || (ip.AddressFamily == AddressFamily.InterNetwork && !Rules.StrictIPv4(host)))
                return "the battle host is not an IP address";
            if (lobbyHost != null && !Rules.IsPublic(ip) && !LocalLobby(lobbyHost))
                return "a server on the internet sent the battle to a private address";
            foreach (string key in new[] { "scene", "generation" })
            {
                JToken value = battle[key];
                if (value != null && value.Type != JTokenType.Null && !PlainName(TextOf(value))) return "bad " + key;
            }
            JValue port = battle["port"] as JValue;
            if (!Limits.IsWhole(port) || (long)port < 1 || (long)port > 65535) return "bad battle port";
            // The seat's join token, which the battle server requires (lobby battle.cpp seat_token): hex.
            JToken joinToken = battle["joinToken"];
            if (joinToken != null && joinToken.Type != JTokenType.Null)
            {
                string token = TextOf(joinToken);
                if (token == null || token.Length < 16 || token.Length > 128 || !Hex(token)) return "bad joinToken";
            }
            foreach (string key in new[] { "instanceId", "campaignId", "scene", "name", "generation" })
            {
                JToken value = battle[key];
                if (value != null && value.Type != JTokenType.Null && (TextOf(value) == null || TextOf(value).Length > Limits.MaxText))
                    return "bad " + key;
            }
            // The captain's name in the game: the join puts a token after a control character.
            string called = TextOf(battle["name"]);
            if (!string.IsNullOrEmpty(called) && !PlainText(called)) return "bad name";
            JArray centre = battle["terrainCentre"] as JArray;
            if (centre != null && centre.Count == 2)
                foreach (JToken axis in centre)
                {
                    if (!Limits.IsWhole(axis) && axis.Type != JTokenType.Float) return "bad terrain centre";
                    double value = axis.Value<double>();
                    if (double.IsNaN(value) || double.IsInfinity(value) || Math.Abs(value) > 1e7) return "bad terrain centre";
                }
            return null;
        }

        // Out of the battle last entered. Its number goes along: the server may have
        // handed over the next one meanwhile, and that one is not left.
        public void Left() { Act("left", new JObject(new JProperty("seq", enteredSeq))); }

        public BattleTicket Enter(JObject battle)
        {
            JArray centre = battle["terrainCentre"] as JArray;
            BattleTicket ticket = new BattleTicket
            {
                Host = battle.Value<string>("host"),
                Port = battle.Value<int>("port"),
                InstanceId = battle.Value<string>("instanceId"),
                CampaignId = battle.Value<string>("campaignId"),
                Scene = battle.Value<string>("scene"),
                Name = battle.Value<string>("name"),
                Generation = battle.Value<string>("generation"),
                JoinToken = TextOf(battle["joinToken"]),
                CentreX = centre != null && centre.Count == 2 ? centre[0].Value<float>() : 0f,
                CentreZ = centre != null && centre.Count == 2 ? centre[1].Value<float>() : 0f,
                Seq = battle.Value<int>("seq"),
            };
            enteredSeq = ticket.Seq;
            return ticket;
        }

        private static string Kind(JObject data)
        {
            return data.Value<string>("action") + "\n" + (data.Value<string>("preset") ?? string.Empty);
        }

        private void Enqueue(JObject data)
        {
            int same = queued.FindIndex(waiting => Kind(waiting) == Kind(data));
            if (same >= 0) queued[same] = IsFit(data) ? Folded(queued[same], data) : data;
            else queued.Add(data);
        }

        // Two fits of one ship as one: a fit carries values, cannonMode or wood,
        // each on its own (lobby service.cpp), so the newer one's fields win and
        // the older one's others still go (a wood pick, then a module, keeps both).
        private static JObject Folded(JObject older, JObject newer)
        {
            JObject both = (JObject)older.DeepClone();
            foreach (JProperty field in newer.Properties()) both[field.Name] = field.Value.DeepClone();
            return both;
        }

        // A newer action of the same kind is already waiting: no need to resend this one.
        private bool Superseded(JObject data)
        {
            return queued.Exists(waiting => Kind(waiting) == Kind(data));
        }

        private void Call(JObject data)
        {
            busy = true;
            outstanding = data;
            string phase = State != null ? State.Value<string>("phase") ?? string.Empty : string.Empty;
            nextPoll = now() + (phase == "active" ? 2.0 : phase.StartsWith("draft", StringComparison.Ordinal) || phase == "loadout" ? 0.75 : 1.0);
            string sent = Token;
            data["careers"] = careers.Key;
            JObject demo = DemoSeal != null ? DemoSeal() : null;
            if (demo != null) data["demo"] = demo; else data.Remove("demo");
            post(Url + "/promod/call", data, Token, delegate(JObject reply, string error, int status)
            {
                if (sent != Token)   // an older session's answer
                {
                    int at = leaving.FindIndex(left => ReferenceEquals(left.Waiting, data));
                    if (at >= 0)
                    {
                        Leaving left = leaving[at];
                        leaving.RemoveAt(at);
                        if (Kept(data)) left.Answered(data, reply, error);
                        left.Next(post);
                    }
                    return;
                }
                busy = false;
                outstanding = null;
                bool action = data.Value<string>("action") != null;
                if (status == 401)
                {
                    queued.Clear();   // nothing more to send on a session the server ended
                    if (Ended != null) Ended(Lang.T("connection.the_server_ended_the_session", error ?? "timeout"));
                    return;
                }
                if (error != null)
                {
                    // No answer at all: send an action once more before showing
                    // the error, so a passing stall does not eat a ban or a pick.
                    // A lost fit with a newer one of the same ship waiting goes with it.
                    if (status == 0 && IsFit(data) && Superseded(data))
                    {
                        int newer = queued.FindIndex(waiting => Kind(waiting) == Kind(data));
                        queued[newer] = Folded(data, queued[newer]);
                        Log.Info("fit failed (" + error + "); it goes with the next one");
                        return;
                    }
                    if (status == 0 && action && !ReferenceEquals(data, retried) && !Superseded(data))
                    {
                        retried = data;
                        queued.Insert(0, data);
                        Log.Info(data.Value<string>("action") + " failed (" + error + "); sending it again");
                        return;
                    }
                    // A resent action the server refuses may have gone through the
                    // first time, unanswered: say so rather than show its refusal.
                    if (status != 0 && action && ReferenceEquals(data, retried))
                    {
                        Log.Info(data.Value<string>("action") + " sent again and refused (" + error + ")");
                        error = Lang.T("connection.the_connection_dropped_check_that");
                    }
                    Error = error;
                    FailedAction = data.Value<string>("action");
                    if (Failed != null) Failed(error);
                    return;
                }
                // Just parsed and ours: cut and fitted in place, not copied every poll.
                reply = LobbyShape.Fit(LobbyState.CleanInPlace(reply));
                if (reply["equipment"] != null)
                {
                    if (EquipmentReplied != null) EquipmentReplied(reply, data);
                    return;
                }
                careers.Fill(reply);
                State = reply;
                string failure = Limits.Cut(Lang.Server(TextOf(reply["errorId"]), reply["errorArgs"] as JArray, TextOf(reply["error"])), Limits.MaxMessage);
                // Its notice goes when it is over; anything else shown stays until the next action.
                if (!string.IsNullOrEmpty(failure)) Error = failure;
                else if (!string.IsNullOrEmpty(notice) && Error == notice) Error = string.Empty;
                notice = failure;
                if (StateReplied != null) StateReplied(reply);
            });
        }
    }

    // The slots' careers: most of a big battle's state, and they change once a
    // round. Each call says which are held ("careers", the server's own key for
    // them), and the server leaves those out; they are put back here.
    internal sealed class SlotCareers
    {
        private const int MostKey = 100;
        public const int MostHeld = 4 * LobbyState.MaxSlots;   // names; a server that changes them on every poll holds no more
        private readonly Dictionary<string, JToken> held = new Dictionary<string, JToken>();
        public string Key = string.Empty;   // empty: none held, send them

        public void Fill(JObject state)
        {
            JValue given = state["careers"] as JValue;
            string key = given != null && given.Type == JTokenType.String ? (string)given : string.Empty;
            if (key.Length > MostKey) key = string.Empty;
            if (key != Key) { held.Clear(); Key = key; }
            JArray rows = state["slots"] as JArray;
            if (key.Length == 0 || rows == null) return;   // a server from before sends them each time
            bool all = true;
            foreach (JToken each in rows)
            {
                JObject row = each as JObject;
                JValue name = row == null ? null : row["name"] as JValue;
                if (name == null || name.Type != JTokenType.String) continue;
                JToken career = row["career"], kept;
                if (career != null) held[(string)name] = career;
                else if (held.TryGetValue((string)name, out kept)) row["career"] = kept.DeepClone();
                else all = false;
            }
            if (!all || held.Count > MostHeld) { held.Clear(); Key = string.Empty; }   // one is missing, or too many: the next answer has them all
        }
    }

    internal sealed class BattleTicket
    {
        public string Host;
        public int Port;
        public string InstanceId;
        public string CampaignId;
        public string Scene;
        public string Name;
        public string Generation;
        public string JoinToken;   // the seat's, sent after the name in the battle join; null for a spectator

        // The battle join's text: the name, and the seat's token after U+001F when it has one.
        public static string JoinName(string name, string token)
        {
            return string.IsNullOrEmpty(token) ? name : name + "\u001f" + token;
        }
        public float CentreX;
        public float CentreZ;
        public int Seq;
    }

    internal static class Version
    {
        public const string Text = "0.1.3";
        // 3: the join's "key" is the per-server key (Rules.ServerKey), not the profile's.
        // 4: from 0.1.2. 0.1.1 and 0.1.2 don't play together: each side is told to update.
        // 5: from 0.1.3. Helm messages report where the guns point (AimReport). A battle
        // server holds the shots of a client that does not to straight ahead.
        public const int Protocol = 5;

        // Why a server can't be joined from this client, or null.
        public static string Incompatible(JObject info, string gameBuild)
        {
            if (info == null) return Lang.T("connection.no_answer");
            if (info.Value<int?>("protocol") != Protocol)
                return info.Value<int?>("protocol") > Protocol ? Lang.T("connection.update_promod") : Lang.T("connection.older_promod_server");
            string build = info.Value<string>("gameBuild");
            if (ValidBuild(build) && ValidBuild(gameBuild) && build != gameBuild)
                return Lang.T("connection.other_game_build");
            return null;
        }

        public static bool ValidBuild(string text)
        {
            if (text == null || text.Length != 64) return false;
            foreach (char c in text)
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
            return true;
        }
    }
}
