using UnityEngine;
using UnityEngine.EventSystems;
using UnityEngine.UI;

namespace Promod.Client
{
    // A plain hover tooltip for screens the stock TooltipWindowUUI does not
    // reach (it lives in the in-game window system, not the login screen).
    // One shared box on the hovered element's root canvas, drawn last.
    public sealed class HoverTip : MonoBehaviour, IPointerEnterHandler, IPointerExitHandler
    {
        private const float Width = 320f;
        private const float Padding = 8f;

        public string Text;
        public Font Font;

        private static RectTransform box;
        private static UnityEngine.UI.Text label;
        private static HoverTip showing;

        public static HoverTip Attach(GameObject target, string text, Font font)
        {
            if (target == null) return null;
            HoverTip tip = target.GetComponent<HoverTip>() ?? target.AddComponent<HoverTip>();
            tip.Text = text;
            tip.Font = font;
            // Hover needs a raycast target; a label's Text is one by default.
            Graphic graphic = target.GetComponent<Graphic>();
            if (graphic != null) graphic.raycastTarget = true;
            return tip;
        }

        public void OnPointerEnter(PointerEventData eventData)
        {
            Canvas canvas = GetComponentInParent<Canvas>();
            if (canvas == null || string.IsNullOrEmpty(Text)) return;
            Canvas root = canvas.rootCanvas;
            if (box == null || box.parent != root.transform) Build(root.transform);
            label.font = Font != null ? Font : label.font;
            label.text = Text;
            box.SetAsLastSibling();
            box.gameObject.SetActive(true);
            // The wrapped height at the box's inner width, asked of the text itself: forcing every canvas
            // to update (as before) laid out the whole screen on each row the pointer entered.
            TextGenerationSettings wrap = label.GetGenerationSettings(new Vector2(Width - Padding * 2f, 0f));
            float height = label.cachedTextGeneratorForLayout.GetPreferredHeight(Text, wrap) / label.pixelsPerUnit;
            box.sizeDelta = new Vector2(Width, height + Padding * 2f);
            Vector3 world;
            RectTransform rootRect = (RectTransform)root.transform;
            Camera camera = root.renderMode == RenderMode.ScreenSpaceOverlay ? null : root.worldCamera;
            if (RectTransformUtility.ScreenPointToWorldPointInRectangle(rootRect,
                    eventData.position + new Vector2(16f, -16f), camera, out world))
            {
                box.position = world;
                Vector3 local = box.localPosition;
                // Equipment can be chosen in the last column or bottom row.
                // Keep the complete tooltip inside the canvas at either edge.
                local.x = Mathf.Clamp(local.x, rootRect.rect.xMin,
                    Mathf.Max(rootRect.rect.xMin, rootRect.rect.xMax - box.rect.width));
                local.y = Mathf.Clamp(local.y, Mathf.Min(rootRect.rect.yMax,
                    rootRect.rect.yMin + box.rect.height), rootRect.rect.yMax);
                box.localPosition = local;
            }
            showing = this;
        }

        public void OnPointerExit(PointerEventData eventData)
        {
            Hide(this);
        }

        private void OnDisable()
        {
            Hide(this);
        }

        private static void Hide(HoverTip tip)
        {
            if (showing != tip) return;
            showing = null;
            if (box != null) box.gameObject.SetActive(false);
        }

        private static void Build(Transform root)
        {
            GameObject host = new GameObject("PlayerNations HoverTip", typeof(RectTransform));
            host.transform.SetParent(root, false);
            box = (RectTransform)host.transform;
            box.pivot = new Vector2(0f, 1f);
            Image background = host.AddComponent<Image>();
            background.color = new Color(0.10f, 0.08f, 0.06f, 0.96f);
            background.raycastTarget = false;
            Outline outline = host.AddComponent<Outline>();
            outline.effectColor = new Color(0.62f, 0.50f, 0.30f, 1f);
            GameObject textHost = new GameObject("Text", typeof(RectTransform));
            textHost.transform.SetParent(host.transform, false);
            label = textHost.AddComponent<UnityEngine.UI.Text>();
            label.fontSize = 17;
            label.color = new Color(0.95f, 0.91f, 0.82f, 1f);
            label.horizontalOverflow = HorizontalWrapMode.Wrap;
            label.verticalOverflow = VerticalWrapMode.Overflow;
            label.raycastTarget = false;
            label.supportRichText = false;   // names from the server: no tag of theirs opens
            RectTransform rect = label.rectTransform;
            rect.anchorMin = Vector2.zero;
            rect.anchorMax = Vector2.one;
            rect.offsetMin = new Vector2(Padding, Padding);
            rect.offsetMax = new Vector2(-Padding, -Padding);
            host.SetActive(false);
        }
    }
}
