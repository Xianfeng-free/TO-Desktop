using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.Foundation;
using Windows.UI;

namespace TO.Settings;

// Page 20 uses the normal widget preview and the file organizer settings.
public sealed partial class MainWindow
{
    private const int OrganizerPage = 20;

    private StackPanel? _orgMain, _orgSide;
    private ToggleTile? _orgSwitch;
    private Border? _orgStage, _orgOffNote;
    private Canvas? _orgMap;
    private Image? _orgBar;
    private TextBlock? _orgCaption;
    private Button? _orgWidgetsButton;
    private FileSystemWatcher? _orgWatcher;
    private bool _orgRetryPending;
    private readonly List<MapCard> _orgCards = [];
    private int _orgBoxes;
    private TextBlock? _orgHint;
    private ResponsiveGrid? _orgGallery;

    private void ShowOrganizerGallery()
    {
        if (_orgGallery == null) return;
        if (_orgGallery.Children.Count == 0)
        {
            WidgetChoice[] choices =
            [
                new("deskbox", "small", Loc.T("Storage box"), Loc.T("Nine items at a glance, in its own folder"), "Desktop"),
                new("deskbox", "medium", Loc.T("Storage box"), Loc.T("Files, shortcuts and folders dropped here move into its folder"), "Desktop"),
                new("deskbox", "large", Loc.T("Storage box"), Loc.T("A full shelf of files, in its own folder"), "Desktop"),
            ];
            foreach (var choice in choices) _orgGallery.Children.Add(GalleryCard(choice));
        }
        else
        {
            RefreshGallery();
        }
        UpdateGallery();
    }

    private StackPanel OrganizerMain()
    {
        BuildOrganizer();
        return _orgMain!;
    }

    private StackPanel OrganizerSidePanel()
    {
        BuildOrganizer();
        return _orgSide!;
    }

    private void BuildOrganizer()
    {
        if (_orgMain != null) return;
        _orgMap = new Canvas { IsHitTestVisible = false };
        _orgOffNote = new Border
        {
            CornerRadius = new CornerRadius(14),
            Background = new SolidColorBrush(Color.FromArgb(0xB3, 0x10, 0x12, 0x1C)),
            Padding = new Thickness(18, 10, 18, 10),
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center,
            Visibility = Visibility.Collapsed,
            Child = new TextBlock
            {
                Text = Loc.T("The desktop organizer is off"),
                FontSize = 15,
                FontFamily = (FontFamily)Application.Current.Resources["TitleFont"],
                Foreground = new SolidColorBrush(Color.FromArgb(0xF2, 0xFF, 0xFF, 0xFF)),
            },
        };
        var stageContent = new Grid();
        stageContent.Children.Add(_orgMap);
        stageContent.Children.Add(_orgOffNote);
        stageContent.Children.Add(new Border
        {
            CornerRadius = new CornerRadius(24),
            BorderThickness = new Thickness(1),
            BorderBrush = new SolidColorBrush(Color.FromArgb(0x26, 255, 255, 255)),
            IsHitTestVisible = false,
        });
        _orgStage = new Border
        {
            Height = 220,
            CornerRadius = new CornerRadius(24),
            Background = PhotoBrush(),
            Child = stageContent,
        };
        _orgStage.SizeChanged += (_, e) =>
        {
            if (_windowLoaded && _page == OrganizerPage && Math.Abs(e.NewSize.Width - e.PreviousSize.Width) > 0.5) ShowOrganizerMap();
        };
        _orgCaption = new TextBlock
        {
            Style = (Style)Application.Current.Resources["FootnoteStyle"],
            Foreground = Tokens.Brush("InkSecondaryBrush"),
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(4, 0, 4, 0),
        };
        _orgMain = new StackPanel { Visibility = Visibility.Collapsed, Spacing = 12 };
        _orgMain.Children.Add(_orgStage);
        _orgMain.Children.Add(_orgCaption);
        _orgMain.Children.Add(new TextBlock
        {
            Text = Loc.T("Add widgets"),
            Style = (Style)Application.Current.Resources["SectionStyle"],
        });
        _orgGallery = new ResponsiveGrid { MinCellWidth = 180, Gap = 12 };
        _orgMain.Children.Add(_orgGallery);
        _orgHint = new TextBlock
        {
            Style = (Style)Application.Current.Resources["FootnoteStyle"],
            TextWrapping = TextWrapping.Wrap,
            Visibility = Visibility.Collapsed,
        };
        _orgMain.Children.Add(_orgHint);
        BuildFileRules(_orgMain);
        int at = CenterStack.Children.IndexOf(MainIme) + 1;
        CenterStack.Children.Insert(at, _orgMain);

        _orgSwitch = new ToggleTile
        {
            Title = Loc.T("Desktop organizer"),
            SwitchName = Loc.T("Turn on the desktop organizer"),
            Flat = true,
            Note = Loc.T("Each box files the desktop items, shortcuts and folders dropped on it into its own folder."),
        };
        _orgSwitch.Toggled += (_, _) =>
        {
            if (_loading || _orgSwitch == null) return;
            CurrentSettings.DesktopOrganizer = _orgSwitch.IsOn;
            UpdateGallery();
            Changed();
        };
        _orgWidgetsButton = new Button
        {
            Content = Loc.T("Open widget settings"),
            HorizontalAlignment = HorizontalAlignment.Left,
            Margin = new Thickness(4, 0, 0, 0),
        };
        AutomationProperties.SetName(_orgWidgetsButton, Loc.T("Open widget settings"));
        _orgWidgetsButton.Click += (_, _) => SelectPage(4);
        _orgSide = Side("Desktop organizer", _orgSwitch, _orgWidgetsButton);
        InspectorStack.Children.Add(_orgSide);
        _orgSide.RegisterPropertyChangedCallback(UIElement.VisibilityProperty, (_, _) =>
        {
            if (_orgSide!.Visibility == Visibility.Visible) LoadOrganizer();
        });
    }

    // The desktop as the core lays it out: the wallpaper, the organizer's boxes at the cells they
    // occupy in widgets.json, their glass rendered over the picture, the bar along its edge for scale.
    private void ShowOrganizerMap()
    {
        if (!_windowLoaded || _session.Closed || _orgStage == null || _orgMap == null) return;
        if (_orgWatcher == null && Directory.Exists(Path.GetDirectoryName(WidgetsPath)))
        {
            // The core rewrites the file when a box is moved, resized, added or removed.
            _orgWatcher = new FileSystemWatcher(Path.GetDirectoryName(WidgetsPath)!, "widgets.json")
            {
                NotifyFilter = NotifyFilters.LastWrite | NotifyFilters.FileName | NotifyFilters.Size,
                EnableRaisingEvents = true,
            };
            void Refresh()
            {
                DispatcherQueue.TryEnqueue(() =>
                {
                    if (_session.Closed || _page != OrganizerPage) return;
                    ShowOrganizerMap();
                    _refreshRuleRows?.Invoke();
                });
            }
            _orgWatcher.Changed += (_, _) => Refresh();
            _orgWatcher.Created += (_, _) => Refresh();
            _orgWatcher.Renamed += (_, _) => Refresh();
        }

        var displays = DesktopDisplay.Read();
        var display = displays.FirstOrDefault(d => d.Id == CurrentSettings.DesktopDisplay)
            ?? displays.FirstOrDefault(d => d.Primary)
            ?? displays.FirstOrDefault();
        if (!TryReadWidgets(display?.Id, out var rawAll))
        {
            ScheduleOrganizerRetry();
            return;
        }
        double workW = display is { WorkWidth: > 0, WorkHeight: > 0, Scale: > 0 } ? display.WorkWidth / display.Scale : 1920;
        double workH = display is { WorkWidth: > 0, WorkHeight: > 0, Scale: > 0 } ? display.WorkHeight / display.Scale : 1032;
        double waLeft = 0, waTop = 0, waRight = workW, waBottom = workH;
        string edge = CurrentSettings.BarEdge;
        switch (edge)
        {
            case "top": waTop = Math.Min(waBottom, waTop + WBarReserve); break;
            case "left": waLeft = Math.Min(waRight, waLeft + WBarReserve); break;
            case "right": waRight = Math.Max(waLeft, waRight - WBarReserve); break;
            default: waBottom = Math.Max(waTop, waBottom - WBarReserve); break;
        }
        if (CurrentSettings.StageManager)
        {
            if (ResolveStageOnRight(displays, display, CurrentSettings)) waRight = Math.Max(waLeft, waRight - WStageStrip);
            else waLeft = Math.Min(waRight, waLeft + WStageStrip);
        }
        int cols = Math.Max(1, (int)((waRight - waLeft - 2 * WMargin + WGap) / (WCell + WGap)));
        int rows = Math.Max(1, (int)((waBottom - waTop - 2 * WMargin + WGap) / (WCell + WGap)));
        double stageW = _orgStage.ActualWidth > 0 ? _orgStage.ActualWidth : 760;
        _orgStage.Height = Math.Clamp(Math.Round(stageW * workH / workW), 220, 560);
        double k = stageW / workW, kh = _orgStage.Height / workH;
        if (ContinuousCorners.Original(_orgStage) is not ImageBrush) _orgStage.Background = PhotoBrush();

        var tiles = new List<GlassTile>();
        var faces = new List<(string Kind, string Size, IReadOnlyList<string> Cities, GroupPreview Group)>();
        var cells = new List<(string Kind, string Size, int Col, int Row)>();
        double step = WCell + WGap;
        foreach (var (kind, size, col, row, cities, group) in RefitMapWidgets(rawAll, cols, rows))
        {
            if (kind != "deskbox") continue;
            var (wc, wr) = WidgetSpan(size);
            double w = wc * WCell + (wc - 1) * WGap, h = wr * WCell + (wr - 1) * WGap;
            if (group.RolledUp) h = WidgetFaces.GroupBarHeight;
            double left = CurrentSettings.WidgetsOnRight
                ? waRight - WMargin - col * step - w
                : waLeft + WMargin + col * step;
            double top = waTop + WMargin + row * step + group.Offset;
            tiles.Add(new GlassTile(left * k, top * kh, w * k, h * kh, Design.RadiusXl * Math.Min(k, kh)));
            faces.Add((kind, size, cities, group));
            cells.Add((kind, size, col, row));
        }
        var bar = WidgetMapBarTile(edge, stageW, _orgStage.Height, k, kh);
        _orgBoxes = tiles.Count;
        double stageH = _orgStage.Height, kk = Math.Min(k, kh);
        PostTiles(_orgMap, stageW, stageH, kk, [.. tiles, bar], null, frame =>
        {
            if (_orgStage == null || _orgMap == null) return;
            frame.Apply(_orgStage);
            _orgMap.Width = stageW;
            _orgMap.Height = stageH;
            _orgMap.Clip = new RectangleGeometry { Rect = new Rect(0, 0, stageW, stageH) };
            double pad = Math.Round(GlassSpec.InsetDip * kk * frame.Rs) / frame.Rs;
            foreach (var old in _orgCards) _orgMap.Children.Remove(old.View);
            _orgCards.Clear();
            for (int i = 0; i < tiles.Count; i++)
            {
                var t = tiles[i];
                var (kind, size, cities, group) = faces[i];
                var glass = new Image { Stretch = Stretch.Fill };
                var face = new Viewbox { Stretch = Stretch.Fill };
                var view = new Grid { IsHitTestVisible = false };
                view.Children.Add(glass);
                view.Children.Add(face);
                _orgMap.Children.Add(view);
                bool dark = frame.Lumas[i] > 0.5f;
                face.Child = WidgetFaces.Face(kind, size, dark, PhotoBrush(), CurrentSettings.WidgetMaterial, cities, CurrentSettings,
                                               group.Title, group.RolledUp, group.HideNames);
                ContinuousCorners.Install(face);
                glass.Source = frame.Overlay(i);
                view.Width = t.W + 2 * pad;
                view.Height = t.H + 2 * pad;
                face.Width = t.W;
                face.Height = t.H;
                face.Margin = new Thickness(pad);
                face.HorizontalAlignment = HorizontalAlignment.Left;
                face.VerticalAlignment = VerticalAlignment.Top;
                Canvas.SetLeft(view, t.X - pad);
                Canvas.SetTop(view, t.Y - pad);
                _orgCards.Add(new MapCard { Cell = cells[i], View = view, Glass = glass, Face = face, Tile = t, Dark = dark });
            }
            _orgBar ??= new Image { Stretch = Stretch.Fill, IsHitTestVisible = false };
            if (_orgBar.Parent == null) _orgMap.Children.Add(_orgBar);
            _orgBar.Source = frame.Overlay(tiles.Count);
            _orgBar.Width = bar.W + 2 * pad;
            _orgBar.Height = bar.H + 2 * pad;
            Canvas.SetLeft(_orgBar, bar.X - pad);
            Canvas.SetTop(_orgBar, bar.Y - pad);
            RefreshOrganizer();
        }, overlays: true, scaled: true, material: CurrentSettings.ForSurface(MaterialSurface.Widgets),
           lastMaterial: CurrentSettings.ForSurface(MaterialSurface.Taskbar));
        RefreshOrganizer();
    }

    private void ScheduleOrganizerRetry()
    {
        if (_orgRetryPending) return;
        _orgRetryPending = true;
        _ = Task.Delay(80).ContinueWith(_ => DispatcherQueue.TryEnqueue(() =>
        {
            _orgRetryPending = false;
            if (!_session.Closed && _page == OrganizerPage) ShowOrganizerMap();
        }), TaskScheduler.Default);
    }

    private void LoadOrganizer()
    {
        if (_orgSwitch == null) return;
        bool was = _loading;
        _loading = true;
        _orgSwitch.IsOn = CurrentSettings.DesktopOrganizer;
        _loading = was;
        RefreshOrganizer();
        _refreshRuleRows?.Invoke(); // the boxes may have changed while the page was away
    }

    // The picture follows the switch while it is still only an edit (nothing saved yet).
    private void RefreshOrganizer()
    {
        if (_orgStage == null || _orgMap == null || _orgCaption == null || _orgOffNote == null) return;
        bool on = CurrentSettings.DesktopOrganizer;
        _orgMap.Opacity = on ? 1 : 0.45;
        _orgOffNote.Visibility = on ? Visibility.Collapsed : Visibility.Visible;
        _orgCaption.Text = !on ? Loc.T("Off: the desktop stays as Windows shows it, with every icon in place.")
            : _orgBoxes == 0 ? Loc.T("Add a Storage box below.")
            : Loc.T("Drag a box to snap it to the widget grid. Click its title to collapse or expand it; right-click it to rename.");
    }
}
