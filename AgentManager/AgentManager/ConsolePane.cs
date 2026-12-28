using System;
using System.Collections.Generic;
using System.Text;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Threading;

namespace AgentManager;

internal sealed class ConsolePane : Grid
{
    private readonly SelectableTextBlock text = new()
    {
        FontFamily = new FontFamily("Cascadia Mono,Consolas,Menlo,DejaVu Sans Mono,monospace"),
        FontSize = 14, Foreground = Brush.Parse("#D2E4F4"), TextWrapping = TextWrapping.Wrap
    };
    private readonly ScrollViewer viewer;
    private readonly StringBuilder buffer = new();
    private readonly List<string> history = [];
    private int position;
    private bool queued, sending;
    private readonly TextBox input = new() { PlaceholderText = "Type a command and press Enter" };
    private readonly Button send = new() { Content = "Send" };
    public AsshClient? Client { get; set; }

    public ConsolePane(bool interactive)
    {
        RowDefinitions = new("*,Auto");
        viewer = new ScrollViewer { Content = text, Padding = new Thickness(12),
            HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled, Background = Brush.Parse("#0D121A") };
        Children.Add(viewer);
        if (!interactive) return;
        var controls = new Grid { ColumnDefinitions = new("*,Auto"), ColumnSpacing = 8, Margin = new Thickness(0,8,0,0) };
        SetRow(controls, 1);
        SetColumn(send, 1);
        controls.Children.Add(input);
        controls.Children.Add(send);
        Children.Add(controls);
        send.Click += async (_, _) => await Submit();
        input.KeyDown += async (_, e) =>
        {
            if (e.Key == Key.Enter) { e.Handled = true; await Submit(); }
            if (e.Key is not (Key.Up or Key.Down)) return;
            e.Handled = true;
            position = Math.Clamp(position + (e.Key == Key.Up ? -1 : 1), 0, history.Count);
            input.Text = position < history.Count ? history[position] : "";
            input.CaretIndex = input.Text.Length;
        };
        Ready(false);
    }

    public void Ready(bool connected) => input.IsEnabled = send.IsEnabled = connected;

    private async Task Submit()
    {
        var line = input.Text;
        if (Client == null || string.IsNullOrWhiteSpace(line) || sending) return;
        sending = true;
        try
        {
            input.Text = "";
            history.Add(line);
            if (history.Count > 100) history.RemoveAt(0);
            position = history.Count;
            await Client.Send(line);
            input.Focus();
        }
        catch (Exception e) { Append(e.Message + "\n"); }
        finally { sending = false; }
    }

    // Coalesce streamed writes and cap scrollback even for a very noisy command.
    public void Append(string chunk)
    {
        buffer.Append(chunk);
        if (buffer.Length > 131072) buffer.Remove(0, buffer.Length - 98304);
        if (queued) return;
        queued = true;
        DispatcherTimer.RunOnce(() =>
        {
            queued = false;
            bool atEnd = viewer.Extent.Height - viewer.Offset.Y <= viewer.Viewport.Height + 4;
            text.Text = buffer.ToString();
            if (atEnd) Dispatcher.UIThread.Post(viewer.ScrollToEnd, DispatcherPriority.Loaded);
        }, TimeSpan.FromMilliseconds(60));
    }
}
