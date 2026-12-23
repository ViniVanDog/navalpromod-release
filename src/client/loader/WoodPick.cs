using System;
using System.Collections.Generic;
using System.Linq;
using UnityEngine;
using UnityEngine.EventSystems;
using UnityEngine.UI;

namespace Promod.Client
{
    // The wood drop-down: one line per pair of frame and planking
    // (OfficialLoadouts.Woods), in the Captain tab and in the lobby. Every
    // ship has a wood; pointing at a line can preview it.
    internal sealed class WoodPick
    {
        private const float LineHeight = 29;
        private readonly Dropdown pick;
        private readonly List<string> keys;
        private bool filling;

        // preview: the build pointed at, null when none is (or leave it out).
        internal WoodPick(Transform parent, Action<string> chosen, Action<string> preview)
        {
            keys = OfficialLoadouts.Woods.Select(wood => wood.Key).OrderBy(key => OfficialLoadouts.WoodPlace(key)).ToList();
            pick = UiKit.Choice(parent, "Wood", "", delegate(int at) { if (!filling && at < keys.Count) chosen(keys[at]); });
            pick.captionText.fontSize = pick.itemText.fontSize;
            // All of it in view at once, and short enough to leave the ship's numbers in sight.
            RectTransform line = (RectTransform)pick.itemText.transform.parent;
            line.sizeDelta = new Vector2(0, LineHeight); ((RectTransform)line.parent).sizeDelta = new Vector2(0, LineHeight);
            pick.template.sizeDelta = new Vector2(0, keys.Count * LineHeight);
            if (preview == null) return;
            pick.gameObject.AddComponent<PickHover>().Over = delegate(int at) { preview(at >= 0 && at < keys.Count ? keys[at] : null); };
            pick.itemText.transform.parent.gameObject.AddComponent<PickLine>();
        }

        internal Dropdown Pick { get { return pick; } }

        internal void Show(string key)
        {
            OfficialLoadouts.Wood wood = OfficialLoadouts.WoodOf(key);
            if (wood == null) return;
            filling = true;
            if (pick.options.Count == 0 && ItemTemplateDB.Instance != null) pick.AddOptions(keys.Select(each => Name(each)).ToList());
            pick.value = keys.IndexOf(wood.Key); pick.RefreshShownValue();
            filling = false;
        }

        // The game's names of the two, the only name a build has on screen.
        internal static string Name(string key)
        {
            OfficialLoadouts.Wood wood = OfficialLoadouts.WoodOf(key);
            return Item(wood.Frame) + " / " + Item(wood.Planking);
        }

        // Under a ship's name in the lobby's lists; nothing for a wood this client doesn't know.
        internal static string Tag(string key) { return OfficialLoadouts.IsWood(key) && ItemTemplateDB.Instance != null ? Name(key) : ""; }

        private static string Item(int id)
        {
            ItemTemplate item = ItemTemplateDB.Instance.GetItemTemplate(id);
            return item != null ? item.Name : id.ToString();
        }
    }

    // On a drop-down: told which of its lines is pointed at, -1 for none.
    internal sealed class PickHover : MonoBehaviour { internal Action<int> Over; }

    // On a drop-down's line template: Unity copies it for each line and names
    // the copy "Item 3: text". A copy carries no delegate, so it asks the
    // drop-down it hangs under.
    internal sealed class PickLine : MonoBehaviour, IPointerEnterHandler, IPointerExitHandler
    {
        private PickHover told;

        public void OnPointerEnter(PointerEventData data)
        {
            told = GetComponentInParent<PickHover>();
            if (told != null) told.Over(BrowserRules.PickedLine(name));
        }
        public void OnPointerExit(PointerEventData data) { Left(); }
        private void OnDisable() { Left(); }   // the list closed
        private void Left() { if (told != null) told.Over(-1); told = null; }
    }
}
