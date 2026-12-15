using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace Atrium.Settings;

/// <summary>Start menu inspector options.</summary>
public sealed partial class StartInspector : UserControl
{
    private Func<BarSettings>? _settings;
    private Func<bool>? _isLoading;
    private Action? _onChanged;

    public StartInspector()
    {
        InitializeComponent();
    }

    internal void Bind(Func<BarSettings> settings, Func<bool> isLoading, Action onChanged)
    {
        _settings = settings;
        _isLoading = isLoading;
        _onChanged = onChanged;
    }

    internal void Load(BarSettings s)
    {
        ShowStartSwitch.IsOn = s.ShowStart;
        StartHideLabelsSwitch.IsOn = s.StartHideLabels;
        StartTraySwitch.IsOn = s.StartTray;
        StartStatusSwitch.IsOn = s.StartStatus;
        StartCenteredSwitch.IsOn = s.StartCentered;
        StartWithBarSwitch.IsOn = s.StartWithBar;
        (s.StartSize switch { "small" => StartSmall, "large" => StartLarge, "xlarge" => StartXLarge, _ => StartMedium }).IsChecked = true;
        (s.StartIcon switch { "small" => StartIconSmall, "large" => StartIconLarge, "xlarge" => StartIconXLarge, _ => StartIconMedium }).IsChecked = true;
    }

    private void Apply(Action<BarSettings> update)
    {
        if (_isLoading?.Invoke() != false || _settings == null) return;
        update(_settings());
        _onChanged?.Invoke();
    }

    private void OnStartToggled(object sender, RoutedEventArgs e) => Apply(s =>
    {
        s.ShowStart = ShowStartSwitch.IsOn;
        s.StartHideLabels = StartHideLabelsSwitch.IsOn;
        s.StartTray = StartTraySwitch.IsOn;
        s.StartStatus = StartStatusSwitch.IsOn;
        s.StartCentered = StartCenteredSwitch.IsOn;
        s.StartWithBar = StartWithBarSwitch.IsOn;
    });

    private void OnStartSizeChecked(object sender, RoutedEventArgs e)
    {
        if (sender is RadioButton { Tag: string tag }) Apply(s => s.StartSize = tag);
    }

    private void OnStartIconSizeChecked(object sender, RoutedEventArgs e)
    {
        if (sender is RadioButton { Tag: string tag }) Apply(s => s.StartIcon = tag);
    }
}
