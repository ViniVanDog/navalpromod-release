using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using Ionic.Zip;
using Newtonsoft.Json.Linq;
using UnityEngine;
using UnityEngine.UI;

namespace Promod.Client
{
    // Presentation exported from ShipEquipmentUUI in the owned port scene.
    // No port MonoBehaviour, inventory operation or serialized event is run.
    internal sealed class PromodPortPresentation : IDisposable
    {
        internal JObject Layout;
        internal RectTransform Root;
        internal readonly Dictionary<int, GameObject> Objects = new Dictionary<int, GameObject>();
        private readonly List<UnityEngine.Object> assets = new List<UnityEngine.Object>();

        internal static Vector2 V2(JToken value) { return new Vector2((float)value["x"], (float)value["y"]); }
        private static Color Tint(JToken value) { return new Color((float)value["r"], (float)value["g"], (float)value["b"], (float)value["a"]); }
        private static byte[] Bytes(ZipEntry entry)
        {
            using (MemoryStream stream = new MemoryStream()) { entry.Extract(stream); return stream.ToArray(); }
        }

        // Promod.PortEquipment.zip (ShipEquipmentUUI) or Promod.PortPerks.zip
        // (PerksPanelUUI), both from tools/promod/export_equipment_ui.py.
        // Exported on the player's machine into NAPromod/ui/ (no game art ships
        // with Promod); a build may also embed them.
        internal void Load(Transform parent, string name = "Promod.PortEquipment.zip")
        {
            using (Stream resource = Ui.Open(name))
            {
                if (resource == null) throw new InvalidOperationException("the port interface was not exported (" + Ui.Folder + ")");
                using (ZipFile zip = ZipFile.Read(resource))
                {
                    Layout = JObject.Parse(System.Text.Encoding.UTF8.GetString(Bytes(zip["layout.json"])));
                    Dictionary<string, Sprite> sprites = new Dictionary<string, Sprite>();
                    foreach (JProperty item in ((JObject)Layout["sprites"]).Properties())
                    {
                        Texture2D texture = new Texture2D(2, 2, TextureFormat.ARGB32, false);
                        texture.LoadImage(Bytes(zip[item.Name + ".png"])); assets.Add(texture);
                        JToken border = item.Value["border"];
                        Sprite sprite = Sprite.Create(texture, new Rect(0, 0, texture.width, texture.height),
                            new Vector2(.5f, .5f), (float)item.Value["ppu"], 0, SpriteMeshType.FullRect,
                            new Vector4((float)border[0], (float)border[1], (float)border[2], (float)border[3]));
                        assets.Add(sprite); sprites[item.Name] = sprite;
                    }
                    foreach (JToken node in Layout["nodes"])
                    {
                        GameObject host = new GameObject((string)node["name"], typeof(RectTransform));
                        host.SetActive(false); Objects[(int)node["id"]] = host;
                        Transform owner = node["parent"].Type == JTokenType.Null ? parent : Objects[(int)node["parent"]].transform;
                        host.transform.SetParent(owner, false);
                        RectTransform rect = (RectTransform)host.transform; JToken r = node["rect"];
                        rect.anchorMin = V2(r["m_AnchorMin"]); rect.anchorMax = V2(r["m_AnchorMax"]);
                        rect.pivot = V2(r["m_Pivot"]); rect.sizeDelta = V2(r["m_SizeDelta"]);
                        rect.anchoredPosition = V2(r["m_AnchoredPosition"]);
                        JToken scale = r["m_LocalScale"], rotation = r["m_LocalRotation"];
                        rect.localScale = new Vector3((float)scale["x"], (float)scale["y"], (float)scale["z"]);
                        rect.localRotation = new Quaternion((float)rotation["x"], (float)rotation["y"], (float)rotation["z"], (float)rotation["w"]);
                        foreach (JToken graphic in node["graphics"]) Draw(host, graphic, node, sprites);
                    }
                    Root = (RectTransform)Objects[(int)Layout["root"]].transform;
                    Root.anchorMin = Root.anchorMax = new Vector2(.5f, .5f); Root.pivot = new Vector2(.5f, .5f);
                    Root.anchoredPosition = Vector2.zero;
                    foreach (JToken node in Layout["nodes"])
                    {
                        GameObject host = Objects[(int)node["id"]];
                        foreach (JToken graphic in node["graphics"]) BindScrolling(host, graphic);
                        host.SetActive((bool)node["active"]);
                        if (host.name.IndexOf("Close", StringComparison.OrdinalIgnoreCase) >= 0) host.SetActive(false);
                    }
                    Root.gameObject.SetActive(true);
                }
            }
        }

        private void Draw(GameObject host, JToken graphic, JToken node, Dictionary<string, Sprite> sprites)
        {
            string kind = (string)graphic["type"]; JToken data = graphic["data"];
            if (kind == "Image")
            {
                Image image = host.AddComponent<Image>(); image.color = Tint(data["m_Color"]); image.raycastTarget = false;
                string sprite = (string)data["sprite"]; if (!string.IsNullOrEmpty(sprite)) image.sprite = sprites[sprite];
                image.enabled = data.Value<bool>("m_Enabled");
                image.type = (Image.Type)(int)data["m_Type"]; image.preserveAspect = (bool)data["m_PreserveAspect"];
                image.fillCenter = (bool)data["m_FillCenter"];
            }
            else if (kind == "Text")
            {
                Text text = host.AddComponent<Text>(); JToken f = data["m_FontData"];
                string fontName = data.Value<string>("fontName");
                text.font = Resources.FindObjectsOfTypeAll<Font>().FirstOrDefault(font => font.name == fontName)
                    ?? Resources.Load<Font>("fonts/" + fontName) ?? Ui.PanelFont();
                text.enabled = data.Value<bool>("m_Enabled");
                text.fontSize = (int)f["m_FontSize"];
                text.resizeTextForBestFit = f.Value<bool>("m_BestFit");
                text.resizeTextMinSize = (int)f["m_MinSize"]; text.resizeTextMaxSize = (int)f["m_MaxSize"];
                text.fontStyle = (FontStyle)(int)f["m_FontStyle"]; text.alignment = (TextAnchor)(int)f["m_Alignment"];
                text.color = Tint(data["m_Color"]); text.lineSpacing = (float)f["m_LineSpacing"];
                text.supportRichText = (bool)f["m_RichText"];
                text.horizontalOverflow = (HorizontalWrapMode)(int)f["m_HorizontalOverflow"];
                text.verticalOverflow = (VerticalWrapMode)(int)f["m_VerticalOverflow"]; text.raycastTarget = false;
                text.text = (string)data["m_Text"];
                string term = (string)node["term"];
                if (!string.IsNullOrEmpty(term)) text.text = LocalizationHelper.GetTranslation(term);
            }
            else if (kind == "VerticalLayoutGroup" || kind == "HorizontalLayoutGroup")
            {
                HorizontalOrVerticalLayoutGroup group = kind == "VerticalLayoutGroup"
                    ? (HorizontalOrVerticalLayoutGroup)host.AddComponent<VerticalLayoutGroup>() : host.AddComponent<HorizontalLayoutGroup>();
                JToken p = data["m_Padding"];
                group.padding = new RectOffset((int)p["m_Left"], (int)p["m_Right"], (int)p["m_Top"], (int)p["m_Bottom"]);
                group.childAlignment = (TextAnchor)(int)data["m_ChildAlignment"]; group.spacing = (float)data["m_Spacing"];
                group.childForceExpandWidth = (bool)data["m_ChildForceExpandWidth"];
                group.childForceExpandHeight = (bool)data["m_ChildForceExpandHeight"];
                group.childControlWidth = data.Value<bool?>("m_ChildControlWidth") ?? true;
                group.childControlHeight = data.Value<bool?>("m_ChildControlHeight") ?? true;
            }
            else if (kind == "GridLayoutGroup")
            {
                GridLayoutGroup group = host.AddComponent<GridLayoutGroup>();
                group.cellSize = V2(data["m_CellSize"]); group.spacing = V2(data["m_Spacing"]);
                group.constraint = (GridLayoutGroup.Constraint)(int)data["m_Constraint"];
                group.constraintCount = (int)data["m_ConstraintCount"];
            }
            else if (kind == "ContentSizeFitter")
            {
                ContentSizeFitter fitter = host.AddComponent<ContentSizeFitter>();
                fitter.horizontalFit = (ContentSizeFitter.FitMode)(int)data["m_HorizontalFit"];
                fitter.verticalFit = (ContentSizeFitter.FitMode)(int)data["m_VerticalFit"];
            }
            else if (kind == "LayoutElement")
            {
                LayoutElement element = host.AddComponent<LayoutElement>();
                element.minWidth = (float)data["m_MinWidth"]; element.minHeight = (float)data["m_MinHeight"];
                element.preferredWidth = (float)data["m_PreferredWidth"]; element.preferredHeight = (float)data["m_PreferredHeight"];
                element.flexibleWidth = (float)data["m_FlexibleWidth"]; element.flexibleHeight = (float)data["m_FlexibleHeight"];
                element.ignoreLayout = (bool)data["m_IgnoreLayout"];
            }
            else if (kind == "Mask")
            {
                if (!(bool)data["m_ShowMaskGraphic"])
                    host.AddComponent<RectMask2D>().enabled = data.Value<bool>("m_Enabled");
                else host.AddComponent<Mask>().enabled = data.Value<bool>("m_Enabled");
            }
            else if (kind == "RectMask2D") host.AddComponent<RectMask2D>().enabled = data.Value<bool>("m_Enabled");
            else if (kind == "CanvasGroup")
            {
                CanvasGroup group = host.AddComponent<CanvasGroup>(); group.alpha = (float)data["m_Alpha"];
                group.interactable = (bool)data["m_Interactable"]; group.blocksRaycasts = (bool)data["m_BlocksRaycasts"];
                group.ignoreParentGroups = (bool)data["m_IgnoreParentGroups"];
            }
            else if (kind == "ScrollRect")
            {
                ScrollRect scroll = host.AddComponent<ScrollRect>();
                scroll.enabled = data.Value<bool>("m_Enabled");
                scroll.horizontal = (bool)data["m_Horizontal"]; scroll.vertical = (bool)data["m_Vertical"];
                scroll.movementType = (ScrollRect.MovementType)(int)data["m_MovementType"];
                scroll.elasticity = (float)data["m_Elasticity"]; scroll.inertia = (bool)data["m_Inertia"];
                scroll.decelerationRate = (float)data["m_DecelerationRate"];
                scroll.scrollSensitivity = (float)data["m_ScrollSensitivity"];
                scroll.horizontalScrollbarVisibility = (ScrollRect.ScrollbarVisibility)(int)data["m_HorizontalScrollbarVisibility"];
                scroll.verticalScrollbarVisibility = (ScrollRect.ScrollbarVisibility)(int)data["m_VerticalScrollbarVisibility"];
                scroll.horizontalScrollbarSpacing = (float)data["m_HorizontalScrollbarSpacing"];
                scroll.verticalScrollbarSpacing = (float)data["m_VerticalScrollbarSpacing"];
                Image target = host.GetComponent<Image>(); if (target != null) target.raycastTarget = true;
            }
            else if (kind == "Scrollbar")
            {
                Scrollbar bar = host.AddComponent<Scrollbar>(); bar.transition = Selectable.Transition.None;
                bar.enabled = data.Value<bool>("m_Enabled"); bar.interactable = (bool)data["m_Interactable"];
                bar.direction = (Scrollbar.Direction)(int)data["m_Direction"];
                bar.numberOfSteps = (int)data["m_NumberOfSteps"];
                bar.size = (float)data["m_Size"]; bar.value = (float)data["m_Value"];
            }
        }

        private T Reference<T>(JToken id) where T : Component
        {
            GameObject host;
            return id != null && id.Type == JTokenType.Integer && Objects.TryGetValue((int)id, out host)
                ? host.GetComponent<T>() : null;
        }

        private void BindScrolling(GameObject host, JToken graphic)
        {
            JToken data = graphic["data"];
            if ((string)graphic["type"] == "Mask" && !(bool)data["m_ShowMaskGraphic"])
            {
                // The native viewport sprite is nearly transparent too. Keep
                // its invisible, raycastable surface, using rectangular
                // clipping instead of sampling that texture for a stencil.
                Image image = host.GetComponent<Image>(); if (image != null) image.color = Color.clear;
            }
            else if ((string)graphic["type"] == "ScrollRect")
            {
                ScrollRect scroll = host.GetComponent<ScrollRect>();
                scroll.content = Reference<RectTransform>(data["m_Content"]);
                scroll.viewport = Reference<RectTransform>(data["m_Viewport"]);
                scroll.horizontalScrollbar = Reference<Scrollbar>(data["m_HorizontalScrollbar"]);
                scroll.verticalScrollbar = Reference<Scrollbar>(data["m_VerticalScrollbar"]);
                if (scroll.viewport != null)
                {
                    Image target = scroll.viewport.GetComponent<Image>(); if (target != null) target.raycastTarget = true;
                }
            }
            else if ((string)graphic["type"] == "Scrollbar")
            {
                Scrollbar bar = host.GetComponent<Scrollbar>();
                bar.handleRect = Reference<RectTransform>(data["m_HandleRect"]);
                bar.targetGraphic = Reference<Image>(data["m_TargetGraphic"]);
                if (bar.targetGraphic != null) bar.targetGraphic.raycastTarget = true;
                Image target = host.GetComponent<Image>(); if (target != null) target.raycastTarget = true;
            }
        }

        internal GameObject Binding(string name)
        {
            JToken id = Layout["bindings"][name]; GameObject host;
            return id != null && id.Type == JTokenType.Integer && Objects.TryGetValue((int)id, out host) ? host : null;
        }
        internal void Label(string name, string value)
        {
            GameObject host = Binding(name); if (host != null && host.GetComponent<Text>() != null) host.GetComponent<Text>().text = value;
        }
        public void Dispose()
        {
            if (Root != null) UnityEngine.Object.Destroy(Root.gameObject);
            foreach (UnityEngine.Object asset in assets) if (asset != null) UnityEngine.Object.Destroy(asset);
            assets.Clear();
        }
    }

    internal sealed class PromodPortShipInfo : BaseShipInfoUUI
    {
        internal void Bind(PromodPortPresentation view)
        {
            foreach (FieldInfo field in typeof(BaseShipInfoUUI).GetFields(BindingFlags.Instance | BindingFlags.Public))
            {
                GameObject host = view.Binding(field.Name);
                if (host == null) continue;
                if (field.FieldType == typeof(GameObject)) field.SetValue(this, host);
                else if (typeof(Component).IsAssignableFrom(field.FieldType)) field.SetValue(this, host.GetComponent(field.FieldType));
            }
            ParseShipInfoElements();
        }
        internal void Show(ShipTemplate template, JObject values, OfficialLoadouts.Wood wood)
        {
            // A preview must not match PlayerInformation.CurrentShipItemId (0
            // before world login), which enables inventory/perk calculations.
            Items.Ship ship = new Items.Ship { Id = -1, TemplateId = template.Id, Stack = 1,
                Items = new long[template.TotalItemSlots()], PersistentSlots = values["modules"].Count(),
                PersistentModuleSlots = values["books"].Count() };
            ship.Status.SetToFull();
            if (wood != null && template.HiddenModulesCount >= 2)
            {
                ship.Items[template.getFirstHiddenModuleSlot()] = wood.Frame;
                ship.Items[template.getFirstHiddenModuleSlot() + 1] = wood.Planking;
            }
            for (int i = 0; i < values["modules"].Count(); i++) ship.Items[template.getFirstPersistentModuleSlot() + i] = (long)values["modules"][i];
            for (int i = 0; i < values["books"].Count(); i++) ship.Items[template.getFirstUpgradeModuleSlot() + i] = (long)values["books"][i];
            BuildShipInfo(ship, null, template, true); RebuildInfoLayout();
        }
    }
}
