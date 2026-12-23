using System.Collections.Generic;
using System.Text;

namespace Promod.Client
{
    // ShipNumbers.Of builds ship instances to calculate a fitting preview.
    // Delay the calculation until the pointer rests on a choice, then cache
    // the result by fitting. Plain C#, without Unity dependencies.
    internal sealed class PreviewDelay<T>
    {
        internal const double Seconds = .08;   // under the time a pointer rests on what it reads

        private string wanted;
        private T payload;
        private bool pending;
        private double since;

        // key: what would be shown (null: what is fitted); payload: what to work it out from.
        internal void Want(string key, T value, double now)
        {
            if (pending && key == wanted) return;   // the pointer is still on it: the wait goes on
            wanted = key; payload = value; pending = true; since = now;
        }

        // True once, when the pointer has rested on the last thing wanted for Seconds.
        internal bool Due(double now, out string key, out T value)
        {
            key = wanted; value = payload;
            if (!pending || now - since < Seconds) return false;
            pending = false;
            return true;
        }

        internal bool Pending { get { return pending; } }
        internal void Cancel() { pending = false; payload = default(T); }
    }

    // The numbers already worked out, by everything they depend on (Key).
    // Bounded: a long session never holds more than Capacity fittings.
    internal sealed class NumbersMemo<T> where T : class
    {
        internal const int Capacity = 256;
        private readonly Dictionary<string, T> known = new Dictionary<string, T>();

        internal int Count { get { return known.Count; } }

        internal T Get(string key)
        {
            T value;
            return key != null && known.TryGetValue(key, out value) ? value : null;
        }

        internal void Put(string key, T value)
        {
            if (key == null || value == null) return;
            if (known.Count >= Capacity && !known.ContainsKey(key)) known.Clear();   // rare: start again rather than track age
            known[key] = value;
        }

        internal void Clear() { known.Clear(); }

        // The hull, each kind's items by slot, the wood's two parts and the language (the labels are translated).
        internal static string Key(int hull, IList<int> modules, IList<int> books, IList<int> perks, int frame, int planking, string language)
        {
            var key = new StringBuilder(96);
            key.Append(hull).Append('|');
            Append(key, modules); Append(key, books); Append(key, perks);
            key.Append(frame).Append(',').Append(planking).Append('|').Append(language ?? "");
            return key.ToString();
        }

        private static void Append(StringBuilder key, IList<int> ids)
        {
            if (ids != null)
                for (int i = 0; i < ids.Count; i++) { if (i > 0) key.Append(','); key.Append(ids[i]); }
            key.Append('|');
        }
    }
}
