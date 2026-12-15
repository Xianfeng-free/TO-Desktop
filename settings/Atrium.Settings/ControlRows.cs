namespace Atrium.Settings;

// The control centre's optional modules in rows (controlRows); mirrors native/core/control_rows.h. A row is
// four cells wide and laid out one of five ways, each full: one wide tile, two tiles, a tile and two round
// buttons (the tile on the left or the right), or four round buttons. A module in a round place is a round
// button, in a tile's place a tile. A row with places left empty closes up as it is drawn (one module: a wide
// tile; two: two tiles; three: a tile and two buttons), so the rows always end flush.
internal enum ModuleForm { Circle, Tile, Wide }

internal sealed record ControlRow(string Layout, string[] Slots)
{
    public string Text => Layout + ":" + string.Join(",", Slots);
}

internal sealed record ControlPlace(string Id, ModuleForm Form, int Row, int Cell, int Span);

internal static class ControlRows
{
    public const int MaxRows = 8;
    public static readonly string[] Layouts = ["wide", "pair", "left", "right", "four"];
    private const string Blank = " \t\r\n\v\f";

    public static ModuleForm[] Forms(string layout) => layout switch
    {
        "wide" => [ModuleForm.Wide],
        "pair" => [ModuleForm.Tile, ModuleForm.Tile],
        "left" => [ModuleForm.Tile, ModuleForm.Circle, ModuleForm.Circle],
        "right" => [ModuleForm.Circle, ModuleForm.Circle, ModuleForm.Tile],
        "four" => [ModuleForm.Circle, ModuleForm.Circle, ModuleForm.Circle, ModuleForm.Circle],
        _ => [],
    };

    private static int Span(ModuleForm f) => f == ModuleForm.Wide ? 4 : f == ModuleForm.Tile ? 2 : 1;

    // "left:stage,darkmode," -> (left, [stage, darkmode, ""]), as given.
    public static ControlRow Parse(string text)
    {
        string t = text.Trim(Blank.ToCharArray());
        int colon = t.IndexOf(':');
        string layout = (colon < 0 ? t : t[..colon]).Trim(Blank.ToCharArray());
        if (colon < 0) return new ControlRow(layout, []);
        return new ControlRow(layout, [.. t[(colon + 1)..].Split(',').Select(s => s.Trim(Blank.ToCharArray()))]);
    }

    // Known layouts only (at most MaxRows), each with as many places as it has; a place holds a known module or
    // nothing, each module once (night light, which was, is dark mode now). As NormalizeControlRows.
    public static List<string> Normalize(IEnumerable<string> rows)
    {
        var kept = new List<string>();
        var used = new HashSet<string>(StringComparer.Ordinal);
        foreach (string text in rows)
        {
            var row = Parse(text);
            int places = Forms(row.Layout).Length;
            if (places == 0) continue;
            string[] slots = new string[places];
            for (int i = 0; i < places; i++)
            {
                string id = i < row.Slots.Length ? row.Slots[i] : "";
                if (id == "nightlight") id = "darkmode";
                slots[i] = BarSettings.ControlModuleIds.Contains(id) && used.Add(id) ? id : "";
            }
            kept.Add(new ControlRow(row.Layout, slots).Text);
            if (kept.Count == MaxRows) break;
        }
        return kept;
    }

    // The rows of the list the control centre had before (controlModules): two tiles a row, one left alone wide.
    public static List<string> FromModules(IEnumerable<string> modules)
    {
        var known = new List<string>();
        foreach (string raw in modules)
        {
            string id = raw.Trim(Blank.ToCharArray());
            if (id == "nightlight") id = "darkmode";
            if (BarSettings.ControlModuleIds.Contains(id) && !known.Contains(id)) known.Add(id);
        }
        var rows = new List<string>();
        for (int i = 0; i < known.Count && rows.Count < MaxRows; i += 2)
            rows.Add(i + 1 < known.Count ? $"pair:{known[i]},{known[i + 1]}" : $"wide:{known[i]}");
        return rows;
    }

    // The modules' places, the rows closed up (as PlaceControlRows); rowCount: the rows drawn.
    public static List<ControlPlace> Place(IEnumerable<string> rows, out int rowCount)
    {
        var places = new List<ControlPlace>();
        int drawn = 0;
        foreach (string text in rows)
        {
            var row = Parse(text);
            var forms = Forms(row.Layout);
            var ids = row.Slots.Take(forms.Length).Where(id => id.Length > 0).ToList();
            if (ids.Count == 0) continue;
            if (ids.Count < forms.Length) forms = Forms(ids.Count == 1 ? "wide" : ids.Count == 2 ? "pair" : "left");
            int cell = 0;
            for (int i = 0; i < ids.Count; i++)
            {
                places.Add(new ControlPlace(ids[i], forms[i], drawn, cell, Span(forms[i])));
                cell += Span(forms[i]);
            }
            drawn++;
        }
        rowCount = drawn;
        return places;
    }
}
