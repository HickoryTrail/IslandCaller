using Avalonia.Threading;
using ClassIsland.Shared;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;
using ClassIsland.Core.Controls;
using IslandCaller.Helpers;
using IslandCaller.Models;
using IslandCaller.Views;
using Microsoft.Extensions.Logging;

namespace IslandCaller.Services;

internal class WindowsManager
{
    private readonly ILogger<WindowsManager> _logger;
    private readonly ScreenBrightnessHelper _screenBrightnessHelper;
    private readonly LiquidGlassRuntime _liquidGlassRuntime;
    private bool _isInitialized;
    private readonly Status _status;
    private readonly NativeGlass.Callback _callback;
    private bool _nativeMini;
    private long _showerId;

    public Window? HoverWindow { get; private set; }
    public Window? ShowerWindow { get; private set; }

    public WindowsManager(
        ILogger<WindowsManager> logger,
        ScreenBrightnessHelper screenBrightnessHelper,
        Status status, LiquidGlassRuntime liquidGlassRuntime)
    {
        _status = status;
        _callback = OnMiniAction;
        _logger = logger;
        _screenBrightnessHelper = screenBrightnessHelper;
        _liquidGlassRuntime = liquidGlassRuntime;
        _logger.LogTrace("WindowsManager created.");
    }

    internal void Initialize()
    {
        if (_isInitialized)
        {
            return;
        }

        _isInitialized = true;
        _status.PropertyChanged += (_, e) =>
        {
            if (e.PropertyName == nameof(Status.IsPluginReady))
                Dispatcher.UIThread.Post(() => { if (_nativeMini) ShowHoverWindow(); });
        };
        Settings.Instance.Hover.PropertyChanged += OnHoverSettingChanged;
        if (Settings.Instance.Hover.IsEnable)
        {
            ShowHoverWindow();
        }

        _logger.LogInformation("WindowsManager initialized.");
    }

    internal async Task ShowCallWindowAsync(string text, float duration, CancellationToken token)
    {
        _logger.LogInformation("Showing call window for {Duration} seconds with text: {Text}", duration, text);
        if (!Dispatcher.UIThread.CheckAccess())
        {
            await Dispatcher.UIThread.InvokeAsync(() => ShowCallWindowAsync(text, duration, token));
            return;
        }

        if (_liquidGlassRuntime.IsReady && Settings.Instance.Call.ShowerTheme == 1)
        {
            var result = NativeGlass.GlassShower(text);
            if (result >= 0)
            {
                var id = ++_showerId;
                try { await Task.Delay(TimeSpan.FromSeconds(duration), token); }
                catch (OperationCanceledException) { }
                finally
                {
                    if (_showerId == id) NativeGlass.GlassClose(1);
                }
                return;
            }
            _logger.LogWarning("原生展示窗口创建失败 {Result:X8}，使用 Fluent", result);
        }

        var icon = new FluentIcon
        {
            Glyph = "\uECF8",
            FontSize = 60,
            VerticalAlignment = Avalonia.Layout.VerticalAlignment.Center
        };
        var nameText = new TextBlock
        {
            Text = text,
            FontSize = 60,
            FontWeight = FontWeight.Bold,
            FontStretch = FontStretch.Expanded,
            Margin = new Thickness(15, 0, 0, 0),
            VerticalAlignment = Avalonia.Layout.VerticalAlignment.Center
        };
        var showPanel = new StackPanel
        {
            Orientation = Avalonia.Layout.Orientation.Horizontal,
            HorizontalAlignment = Avalonia.Layout.HorizontalAlignment.Center,
            VerticalAlignment = Avalonia.Layout.VerticalAlignment.Center,
            Margin = new Thickness(25, 0),
            Children = { icon, nameText }
        };

        var showerWindow = new FluentShower();
        showerWindow.WindowStartupLocation = WindowStartupLocation.Manual;
        showerWindow.SizeToContent = SizeToContent.Manual;
        ShowerWindow = showerWindow;

        showerWindow.Content = showPanel;

        showPanel.Measure(new Size(double.PositiveInfinity, double.PositiveInfinity));
        var screen = showerWindow.Screens.Primary;
        PixelRect? captureRect = null;
        if (screen is not null && showPanel.DesiredSize.Width > 0)
        {
            var scaling = screen.Scaling;
            var width = Math.Max(1, (int)Math.Ceiling(showPanel.DesiredSize.Width));
            var height = Math.Max(1, (int)Math.Ceiling(showerWindow.Height));
            showerWindow.Width = width;

            var widthPixels = Math.Max(1, (int)Math.Ceiling(width * scaling));
            var heightPixels = Math.Max(1, (int)Math.Ceiling(height * scaling));
            var workArea = screen.WorkingArea;
            var x = workArea.X + Math.Max(0, (workArea.Width - widthPixels) / 2);
            var y = workArea.Y + Math.Max(0, (workArea.Height - heightPixels) / 2);
            showerWindow.Position = new PixelPoint(x, y);
            captureRect = new PixelRect(x, y, widthPixels, heightPixels);
        }

        {
            var foreground = Brushes.Black;
            if (captureRect is PixelRect rect &&
                _screenBrightnessHelper.TryGetAverageRelativeLuminance(rect, out var luminance))
            {
                foreground = ScreenBrightnessHelper.GetRecommendedForeground(luminance) == Colors.White
                    ? Brushes.White
                    : Brushes.Black;
            }

            icon.Foreground = foreground;
            nameText.Foreground = foreground;
        }

        showerWindow.Show();
        try
        {
            await Task.Delay((int)(duration * 1000), token);
        }
        catch (OperationCanceledException)
        {
        }
        finally
        {
            showerWindow.Close();
            if (ReferenceEquals(ShowerWindow, showerWindow))
            {
                ShowerWindow = null;
            }
        }

        _logger.LogInformation("Call window closed for text: {Text}", text);
    }

    internal void ShowCallWindow(string text, float duration, CancellationToken token) => _ = ShowCallWindowAsync(text, duration, token);

    internal void ShowHoverWindow()
    {
        if (!Dispatcher.UIThread.CheckAccess())
        {
            Dispatcher.UIThread.Post(ShowHoverWindow);
            return;
        }
        var hover = Settings.Instance.Hover;
        if (_liquidGlassRuntime.IsReady && hover.HoverLayout == 2 && hover.HoverTheme == 1)
        {
            var result = NativeGlass.GlassMini(hover.Position.X, hover.Position.Y, hover.ScalingFactor,
                _status.IsPluginReady ? 1 : 0, _callback);
            if (result >= 0)
            {
                HoverWindow?.Close();
                HoverWindow = null;
                _nativeMini = true;
                return;
            }
            _logger.LogWarning("原生 Mini 创建失败 {Result:X8}，使用 Fluent", result);
        }
        CloseMini();
        HoverWindow ??= new HoverFluent();
        HoverWindow.Show();
    }

    private void OnMiniAction(int action, double x, double y)
    {
        Dispatcher.UIThread.Post(() =>
        {
            if (!_nativeMini) return;
            var hover = Settings.Instance.Hover;
            if (action == 3)
            {
                hover.Position.X = x;
                hover.Position.Y = y;
            }
            else if (_status.IsPluginReady)
            {
                if (action == 1) IAppHost.GetService<IslandCallerService.IslandCallerService>().ShowRandomStudent(1);
                if (action == 2) new PersonalCall().ShowNearMini(new PixelPoint((int)x, (int)y), hover.ScalingFactor);
            }
        });
    }

    private void CloseMini()
    {
        if (_nativeMini) NativeGlass.GlassClose(0);
        _nativeMini = false;
    }

    internal void CloseHoverWindow()
    {
        if (!Dispatcher.UIThread.CheckAccess())
        {
            Dispatcher.UIThread.Post(CloseHoverWindow);
            return;
        }
        CloseMini();
        HoverWindow?.Close();
        HoverWindow = null;
    }

    private void OnHoverSettingChanged(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        if (e.PropertyName is nameof(HoverSetting.HoverTheme) or nameof(HoverSetting.HoverLayout)
            or nameof(HoverSetting.ScalingFactor))
            Dispatcher.UIThread.Post(() =>
            {
                if (_nativeMini || HoverWindow?.IsVisible == true) ShowHoverWindow();
            });
    }
}
