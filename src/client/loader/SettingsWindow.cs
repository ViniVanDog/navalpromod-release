using System;
using System.Collections.Generic;
using I2.Loc;
using UnityEngine;
using UnityEngine.UI;
using static Promod.Client.UiKit;
using Option = GameOptions.eGenericOptions;

namespace Promod.Client
{
    // Promod's own settings window, over the server browser and over the
    // battle panel. The game's options window belongs to its battle menu, so
    // it cannot open before a battle; GameOptions, which keeps and applies
    // the values, is there from the first scene. Both change the same saved
    // values. Sound and language change at once; the picture on Apply. Key
    // bindings and the finer graphics options stay in the game's window
    // ("all options", in battle only).
    internal sealed class SettingsWindow : MonoBehaviour
    {
        private const int Order = 29500;   // over the panel and browser (29000), under a drop-down's list (30000)
        private static readonly Color Off = new Color(.12f, .18f, .25f, 1);
        private static readonly KeyValuePair<Option, string>[] Volumes =
        {
            Volume(Option.GenericVolume, "settings.volume_all"), Volume(Option.Music, "settings.volume_music"),
            Volume(Option.CannonsSoundVolume, "settings.volume_cannons"), Volume(Option.CrewSoundVolume, "settings.volume_crew"),
            Volume(Option.ShipSoundVolume, "settings.volume_ship"), Volume(Option.SeaSoundVolume, "settings.volume_sea"),
            Volume(Option.WhistleSoundVolume, "settings.volume_whistle"), Volume(Option.CoastSoundVolume, "settings.volume_coast"),
        };
        private static readonly string[] Qualities =
            { "settings.quality_low", "settings.quality_medium", "settings.quality_high", "settings.quality_ultra", "settings.quality_custom" };

        private static SettingsWindow open;
        private static int closedFrame = -1;

        private Action gameOptions;
        private bool inBattle, languageNote;
        private int quality, resolution, frames;
        private bool fullscreen, vsync;
        private Resolution[] resolutions;
        private readonly List<Action> marks = new List<Action>();   // each row's own highlight
        private Button apply;
        private Text note;

        internal static bool Available { get { return GameOptions.instance != null; } }
        // Esc and F8 are this window's while it is up, and in the frame it closes.
        internal static bool TakesKeys { get { return open != null || closedFrame == Time.frameCount; } }

        // allOptions: opens the game's own window (battle only; null: no button).
        internal static void Open(Action allOptions)
        {
            if (open != null || !Available) return;
            Build(allOptions, false);
        }

        private static void Build(Action allOptions, bool note)
        {
            Canvas canvas = UiKit.Screen(null, "Promod Settings", Order);
            UnityEngine.Object.DontDestroyOnLoad(canvas.gameObject);
            open = canvas.gameObject.AddComponent<SettingsWindow>();
            open.gameOptions = allOptions; open.languageNote = note;
            open.inBattle = PromodClient.InBattle();
            try { open.Build(); }
            catch (Exception exception) { Log.Error("settings window", exception); Close(); }
        }

        internal static void Close()
        {
            if (open == null) return;
            PlayerPrefs.Save();
            closedFrame = Time.frameCount;
            Destroy(open.gameObject);
            open = null;
        }

        private void Awake() { Lang.Changed += Rebuild; }
        private void OnDestroy() { Lang.Changed -= Rebuild; }

        // Another language: the texts are set as the window is built.
        private void Rebuild()
        {
            if (open != this) return;
            Action options = gameOptions; bool note = languageNote;
            Close(); Build(options, note);
        }

        private void Update()
        {
            Fit(GetComponent<Canvas>());
            if (open != this) return;
            // A battle began or ended under it, or its panel was put away.
            if (inBattle != PromodClient.InBattle() || inBattle && !PromodPanel.Open
                || Input.GetKeyUp(KeyCode.Escape) || Input.GetKeyDown(KeyCode.F8)) Close();
        }

        private static KeyValuePair<Option, string> Volume(Option option, string text) { return new KeyValuePair<Option, string>(option, text); }

        // -- building -----------------------------------------------------------

        private void Build()
        {
            GameOptions game = GameOptions.instance;
            resolutions = GameOptions.GetFilteredResolutions();
            quality = game.GetInt(Option.Quality, true);
            resolution = SettingsRules.Position(game.Exist(Option.Resolution) ? game.GetInt(Option.Resolution, true) : -1, resolutions.Length);
            fullscreen = game.GetBool(Option.WindowMode, true); vsync = game.GetBool(Option.VSync, true);
            frames = game.GetInt(Option.FPSLimitInstance, true);

            RectTransform veil = Node(transform, "Veil"); Stretch(veil);
            veil.gameObject.AddComponent<Image>().color = new Color(0, 0, 0, .7f);
            RectTransform box = Node(veil, "Settings"); box.gameObject.AddComponent<Image>().color = Ink; VBox(box, 10, 18);
            box.anchorMin = box.anchorMax = box.pivot = new Vector2(.5f, .5f); box.sizeDelta = new Vector2(1400, 700);

            RectTransform head = Row(box, "Head", 34);
            Flexible(Label(head, Lang.T("lobby.options"), 24, Gold, 0).transform, 1);
            if (gameOptions != null)
            {
                Button all = ButtonAt(head, Lang.T("settings.all_options"), delegate { Action show = gameOptions; Close(); show(); }, CardColour, 0);
                UiKit.Width(all.transform, 420);
            }
            Button shut = ButtonAt(head, Lang.T("common.close"), Close, Blue, 0); UiKit.Width(shut.transform, 130);

            RectTransform columns = Row(box, "Columns", 0); Flexible(columns, 1, true); columns.GetComponent<HorizontalLayoutGroup>().spacing = 14;
            RectTransform left = Column(columns, "settings.display");
            BuildPicture(left, game);
            if (Demos != null) BuildDemos(left);
            BuildSound(Column(columns, "settings.sound"), game);
            Mark();
        }

        private static RectTransform Column(Transform parent, string title)
        {
            RectTransform column = Box(parent, title, 8); Flexible(column, 1);
            column.GetComponent<VerticalLayoutGroup>().spacing = 8;
            Label(column, Lang.T(title), 17, Gold, 24);
            return column;
        }

        private static RectTransform Line(Transform column, string text)
        {
            RectTransform row = Row(column, text, 32);
            Text label = Label(row, Lang.T(text), 14, Muted, 0); UiKit.Width(label.transform, 170);
            return row;
        }

        private void BuildPicture(Transform column, GameOptions game)
        {
            RectTransform row = Line(column, "settings.quality");
            string[] names = QualitySettings.names;
            for (int i = 0; i < names.Length; i++)
            {
                int id = i;
                // Presets only: Custom is what the game's window makes of single changes.
                Button button = Pick(row, i < Qualities.Length ? Lang.T(Qualities[i]) : names[i], () => quality == id, delegate { quality = id; });
                button.interactable = id < game.defaultOptions.Length;
            }

            row = Line(column, "settings.resolution");
            Dropdown sizes = Choice(row, "Resolution", "", delegate(int chosen) { resolution = chosen; Mark(); });
            Flexible(sizes.transform, 1);
            var texts = new List<string>();
            foreach (Resolution each in resolutions) texts.Add(each.width + " × " + each.height);
            Fill(sizes, texts, resolution);

            row = Line(column, "settings.window");
            Pick(row, Lang.T("settings.fullscreen"), () => fullscreen, delegate { fullscreen = true; });
            Pick(row, Lang.T("settings.windowed"), () => !fullscreen, delegate { fullscreen = false; });
            row = Line(column, "settings.vsync");
            Pick(row, Lang.T("settings.on"), () => vsync, delegate { vsync = true; });
            Pick(row, Lang.T("settings.off"), () => !vsync, delegate { vsync = false; });
            row = Line(column, "settings.frame_limit");
            for (int i = 0; i < SettingsRules.FrameLimits.Length; i++)
            {
                int id = i, limit = SettingsRules.FrameLimits[i];
                Pick(row, limit == 0 ? Lang.T("settings.no_limit") : limit.ToString(), () => frames == id, delegate { frames = id; });
            }
            apply = ButtonAt(column, Lang.T("settings.apply"), Apply, Blue, 34);
        }

        private void BuildSound(Transform column, GameOptions game)
        {
            foreach (KeyValuePair<Option, string> volume in Volumes)
            {
                Option option = volume.Key;
                RectTransform row = Line(column, volume.Value);
                float now = game.GetFloat(option, true);
                Slider slider = Slide(row); Flexible(slider.transform, 1);
                Text percent = Label(row, SettingsRules.Percent(now), 14, Color.white, 0); UiKit.Width(percent.transform, 60);
                percent.alignment = TextAnchor.MiddleRight;
                slider.value = now;   // before the listener: opening the window changes nothing
                slider.onValueChanged.AddListener(delegate(float value)
                {
                    GameOptions.instance.Set(option, value, true);
                    percent.text = SettingsRules.Percent(value);
                });
            }
            Label(column, Lang.T("settings.language"), 17, Gold, 24);
            Dropdown languages = Choice(column, "Language", "", PickLanguage); UiKit.Height(languages.transform, 42);
            var names = new List<string>();
            foreach (KeyValuePair<string, string> language in SettingsRules.Languages) names.Add(language.Value);
            Fill(languages, names, SettingsRules.LanguageIndex(Lang.Current));
            note = Label(column, languageNote ? Lang.T("settings.language_restart") : "", 13, Warning, 22);
        }

        // The player's profile (Driver): these are Promod's own, saved at once.
        internal static Profile Demos;

        private void BuildDemos(Transform column)
        {
            Label(column, Lang.T("demos.tab"), 17, Gold, 24);
            RectTransform row = Line(column, "demos.record");
            Pick(row, Lang.T("settings.on"), () => Demos.DemoRecord, delegate { Demos.DemoRecord = true; Demos.Save(); });
            Pick(row, Lang.T("settings.off"), () => !Demos.DemoRecord, delegate { Demos.DemoRecord = false; Demos.Save(); });
            Limit(column, "demos.most", DemoStore.Counts, Demos.DemoMost, count => count.ToString(), delegate(int chosen) { Demos.DemoMost = chosen; });
            Limit(column, "demos.space", DemoStore.Megabytes, Demos.DemoMegabytes, size => size < 1024 ? size + " MB" : size / 1024 + " GB", delegate(int chosen) { Demos.DemoMegabytes = chosen; });
            Text about = Label(column, Lang.T("demos.settings_note"), 13, Muted, 60); about.alignment = TextAnchor.UpperLeft;
            about.horizontalOverflow = HorizontalWrapMode.Wrap;
        }

        // The usual choices, and the player's own when the profile has another.
        private static void Limit(Transform column, string text, int[] usual, int now, Func<int, string> shown, Action<int> choose)
        {
            var values = new List<int>(usual);
            if (!values.Contains(now)) values.Insert(0, now);
            Dropdown list = Choice(Line(column, text), text, "", delegate(int chosen) { choose(values[chosen]); Demos.Save(); });
            Flexible(list.transform, 1);
            Fill(list, values.ConvertAll(value => value == 0 ? Lang.T("settings.no_limit") : shown(value)), values.IndexOf(now));
        }

        private Button Pick(Transform row, string text, Func<bool> chosen, Action choose)
        {
            Button button = ButtonAt(row, text, delegate { choose(); Mark(); }, Off, 0); Flexible(button.transform, 1);
            Image image = button.GetComponent<Image>();
            marks.Add(delegate { image.color = chosen() ? Blue : Off; });
            return button;
        }

        private static Slider Slide(Transform parent)
        {
            RectTransform rect = Node(parent, "Slider");
            Slider slider = rect.gameObject.AddComponent<Slider>();
            rect.gameObject.AddComponent<Image>().color = Color.clear;   // the whole height takes the mouse
            RectTransform track = Node(rect, "Track"); Middle(track); track.gameObject.AddComponent<Image>().color = Off;
            RectTransform room = Node(rect, "Room"); Middle(room);
            RectTransform fill = Node(room, "Fill"); fill.sizeDelta = Vector2.zero; fill.gameObject.AddComponent<Image>().color = Blue;
            RectTransform path = Node(rect, "Path"); Stretch(path); path.offsetMin = new Vector2(8, 6); path.offsetMax = new Vector2(-8, -6);
            RectTransform handle = Node(path, "Handle"); handle.sizeDelta = new Vector2(16, 0);
            Image grip = handle.gameObject.AddComponent<Image>(); grip.color = Gold;
            slider.fillRect = fill; slider.handleRect = handle; slider.targetGraphic = grip;
            slider.minValue = 0; slider.maxValue = 1;
            return slider;
        }

        private static void Middle(RectTransform rect)
        {
            rect.anchorMin = new Vector2(0, .5f); rect.anchorMax = new Vector2(1, .5f);
            rect.offsetMin = new Vector2(8, -4); rect.offsetMax = new Vector2(-8, 4);
        }

        // -- changing -----------------------------------------------------------

        private bool Changed()
        {
            GameOptions game = GameOptions.instance;
            return quality != game.GetInt(Option.Quality, true) || vsync != game.GetBool(Option.VSync, true)
                || fullscreen != game.GetBool(Option.WindowMode, true) || frames != game.GetInt(Option.FPSLimitInstance, true)
                || resolution >= 0 && (!game.Exist(Option.Resolution) || resolution != game.GetInt(Option.Resolution, true));
        }

        private void Mark()
        {
            foreach (Action mark in marks) mark();
            if (apply != null) apply.interactable = Changed();
        }

        // As the game's window does: into GameOptions' cache, then saved and
        // applied at once. A preset also sets V-Sync and the interface's
        // size; what is shown here, and the player's own size, are kept.
        private void Apply()
        {
            GameOptions game = GameOptions.instance;
            game.cache.Reset();
            if (quality != game.GetInt(Option.Quality, true))
            {
                game.Set(Option.Quality, quality);
                if (quality < game.defaultOptions.Length) game.defaultOptions[quality].Apply();
                foreach (Option size in new[] { Option.CanvasScale, Option.CanvasScaleInstance, Option.CanvasScaleOW })
                    game.Set(size, game.GetInt(size, true));
            }
            game.Set(Option.VSync, vsync); game.Set(Option.WindowMode, fullscreen); game.Set(Option.FPSLimitInstance, frames);
            if (resolution >= 0) game.Set(Option.Resolution, resolution);
            game.ApplySettings();
            game.cache.Reset();   // applying fills it with the preset's values again: not for the next Apply
            Log.Info("settings applied: quality " + quality + ", resolution " + resolution + ", fullscreen " + fullscreen);
            Mark();
        }

        // Promod's texts change now; the game's own at its next start, as
        // from its window, when it has that language.
        private void PickLanguage(int chosen)
        {
            if (chosen < 0 || chosen >= SettingsRules.Languages.Length) return;
            string code = SettingsRules.Languages[chosen].Key;
            List<string> names = LocalizationManager.GetAllLanguages();
            int own = SettingsRules.GameLanguage(code, names.ConvertAll(name => LocalizationManager.GetLanguageCode(name)));
            languageNote = own >= 0 && names[own] != LocalizationManager.CurrentLanguage;
            if (languageNote) PlayerPrefs.SetString("SetLanguageOnNextStart", names[own]);
            else PlayerPrefs.DeleteKey("SetLanguageOnNextStart");
            PromodClient.Language.Choose(code, LocalizationManager.CurrentLanguageCode);
            if (note != null) note.text = languageNote ? Lang.T("settings.language_restart") : "";
        }
    }
}
