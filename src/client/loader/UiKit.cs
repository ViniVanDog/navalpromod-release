using System;
using System.Collections.Generic;
using UnityEngine;
using UnityEngine.EventSystems;
using UnityEngine.UI;

namespace Promod.Client
{
    // The uGUI pieces the browser and the loadouts are built from, in the
    // lobby panel's colours and text sizes (PromodPanelView).
    internal static class UiKit
    {
        internal static readonly Color Ink = new Color(.035f, .055f, .08f, .99f);
        internal static readonly Color CardColour = new Color(.065f, .095f, .13f, 1);
        internal static readonly Color Muted = new Color(.62f, .70f, .76f, 1);
        internal static readonly Color Gold = new Color(.88f, .73f, .43f, 1);
        internal static readonly Color Blue = new Color(.22f, .49f, .73f, 1);
        internal static readonly Color Warning = new Color(1f, .65f, .25f, 1);
        internal const float Units = 900;   // a canvas is 900 units high, as the lobby's (1600×900)

        // A screen-wide canvas; placed over the game's own.
        internal static Canvas Screen(Transform parent, string name, int order)
        {
            var host = new GameObject(name, typeof(RectTransform));
            host.transform.SetParent(parent, false);
            Canvas canvas = host.AddComponent<Canvas>();
            canvas.renderMode = RenderMode.ScreenSpaceOverlay; canvas.sortingOrder = order;
            host.AddComponent<GraphicRaycaster>();
            Fit(canvas);
            return canvas;
        }
        internal static void Fit(Canvas canvas)
        {
            float scale = Mathf.Max(.5f, UnityEngine.Screen.height / Units);
            if (!Mathf.Approximately(canvas.scaleFactor, scale)) canvas.scaleFactor = scale;
        }
        // Hidden by alpha and deaf to clicks, never by SetActive (it builds
        // every text again when shown) nor by Canvas.enabled: in the game's
        // Unity 5.6 a canvas once disabled no longer counts as the parent of
        // those inside it, and an opened drop-down is one: it is then neither
        // drawn nor clickable.
        internal static void Show(Canvas canvas, bool shown)
        {
            CanvasGroup group = canvas.GetComponent<CanvasGroup>();
            if (group == null) group = canvas.gameObject.AddComponent<CanvasGroup>();
            // Called every frame for the Captain page: set only what changes, as each change goes to every child.
            float alpha = shown ? 1 : 0;
            if (group.alpha != alpha) group.alpha = alpha;
            if (group.interactable != shown) group.interactable = shown;
            if (group.blocksRaycasts != shown) group.blocksRaycasts = shown;
            GraphicRaycaster clicks = canvas.GetComponent<GraphicRaycaster>();
            if (clicks.enabled != shown) clicks.enabled = shown;
        }
        internal static bool Shown(Canvas canvas)
        {
            CanvasGroup group = canvas.GetComponent<CanvasGroup>();
            return group == null || group.alpha > 0;
        }

        internal static RectTransform Node(Transform parent, string name)
        {
            var host = new GameObject(name, typeof(RectTransform)); host.transform.SetParent(parent, false); return (RectTransform)host.transform;
        }
        internal static void Stretch(RectTransform rect)
        {
            rect.anchorMin = Vector2.zero; rect.anchorMax = Vector2.one; rect.offsetMin = rect.offsetMax = Vector2.zero;
        }
        internal static LayoutElement Element(Transform transform)
        {
            return transform.GetComponent<LayoutElement>() ?? transform.gameObject.AddComponent<LayoutElement>();
        }
        internal static void Height(Transform transform, float height)
        {
            if (height <= 0) return;
            LayoutElement element = Element(transform);
            element.minHeight = element.preferredHeight = height; element.flexibleHeight = 0;
        }
        internal static void Width(Transform transform, float width)
        {
            LayoutElement element = Element(transform);
            element.minWidth = element.preferredWidth = width; element.flexibleWidth = 0;
        }
        internal static void Flexible(Transform transform, float weight, bool vertical = false)
        {
            LayoutElement element = Element(transform);
            if (vertical) element.flexibleHeight = weight;
            else { element.flexibleWidth = weight; element.minWidth = element.preferredWidth = 0; }
        }
        internal static VerticalLayoutGroup VBox(Transform transform, int spacing, int padding)
        {
            var group = transform.gameObject.AddComponent<VerticalLayoutGroup>(); group.spacing = spacing;
            group.padding = new RectOffset(padding, padding, padding, padding);
            group.childForceExpandHeight = false; group.childForceExpandWidth = true;
            group.childControlHeight = group.childControlWidth = true;
            return group;
        }
        internal static RectTransform Row(Transform parent, string name, float height)
        {
            RectTransform rect = Node(parent, name); var group = rect.gameObject.AddComponent<HorizontalLayoutGroup>();
            group.spacing = 4; group.childForceExpandHeight = true; group.childForceExpandWidth = false;
            group.childControlHeight = group.childControlWidth = true; if (height > 0) Height(rect, height * PromodPanelView.TextScale); return rect;
        }
        internal static RectTransform Box(Transform parent, string name, int padding)
        {
            RectTransform rect = Node(parent, name); rect.gameObject.AddComponent<Image>().color = CardColour; VBox(rect, 3, Math.Min(padding, 8)); return rect;
        }
        internal static Text Label(Transform parent, string content, int size, Color color, float height)
        {
            RectTransform rect = Node(parent, "Label"); Text label = rect.gameObject.AddComponent<Text>();
            label.font = Ui.PanelFont(); label.fontSize = PromodPanelView.Scaled(size); label.color = color; label.supportRichText = false;
            label.resizeTextForBestFit = true; label.resizeTextMinSize = size; label.resizeTextMaxSize = PromodPanelView.Scaled(size);
            if (height > 0) height *= PromodPanelView.TextScale;
            label.raycastTarget = false; label.alignment = TextAnchor.MiddleLeft;
            label.horizontalOverflow = HorizontalWrapMode.Wrap; label.verticalOverflow = VerticalWrapMode.Truncate;
            label.text = content; Height(rect, height); return label;
        }
        internal static Button ButtonAt(Transform parent, string text, UnityEngine.Events.UnityAction click, Color color, float height)
        {
            RectTransform rect = Node(parent, "Button " + text); if (height > 0) Height(rect, height * PromodPanelView.TextScale);
            Image image = rect.gameObject.AddComponent<Image>(); image.color = color;
            Button button = rect.gameObject.AddComponent<Button>(); button.targetGraphic = image; rect.gameObject.AddComponent<Hover>();
            ColorBlock colors = button.colors; colors.highlightedColor = Color.white;
            colors.pressedColor = new Color(.8f, .8f, .8f); colors.disabledColor = new Color(.4f, .4f, .4f); button.colors = colors;
            button.onClick.AddListener(click); Text caption = Label(rect, text, 15, Color.white, 0);
            caption.alignment = TextAnchor.MiddleCenter; Stretch(caption.rectTransform);
            caption.rectTransform.offsetMin = new Vector2(5, 2); caption.rectTransform.offsetMax = new Vector2(-5, -2); return button;
        }
        internal static void Caption(Button button, string text)
        {
            Text caption = button.GetComponentInChildren<Text>();
            if (caption.text != text) caption.text = text;
        }
        // A one-line text box. entered: Enter was pressed in it.
        internal static InputField Field(Transform parent, string hint, int limit, bool secret, Action entered)
        {
            RectTransform rect = Node(parent, "Field " + hint);
            Image image = rect.gameObject.AddComponent<Image>(); image.color = new Color(.02f, .03f, .045f, 1);
            InputField field = rect.gameObject.AddComponent<InputField>(); field.targetGraphic = image;
            Text text = Label(rect, "", 15, Color.white, 0), placeholder = Label(rect, hint, 15, new Color(.45f, .52f, .58f, 1), 0);
            foreach (Text each in new[] { text, placeholder })
            {
                Stretch(each.rectTransform);
                each.rectTransform.offsetMin = new Vector2(9, 3); each.rectTransform.offsetMax = new Vector2(-9, -3);
                each.resizeTextForBestFit = false; each.horizontalOverflow = HorizontalWrapMode.Overflow;
            }
            field.textComponent = text; field.placeholder = placeholder; field.characterLimit = limit;
            field.lineType = InputField.LineType.SingleLine;
            if (secret) field.contentType = InputField.ContentType.Password;
            if (entered != null)
                field.onEndEdit.AddListener(delegate { if (Input.GetKeyDown(KeyCode.Return) || Input.GetKeyDown(KeyCode.KeypadEnter)) entered(); });
            return field;
        }
        // A drop-down list, showing "hint" until something is chosen.
        internal static Dropdown Choice(Transform parent, string name, string hint, UnityEngine.Events.UnityAction<int> chosen)
        {
            RectTransform rect = Node(parent, name);
            Image background = rect.gameObject.AddComponent<Image>(); background.color = Ink;
            Dropdown dropdown = rect.gameObject.AddComponent<Dropdown>(); dropdown.targetGraphic = background; rect.gameObject.AddComponent<Hover>();
            Text caption = Label(rect, hint, 18, Color.white, 0);
            Stretch(caption.rectTransform); caption.rectTransform.offsetMin = new Vector2(12, 2);
            caption.rectTransform.offsetMax = new Vector2(-26, -2); dropdown.captionText = caption;
            Text arrow = Label(rect, "▼", 15, Gold, 0);
            arrow.rectTransform.anchorMin = new Vector2(1, 0); arrow.rectTransform.anchorMax = Vector2.one;
            arrow.rectTransform.pivot = new Vector2(1, .5f); arrow.rectTransform.sizeDelta = new Vector2(26, 0);
            arrow.alignment = TextAnchor.MiddleCenter;
            RectTransform template = Node(rect, "Template");
            template.anchorMin = new Vector2(0, 0); template.anchorMax = new Vector2(1, 0);
            template.pivot = new Vector2(.5f, 1); template.anchoredPosition = Vector2.zero; template.sizeDelta = new Vector2(0, 350);
            template.gameObject.AddComponent<Image>().color = CardColour;
            ScrollRect scroll = template.gameObject.AddComponent<ScrollRect>(); scroll.horizontal = false;
            scroll.movementType = ScrollRect.MovementType.Clamped; scroll.scrollSensitivity = 30;
            RectTransform viewport = Node(template, "Viewport"); Stretch(viewport);
            viewport.gameObject.AddComponent<Image>().color = Color.clear;
            viewport.gameObject.AddComponent<RectMask2D>();
            RectTransform content = Node(viewport, "Content");
            content.anchorMin = new Vector2(0, 1); content.anchorMax = Vector2.one;
            content.pivot = new Vector2(.5f, 1); content.sizeDelta = new Vector2(0, 36);
            RectTransform item = Node(content, "Item");
            item.anchorMin = new Vector2(0, .5f); item.anchorMax = new Vector2(1, .5f); item.sizeDelta = new Vector2(0, 36);
            Toggle toggle = item.gameObject.AddComponent<Toggle>();
            Image target = item.gameObject.AddComponent<Image>(); target.color = Ink; toggle.targetGraphic = target; item.gameObject.AddComponent<Hover>();
            RectTransform check = Node(item, "Selected"); Stretch(check);
            Image highlight = check.gameObject.AddComponent<Image>(); highlight.color = new Color(.2f, .38f, .52f, .6f);
            toggle.graphic = highlight; highlight.raycastTarget = false;
            Text label = Label(item, name, 16, Color.white, 0); Stretch(label.rectTransform);
            label.rectTransform.offsetMin = new Vector2(10, 2); label.rectTransform.offsetMax = new Vector2(-10, -2);
            dropdown.itemText = label; dropdown.template = template;
            scroll.viewport = viewport; scroll.content = content; template.gameObject.SetActive(false);
            dropdown.onValueChanged.AddListener(chosen);
            return dropdown;
        }
        // Without telling the listener: showing a value is not choosing it.
        internal static void Fill(Dropdown dropdown, List<string> texts, int chosen)
        {
            Dropdown.DropdownEvent listener = dropdown.onValueChanged;
            dropdown.onValueChanged = new Dropdown.DropdownEvent();
            dropdown.ClearOptions(); dropdown.AddOptions(texts);
            dropdown.value = Mathf.Max(0, chosen); dropdown.RefreshShownValue();
            dropdown.onValueChanged = listener;
        }
        // A thin bar at the right edge of a Scroll's content, for long lists.
        internal static ScrollRect ScrollBar(RectTransform content)
        {
            ScrollRect scroll = content.GetComponentInParent<ScrollRect>();
            RectTransform rail = Node(scroll.transform, "Bar");
            rail.anchorMin = new Vector2(1, 0); rail.anchorMax = Vector2.one; rail.pivot = new Vector2(1, .5f);
            rail.sizeDelta = new Vector2(8, 0); rail.anchoredPosition = Vector2.zero;
            rail.gameObject.AddComponent<Image>().color = Ink;
            RectTransform handle = Node(rail, "Handle"); Stretch(handle);
            Image grip = handle.gameObject.AddComponent<Image>(); grip.color = new Color(.3f, .4f, .5f, 1);
            Scrollbar bar = rail.gameObject.AddComponent<Scrollbar>(); bar.direction = Scrollbar.Direction.BottomToTop;
            bar.handleRect = handle; bar.targetGraphic = grip;
            scroll.viewport.offsetMax = new Vector2(-12, 0);
            scroll.verticalScrollbar = bar;
            return scroll;
        }
        // A scrolling area; what goes in it is laid out by the caller.
        internal static RectTransform Scroll(Transform parent, string name)
        {
            RectTransform rect = Node(parent, name); Flexible(rect, 1, true);
            ScrollRect scroll = rect.gameObject.AddComponent<ScrollRect>(); scroll.horizontal = false;
            scroll.movementType = ScrollRect.MovementType.Clamped; scroll.scrollSensitivity = 28;
            RectTransform viewport = Node(rect, "Viewport"); Stretch(viewport);
            viewport.gameObject.AddComponent<Image>().color = Color.clear; viewport.gameObject.AddComponent<RectMask2D>();
            RectTransform content = Node(viewport, "Content");
            content.anchorMin = new Vector2(0, 1); content.anchorMax = Vector2.one; content.pivot = new Vector2(0, 1);
            content.offsetMin = content.offsetMax = Vector2.zero;
            content.gameObject.AddComponent<ContentSizeFitter>().verticalFit = ContentSizeFitter.FitMode.PreferredSize;
            scroll.viewport = viewport; scroll.content = content; return content;
        }
        // Cards in rows that wrap and scroll (PromodPanelView.Grid).
        internal static Transform Grid(Transform parent, string name, Vector2 cell, int columns)
        {
            RectTransform content = Scroll(parent, name);
            GridLayoutGroup grid = content.gameObject.AddComponent<GridLayoutGroup>();
            grid.cellSize = cell; grid.spacing = new Vector2(4, 4);
            if (columns > 0) { grid.constraint = GridLayoutGroup.Constraint.FixedColumnCount; grid.constraintCount = columns; }
            return content;
        }
        internal static void Clear(Transform parent)
        {
            foreach (Transform child in parent) { child.gameObject.SetActive(false); UnityEngine.Object.Destroy(child.gameObject); }
        }

        // A five-pointed star, drawn here as the game's font has none. White,
        // for Image.color to tint; "filled" or its outline alone.
        private static Sprite star, starOutline;

        internal static Sprite Star(bool filled)
        {
            if (filled) return star != null ? star : (star = DrawStar(0));
            return starOutline != null ? starOutline : (starOutline = DrawStar(.72f));
        }

        private static Sprite DrawStar(float hollow)
        {
            const int size = 64, fine = 4;
            var texture = new Texture2D(size, size, TextureFormat.ARGB32, false) { hideFlags = HideFlags.HideAndDontSave, wrapMode = TextureWrapMode.Clamp };
            var pixels = new Color32[size * size];
            for (int y = 0; y < size; y++)
                for (int x = 0; x < size; x++)
                {
                    int inside = 0;
                    for (int i = 0; i < fine * fine; i++)
                    {
                        float px = (x + (i % fine + .5f) / fine) / size * 2 - 1, py = (y + (i / fine + .5f) / fine) / size * 2 - 1;
                        if (BrowserRules.InStar(px, py, .95f) && !(hollow > 0 && BrowserRules.InStar(px, py, .95f * hollow))) inside++;
                    }
                    pixels[y * size + x] = new Color32(255, 255, 255, (byte)(inside * 255 / (fine * fine)));
                }
            texture.SetPixels32(pixels); texture.Apply();
            return Sprite.Create(texture, new Rect(0, 0, size, size), new Vector2(.5f, .5f));
        }
    }

    // Lights up what is pointed at: a pale wash behind its text and pictures,
    // and a bright edge. A multiplied tint (Button's own) cannot be seen on
    // our dark colours. What is switched off stays dark. The wash is made when
    // the row first shows (Start), so a drop-down's line template, never shown
    // itself, can be copied as it is.
    internal sealed class Hover : MonoBehaviour, IPointerEnterHandler, IPointerExitHandler
    {
        private static readonly Color Light = new Color(.55f, .82f, 1, 1);
        private static Sprite frame;

        // Lit and dark by the wash's colour, never by switching it on and off: a picture switched on or off
        // inside a row of a list marks the whole list to be laid out again, on every row the pointer crosses.
        internal bool Lit { get { return wash != null && wash.color.a > 0; } }
        private static readonly Color Off = new Color(Light.r, Light.g, Light.b, 0);
        private Image wash;

        // Made when the row first shows, with the rest of its list's layout, not on the first pointer over it
        // (a new child in a row of a list lays the whole list out again). A drop-down's line template is
        // never shown itself, so it is still copied without one; each copy makes its own.
        private void Start() { Make(); }

        private void Make()
        {
            if (wash != null) return;
            RectTransform rect = UiKit.Node(transform, "Hover"); UiKit.Stretch(rect); rect.SetAsFirstSibling();
            rect.gameObject.AddComponent<LayoutElement>().ignoreLayout = true;
            Image image = rect.gameObject.AddComponent<Image>(); image.sprite = Frame(); image.type = Image.Type.Sliced;
            image.color = Off; image.raycastTarget = false;
            wash = image;
        }

        public void OnPointerEnter(PointerEventData data)
        {
            Selectable control = GetComponent<Selectable>();
            if (control != null && !control.IsInteractable()) return;
            Make();
            if (wash.color != Light) wash.color = Light;
        }
        public void OnPointerExit(PointerEventData data) { Dark(); }
        private void OnDisable() { Dark(); }
        private void Dark() { if (wash != null && wash.color != Off) wash.color = Off; }

        // White, for Light to tint: an edge two pixels wide round a faint middle.
        private static Sprite Frame()
        {
            if (frame != null) return frame;
            const int size = 12, edge = 2;
            var texture = new Texture2D(size, size, TextureFormat.ARGB32, false) { hideFlags = HideFlags.HideAndDontSave, wrapMode = TextureWrapMode.Clamp, filterMode = FilterMode.Point };
            var pixels = new Color32[size * size];
            for (int i = 0; i < pixels.Length; i++)
            {
                int x = i % size, y = i / size;
                bool rim = x < edge || y < edge || x >= size - edge || y >= size - edge;
                pixels[i] = new Color32(255, 255, 255, (byte)(rim ? 255 : 56));
            }
            texture.SetPixels32(pixels); texture.Apply();
            return frame = Sprite.Create(texture, new Rect(0, 0, size, size), new Vector2(.5f, .5f), 100, 0, SpriteMeshType.FullRect, Vector4.one * 4);
        }
    }

    // Clicks on, and the pointer over, a row made of several parts.
    internal sealed class Pointer : MonoBehaviour, IPointerClickHandler, IPointerEnterHandler, IPointerExitHandler
    {
        internal Action Clicked;
        internal Action<bool> Over;
        public void OnPointerClick(PointerEventData data) { if (Clicked != null && data.button == PointerEventData.InputButton.Left) Clicked(); }
        public void OnPointerEnter(PointerEventData data) { if (Over != null) Over(true); }
        public void OnPointerExit(PointerEventData data) { if (Over != null) Over(false); }
    }
}
