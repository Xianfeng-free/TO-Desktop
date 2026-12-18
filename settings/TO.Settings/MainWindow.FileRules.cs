using System.Text.Json;
using System.Text.Json.Nodes;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Media;
using Windows.Foundation;
using Windows.Storage.Pickers;

namespace TO.Settings;

public sealed partial class MainWindow
{
    [System.Text.RegularExpressions.GeneratedRegex(@"^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(\.|$)", System.Text.RegularExpressions.RegexOptions.IgnoreCase)]
    private static partial System.Text.RegularExpressions.Regex ReservedCell();

    private sealed class SortingRule
    {
        public string Name { get; set; } = "";
        public string Patterns { get; set; } = "";
    }

    private sealed class SortingConfig
    {
        public string Root { get; set; } = "";
        public bool Automatic { get; set; }
        public List<SortingRule> Cells { get; set; } = [];
    }

    private static readonly JsonSerializerOptions SortingJson = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        WriteIndented = true,
        Encoder = System.Text.Encodings.Web.JavaScriptEncoder.UnsafeRelaxedJsonEscaping
    };

    private static string SortingPath(string name) => Path.Combine(Path.GetDirectoryName(CoreClient.SettingsPath)!, name);

    private static SortingConfig SortingDefaults()
    {
        using var stream = typeof(MainWindow).Assembly.GetManifestResourceStream("organizer-defaults.json")!;
        return JsonSerializer.Deserialize<SortingConfig>(stream, SortingJson)!;
    }

    // The boxes' rules file. An earlier file kept category rules with a catch-all bucket; it
    // still reads: those categories become cells and the bucket a "*" cell.
    private static SortingConfig LoadSorting(string path)
    {
        if (!File.Exists(path))
            return SortingDefaults();
        var json = JsonNode.Parse(File.ReadAllText(path)) as JsonObject ?? throw new InvalidDataException();
        var config = new SortingConfig
        {
            Root = (string?)json["root"] ?? "",
            Automatic = (bool?)json["automatic"] ?? false,
        };
        var list = json["cells"] as JsonArray ?? json["rules"] as JsonArray ?? [];
        foreach (var node in list)
        {
            if (node is not JsonObject o) throw new InvalidDataException();
            config.Cells.Add(new SortingRule { Name = (string?)o["name"] ?? "", Patterns = (string?)o["patterns"] ?? "" });
        }
        if (json["cells"] is null && (bool?)json["fallback"] == true)
            config.Cells.Add(new SortingRule { Name = (string?)json["other"] ?? "", Patterns = "*" });
        return config;
    }

    // The organizer boxes of every display's widget layout, in file order, once per name.
    private static List<(string Name, string Size)> ReadDesktopBoxes()
    {
        var boxes = new List<(string Name, string Size)>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        if (!File.Exists(WidgetsPath)) return boxes;
        for (int attempt = 0; attempt < 3; attempt++)
        {
            try
            {
                using var fs = new FileStream(WidgetsPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
                using var reader = new StreamReader(fs);
                var root = JsonNode.Parse(reader.ReadToEnd());
                if (root?["widgets"] is not JsonArray list) return boxes;
                foreach (var e in list)
                {
                    if (e is not JsonObject o) continue;
                    string kind = ((string?)o["kind"] ?? "").ToLowerInvariant();
                    if (kind is "deskfiles" or "deskapps") kind = "deskbox"; // the two old organizer kinds are one
                    if (kind != "deskbox") continue;
                    string name = ((string?)o["groupTitle"] ?? "").Trim();
                    if (name.Length == 0) name = Loc.T("Storage box");
                    if (!seen.Add(name)) continue;
                    boxes.Add((name, ((string?)o["size"] ?? "small").ToLowerInvariant()));
                }
                return boxes;
            }
            catch (IOException) when (attempt < 2) { Thread.Sleep(20); }
            catch (IOException) { return boxes; }
            catch (UnauthorizedAccessException) { return boxes; }
            catch (JsonException) { return boxes; }
        }
        return boxes;
    }

    // One rule row per box on the desktop: keep the patterns being edited for boxes still there,
    // else take the rule the file has for that name, else start empty.
    private static void MergeCells(List<SortingRule> cells, List<(string Name, string Size)> boxes, IEnumerable<SortingRule> fileCells)
    {
        var file = new Dictionary<string, SortingRule>(StringComparer.OrdinalIgnoreCase);
        foreach (var c in fileCells)
            file.TryAdd(c.Name, c);
        var merged = new List<SortingRule>();
        foreach (var (name, _) in boxes)
        {
            var have = cells.FirstOrDefault(c => string.Equals(c.Name, name, StringComparison.OrdinalIgnoreCase))
                       ?? file.GetValueOrDefault(name);
            merged.Add(new SortingRule { Name = name, Patterns = have?.Patterns ?? "" });
        }
        cells.Clear();
        cells.AddRange(merged);
    }

    // Rule presets: one chip adds every extension of a common kind. The name is a
    // localization key; the tooltip lists the extensions the chip stands for.
    private sealed record RuleCategory(string NameKey, string[] Extensions);

    private static readonly RuleCategory[] RuleCategories =
    [
        new("Documents", ["docx", "doc", "pdf", "txt", "md", "rtf", "odt", "wps", "xps"]),
        new("Spreadsheets", ["xlsx", "xls", "csv", "ods", "et", "numbers"]),
        new("Presentations", ["pptx", "ppt", "odp", "key", "dps"]),
        new("Pictures", ["png", "jpg", "jpeg", "gif", "webp", "bmp", "tif", "tiff", "svg", "ico", "heic"]),
        new("Videos", ["mp4", "mov", "mkv", "avi", "wmv", "flv", "webm", "m4v", "mpg", "mpeg"]),
        new("Audio", ["mp3", "wav", "flac", "aac", "m4a", "ogg", "wma"]),
        new("Archives", ["zip", "rar", "7z", "tar", "gz", "bz2", "xz", "iso"]),
        new("Design files", ["dwg", "dxf", "step", "stp", "iges", "igs", "sldprt", "sldasm", "slddrw", "stl", "obj", "fbx", "blend", "skp"]),
        new("Installers", ["exe", "msi", "msix", "appx"]),
        new("Code", ["html", "htm", "css", "js", "json", "xml", "py", "cpp", "h", "cs", "java", "sh", "bat"]),
    ];

    private static IEnumerable<string> SplitPatterns(string text) =>
        text.Split([',', '，'], StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)
            .Select(CanonicalPattern)
            .Where(p => p.Length > 0);

    private static bool PatternAllowed(string p) =>
        p.Length <= 260 && p.IndexOfAny(['<', '>', ':', '"', '/', '\\', '|', '\r', '\n', '\t']) < 0;

    // Mirrors the core's reading of a rule: "docx" and ".docx" both match as "*.docx".
    private static string CanonicalPattern(string raw)
    {
        string p = raw.Trim().Trim('"', '\'').ToLowerInvariant();
        if (p.Length == 0) return "";
        if (p.Contains('*') || p.Contains('?'))
            return p;
        p = p.TrimStart('.');
        return p.Length == 0 ? "" : "*." + p;
    }

    private static string PatternLabel(string pattern) =>
        pattern == "*" ? Loc.T("All files")
        : pattern.StartsWith("*.", StringComparison.Ordinal) && pattern.IndexOfAny(['*', '?'], 2) < 0 ? pattern[1..]
        : pattern;

    // A box's patterns shown as chips: a whole preset kind collapses into one category chip,
    // any other token (an extension, or a name wildcard such as *.step / 图纸*) stays on its own.
    private sealed record RuleChip(RuleCategory? Category, string Pattern);

    private static List<RuleChip> RuleChips(string patterns)
    {
        var tokens = SplitPatterns(patterns).Where(PatternAllowed).Distinct(StringComparer.OrdinalIgnoreCase).ToList();
        var present = new HashSet<string>(tokens, StringComparer.OrdinalIgnoreCase);
        var used = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var chips = new List<RuleChip>();
        foreach (var category in RuleCategories)
        {
            string[] all = [.. category.Extensions.Select(e => "*." + e)];
            if (all.All(present.Contains) && all.All(used.Add))
                chips.Add(new RuleChip(category, ""));
        }
        foreach (string token in tokens)
        {
            if (!used.Contains(token))
                chips.Add(new RuleChip(null, token));
        }
        return chips;
    }

    private static void AddPatterns(SortingRule cell, IEnumerable<string> additions)
    {
        var tokens = SplitPatterns(cell.Patterns).ToList();
        foreach (string raw in additions)
        {
            string p = CanonicalPattern(raw);
            if (p.Length == 0 || !PatternAllowed(p) || tokens.Contains(p, StringComparer.OrdinalIgnoreCase))
                continue;
            tokens.Add(p);
        }
        cell.Patterns = string.Join(", ", tokens);
    }

    private static void RemovePatterns(SortingRule cell, IEnumerable<string> removals)
    {
        var gone = new HashSet<string>(removals.Select(CanonicalPattern), StringComparer.OrdinalIgnoreCase);
        cell.Patterns = string.Join(", ", SplitPatterns(cell.Patterns).Where(p => !gone.Contains(p)));
    }

    private readonly List<string> _renderedRuleBoxes = [];
    private Action? _refreshRuleRows;

    private void BuildFileRules(StackPanel panel)
    {
        string path = SortingPath("organizer-rules.json");
        var config = SortingDefaults();
        string loadError = "";
        try
        {
            config = LoadSorting(path);
            if (config.Cells is null || config.Cells.Any(r => r is null)) throw new InvalidDataException();
        }
        catch (Exception ex)
        {
            config = SortingDefaults();
            loadError = Loc.T("File rules cannot be loaded. Review before applying.") + " " + ex.Message;
        }
        var boxes = ReadDesktopBoxes();
        MergeCells(config.Cells, boxes, config.Cells);

        var status = new TextBlock { TextWrapping = TextWrapping.Wrap, Text = loadError };
        var root = new TextBox { Header = Loc.T("Storage folder"), Text = config.Root, HorizontalAlignment = HorizontalAlignment.Stretch };
        var auto = new ToggleSwitch { Header = Loc.T("Automatic sorting"), IsOn = config.Automatic, OnContent = Loc.T("On"), OffContent = Loc.T("Off") };
        var rows = new StackPanel { Spacing = 8 };
        var noBoxes = new TextBlock
        {
            TextWrapping = TextWrapping.Wrap,
            Text = Loc.T("No storage boxes on the desktop yet. Add one above, then set its rule here.")
        };
        var box = new StackPanel { Spacing = 12, Margin = new Thickness(4, 6, 4, 22) };
        panel.Children.Add(box);
        box.Children.Add(new TextBlock { Text = Loc.T("Storage boxes and rules"), FontSize = 18 });
        string help =
            Loc.T("Each line is one box on the desktop, and its rule applies to that box only. Matching desktop files move into <storage folder>\\<box name>; an empty rule means the box only takes what is dropped on it. A box renamed on the desktop takes its rule with it. Choose a dedicated empty folder.");
        box.Children.Add(new TextBlock { Text = help, TextWrapping = TextWrapping.Wrap });
        box.Children.Add(root);

        static Button ActionButton(string text, Action run)
        {
            var button = new Button { Content = text, MinWidth = 32, Padding = new Thickness(10, 5, 10, 5) };
            button.Click += (_, _) => run();
            return button;
        }

        static StackPanel Line(params UIElement[] children)
        {
            var line = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 8 };
            foreach (var item in children) line.Children.Add(item);
            return line;
        }

        void Apply()
        {
            try
            {
                string input = Environment.ExpandEnvironmentVariables(root.Text.Trim());
                if (!Path.IsPathFullyQualified(input)) throw new IOException(Loc.T("Enter an absolute path."));
                string folder = Path.TrimEndingDirectorySeparator(Path.GetFullPath(input));
                bool SameAs(string value) => string.Equals(folder, Path.TrimEndingDirectorySeparator(value), StringComparison.OrdinalIgnoreCase);
                if (SameAs(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory)) ||
                    SameAs(Environment.GetFolderPath(Environment.SpecialFolder.CommonDesktopDirectory)) ||
                    SameAs(Path.GetDirectoryName(path)!) || SameAs(Path.GetPathRoot(folder)!) || File.Exists(folder))
                { throw new IOException(Loc.T("Choose a separate folder outside the desktop root, drive root and settings folder.")); }

                // The rows follow the desktop's boxes: a box gone from the desktop loses its rule here.
                var now = ReadDesktopBoxes();
                MergeCells(config.Cells, now, config.Cells);
                var names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                foreach (var cell in config.Cells)
                {
                    cell.Name = cell.Name.Trim();
                    if (cell.Name.Length == 0 || cell.Name.StartsWith('.') || cell.Name.EndsWith('.') || cell.Name.EndsWith(' ') ||
                        cell.Name.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0 || ReservedCell().IsMatch(cell.Name) || !names.Add(cell.Name))
                    { throw new IOException(Loc.T("Invalid or duplicate box name.") + " " + cell.Name); }
                    cell.Patterns = string.Join(", ", SplitPatterns(cell.Patterns));
                }
                Directory.CreateDirectory(folder);
                if ((File.GetAttributes(folder) & FileAttributes.ReparsePoint) != 0) throw new IOException(Loc.T("Directory links are not supported."));
                using (new FileStream(Path.Combine(folder, ".to-" + Guid.NewGuid().ToString("N")), FileMode.CreateNew,
                    FileAccess.Write, FileShare.None, 1, FileOptions.DeleteOnClose)) { }
                config.Root = root.Text = folder;
                config.Automatic = auto.IsOn;
                var saved = new SortingConfig { Root = config.Root, Automatic = config.Automatic, Cells = [.. config.Cells.Where(c => c.Patterns.Length > 0)] };
                Directory.CreateDirectory(Path.GetDirectoryName(path)!);
                string temp = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
                try
                {
                    File.WriteAllText(temp, JsonSerializer.Serialize(saved, SortingJson));
                    File.Move(temp, path, true);
                }
                finally { File.Delete(temp); }
                status.Text = Loc.T("Rules saved. The boxes apply them right away.");
            }
            catch (Exception ex) { status.Text = Loc.T("Changes were not applied.") + " " + ex.Message; }
        }

        async void Choose()
        {
            try
            {
                var picker = new FolderPicker();
                picker.FileTypeFilter.Add("*");
                WinRT.Interop.InitializeWithWindow.Initialize(picker, WinRT.Interop.WindowNative.GetWindowHandle(this));
                var folder = await picker.PickSingleFolderAsync();
                if (folder != null) { root.Text = folder.Path; Apply(); }
            }
            catch (Exception ex) { status.Text = ex.Message; }
        }

        // The "+" chip: pick common kinds, type extensions, or match a file-name keyword.
        async void AddConditionDialog(SortingRule cell)
        {
            string boxName = cell.Name;
            var toggles = new List<(RuleCategory Category, ToggleButton Button)>();
            var categoryGrid = new Grid { ColumnSpacing = 8, RowSpacing = 8 };
            categoryGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            categoryGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            for (int i = 0; i < RuleCategories.Length; ++i)
            {
                if (i % 2 == 0)
                    categoryGrid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
                var category = RuleCategories[i];
                var button = new ToggleButton
                {
                    Content = Loc.T(category.NameKey),
                    HorizontalAlignment = HorizontalAlignment.Stretch,
                    MinWidth = 0,
                    Padding = new Thickness(8, 5, 8, 5),
                };
                ToolTipService.SetToolTip(button, string.Join("  ", category.Extensions.Select(e => "." + e)));
                Grid.SetRow(button, i / 2);
                Grid.SetColumn(button, i % 2);
                categoryGrid.Children.Add(button);
                toggles.Add((category, button));
            }

            static TextBlock Label(string text) => new()
            {
                Text = text,
                FontSize = 13,
                FontWeight = Microsoft.UI.Text.FontWeights.SemiBold,
            };

            var extBox = new TextBox { PlaceholderText = Loc.T("For example pdf, dwg, .step") };
            var modeBox = new ComboBox { Width = 136, SelectedIndex = 0 };
            modeBox.Items.Add(Loc.T("Contains"));
            modeBox.Items.Add(Loc.T("Starts with"));
            modeBox.Items.Add(Loc.T("Ends with"));
            var keywordBox = new TextBox { PlaceholderText = Loc.T("Keyword"), HorizontalAlignment = HorizontalAlignment.Stretch };
            var nameLine = new Grid { ColumnSpacing = 8 };
            nameLine.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            nameLine.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            Grid.SetColumn(modeBox, 0);
            Grid.SetColumn(keywordBox, 1);
            nameLine.Children.Add(modeBox);
            nameLine.Children.Add(keywordBox);

            var body = new StackPanel { Spacing = 10, Width = 440 };
            body.Children.Add(Label(Loc.T("Common categories")));
            body.Children.Add(categoryGrid);
            body.Children.Add(Label(Loc.T("Extensions")));
            body.Children.Add(extBox);
            body.Children.Add(Label(Loc.T("File name")));
            body.Children.Add(nameLine);

            var dialog = new ContentDialog
            {
                Title = Loc.T("Add conditions") + " · " + boxName,
                Content = new ScrollViewer
                {
                    Content = body,
                    MaxHeight = 430,
                    VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
                    HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
                },
                PrimaryButtonText = Loc.T("Add"),
                CloseButtonText = Loc.T("Cancel"),
                DefaultButton = ContentDialogButton.Primary,
            };
            if (await AskAsync(dialog) != ContentDialogResult.Primary)
                return;
            var target = config.Cells.FirstOrDefault(c => string.Equals(c.Name, boxName, StringComparison.OrdinalIgnoreCase)) ?? cell;
            var add = new List<string>();
            foreach (var (category, button) in toggles)
            {
                if (button.IsChecked == true)
                    add.AddRange(category.Extensions.Select(e => "*." + e));
            }
            foreach (string token in extBox.Text.Split([',', '，', ';', '；', '、', ' ', '\t', '\r', '\n'],
                         StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
            {
                add.Add(token);
            }
            string keyword = keywordBox.Text.Trim().Replace(",", "").Replace("，", "");
            if (keyword.Length > 0)
            {
                add.Add(modeBox.SelectedIndex switch
                {
                    1 => keyword + "*",
                    2 => "*" + keyword,
                    _ => "*" + keyword + "*",
                });
            }
            if (add.Count == 0)
                return;
            AddPatterns(target, add);
            Render();
        }

        void Render()
        {
            rows.Children.Clear();
            foreach (var cell in config.Cells)
            {
                var row = new Grid { ColumnSpacing = 10 };
                row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(140) });
                row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
                var name = new TextBlock
                {
                    Text = cell.Name,
                    VerticalAlignment = VerticalAlignment.Center,
                    TextTrimming = TextTrimming.CharacterEllipsis,
                    Margin = new Thickness(4, 0, 4, 0),
                };
                var strip = new WrapPanel { HorizontalSpacing = 6, VerticalSpacing = 6, VerticalAlignment = VerticalAlignment.Center };
                var chips = RuleChips(cell.Patterns);
                if (chips.Count == 0)
                {
                    strip.Children.Add(new TextBlock
                    {
                        Text = Loc.T("No conditions — this box only takes dropped items"),
                        Foreground = Tokens.Brush("InkTertiaryBrush"),
                        FontSize = 13,
                        VerticalAlignment = VerticalAlignment.Center,
                        Margin = new Thickness(2, 0, 4, 0),
                        TextWrapping = TextWrapping.Wrap,
                    });
                }
                foreach (var chip in chips)
                {
                    string label, tip;
                    string[] tokens;
                    if (chip.Category is { } category)
                    {
                        label = Loc.T(category.NameKey);
                        tip = string.Join("  ", category.Extensions.Select(e => "." + e));
                        tokens = [.. category.Extensions.Select(e => "*." + e)];
                    }
                    else
                    {
                        label = PatternLabel(chip.Pattern);
                        tip = chip.Pattern;
                        tokens = [chip.Pattern];
                    }
                    var text = new TextBlock
                    {
                        Text = label,
                        FontSize = 13,
                        VerticalAlignment = VerticalAlignment.Center,
                        TextTrimming = TextTrimming.CharacterEllipsis,
                        MaxWidth = 220,
                    };
                    var remove = new Button
                    {
                        Content = new FontIcon { Glyph = "\uE711", FontSize = 9 },
                        Width = 24,
                        Height = 24,
                        MinWidth = 0,
                        Padding = new Thickness(0),
                        Background = new SolidColorBrush(Microsoft.UI.Colors.Transparent),
                        BorderThickness = new Thickness(0),
                        VerticalAlignment = VerticalAlignment.Center,
                    };
                    ToolTipService.SetToolTip(remove, Loc.T("Remove"));
                    AutomationProperties.SetName(remove, Loc.T("Remove"));
                    remove.Click += (_, _) =>
                    {
                        RemovePatterns(cell, tokens);
                        Render();
                    };
                    var inner = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 2, VerticalAlignment = VerticalAlignment.Center };
                    inner.Children.Add(text);
                    inner.Children.Add(remove);
                    var pill = new Border
                    {
                        CornerRadius = new CornerRadius(14),
                        Background = Tokens.Brush("FillBrush"),
                        BorderBrush = Tokens.Brush("CardStrokeBrush"),
                        BorderThickness = new Thickness(1),
                        Height = 28,
                        Padding = new Thickness(10, 0, 2, 0),
                        Child = inner,
                    };
                    ToolTipService.SetToolTip(pill, tip);
                    strip.Children.Add(pill);
                }
                var add = new Button
                {
                    Content = "+ " + Loc.T("Add condition"),
                    Padding = new Thickness(10, 4, 10, 4),
                    MinWidth = 0,
                    Height = 28,
                    FontSize = 13,
                    CornerRadius = new CornerRadius(14),
                    VerticalAlignment = VerticalAlignment.Center,
                };
                AutomationProperties.SetName(add, Loc.T("Add condition") + ": " + cell.Name);
                add.Click += (_, _) => AddConditionDialog(cell);
                strip.Children.Add(add);
                Grid.SetColumn(name, 0);
                Grid.SetColumn(strip, 1);
                row.Children.Add(name);
                row.Children.Add(strip);
                rows.Children.Add(row);
            }
            noBoxes.Visibility = config.Cells.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        }

        _renderedRuleBoxes.Clear();
        _renderedRuleBoxes.AddRange(config.Cells.Select(c => c.Name));
        _refreshRuleRows = () =>
        {
            var now = ReadDesktopBoxes();
            if (now.Select(b => b.Name).SequenceEqual(_renderedRuleBoxes, StringComparer.OrdinalIgnoreCase)) return;
            SortingConfig file;
            try { file = LoadSorting(path); } catch { file = SortingDefaults(); }
            MergeCells(config.Cells, now, file.Cells);
            _renderedRuleBoxes.Clear();
            _renderedRuleBoxes.AddRange(config.Cells.Select(c => c.Name));
            Render();
        };

        var chooseButton = ActionButton(Loc.T("Choose folder…"), Choose);
        var resetButton = ActionButton(Loc.T("Reset storage folder"), () => { root.Text = SortingDefaults().Root; Apply(); });
        box.Children.Add(Line(chooseButton, resetButton));
        box.Children.Add(auto);
        box.Children.Add(new TextBlock
        {
            Text = Loc.T("Click + to add categories, extensions or name patterns. Leave a box empty to only take dropped items."),
            TextWrapping = TextWrapping.Wrap,
        });
        box.Children.Add(rows);
        box.Children.Add(noBoxes);
        box.Children.Add(Line(ActionButton(Loc.T("Reset rules"), () =>
            {
                var defaults = SortingDefaults();
                foreach (var cell in config.Cells)
                {
                    var d = defaults.Cells.FirstOrDefault(c => string.Equals(c.Name, cell.Name, StringComparison.OrdinalIgnoreCase));
                    cell.Patterns = d?.Patterns ?? "";
                }
                Render();
            }), ActionButton(Loc.T("Apply rules"), Apply)));
        box.Children.Add(status);
        var error = new TextBlock { TextWrapping = TextWrapping.Wrap };
        box.Children.Add(error);
        var timer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(2) };
        timer.Tick += (_, _) =>
        {
            if (_page != OrganizerPage) return;
            try
            {
                string file = SortingPath("organizer-error.txt");
                error.Text = File.Exists(file) ? File.ReadAllText(file) : "";
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        };
        box.Loaded += (_, _) => timer.Start();
        box.Unloaded += (_, _) => timer.Stop();
        auto.Toggled += (_, _) => Apply();
        Render();
    }
}

// Wraps its children left to right, starting a new line when the next one would overflow.
internal sealed partial class WrapPanel : Panel
{
    public double HorizontalSpacing { get; set; } = 6;
    public double VerticalSpacing { get; set; } = 6;

    protected override Size MeasureOverride(Size availableSize)
    {
        double lineW = 0, lineH = 0, maxW = 0, totalH = 0;
        bool hasItem = false;
        foreach (var child in Children)
        {
            child.Measure(new Size(double.PositiveInfinity, double.PositiveInfinity));
            var size = child.DesiredSize;
            double next = hasItem ? lineW + HorizontalSpacing + size.Width : size.Width;
            if (hasItem && next > availableSize.Width)
            {
                maxW = Math.Max(maxW, lineW);
                totalH += lineH + VerticalSpacing;
                lineW = size.Width;
                lineH = size.Height;
            }
            else
            {
                lineW = next;
                lineH = Math.Max(lineH, size.Height);
            }
            hasItem = true;
        }
        if (hasItem)
            maxW = Math.Max(maxW, lineW);
        return new Size(maxW, hasItem ? totalH + lineH : 0);
    }

    protected override Size ArrangeOverride(Size finalSize)
    {
        double x = 0, y = 0, lineH = 0;
        bool hasItem = false;
        foreach (var child in Children)
        {
            var size = child.DesiredSize;
            double next = hasItem ? x + HorizontalSpacing + size.Width : size.Width;
            if (hasItem && next > finalSize.Width)
            {
                x = 0;
                y += lineH + VerticalSpacing;
                lineH = 0;
                next = size.Width;
                hasItem = false;
            }
            double left = hasItem ? x + HorizontalSpacing : x;
            child.Arrange(new Rect(left, y, size.Width, size.Height));
            x = left + size.Width;
            lineH = Math.Max(lineH, size.Height);
            hasItem = true;
        }
        return finalSize;
    }
}
