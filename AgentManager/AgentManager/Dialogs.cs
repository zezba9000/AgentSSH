using System;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Styling;

namespace AgentManager;

internal static class Dialogs
{
    internal record Reply(string Password, string Host, int Port);

    internal static bool TryParseAddress(string? text, int defaultPort, out string host, out int port)
    {
        host = "";
        port = defaultPort;
        string address = text?.Trim() ?? "";
        if (address.StartsWith("tcp://", StringComparison.OrdinalIgnoreCase)) address = address[6..];
        if (address.EndsWith('/')) address = address[..^1];
        if (address.EndsWith(':') || address.IndexOfAny(['/', '\\', '@', '?', '#']) >= 0 ||
            !Uri.TryCreate("tcp://" + address, UriKind.Absolute, out var uri) ||
            uri.HostNameType is not (UriHostNameType.IPv4 or UriHostNameType.IPv6 or UriHostNameType.Dns))
            return false;
        host = uri.IdnHost;
        if (uri.Port != -1) port = uri.Port;
        return port is >= 1 and <= 65535;
    }

    public static Task<Reply?> Ask(Window owner, string title, string prompt, string action,
        bool password = true, bool confirm = false, int remotePort = 0)
    {
        var body = new StackPanel { Margin = new Thickness(24), Spacing = 12 };
        var dialog = new Window
        {
            Title = title, Icon = owner.Icon, Content = body, Width = 480, SizeToContent = SizeToContent.Height,
            CanResize = false, WindowStartupLocation = WindowStartupLocation.CenterOwner,
            RequestedThemeVariant = ThemeVariant.Dark
        };
        body.Children.Add(new TextBlock { Text = title, FontSize = 21, FontWeight = FontWeight.SemiBold });
        body.Children.Add(new ScrollViewer { MaxHeight = 180,
            Content = new TextBlock { Text = prompt, TextWrapping = TextWrapping.Wrap } });
        var address = new TextBox { PlaceholderText = $"203.0.113.10:{remotePort}" };
        if (remotePort != 0) body.Children.Add(address);
        var secret = new TextBox { PasswordChar = '●', PlaceholderText = "Password" };
        var repeat = new TextBox { PasswordChar = '●', PlaceholderText = "Repeat password" };
        if (password) body.Children.Add(secret);
        if (confirm) body.Children.Add(repeat);
        var error = new TextBlock { Foreground = Brushes.Salmon };
        body.Children.Add(error);
        var buttons = new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Right, Spacing = 10 };
        var cancel = new Button { Content = "Cancel", IsCancel = true };
        var ok = new Button { Content = action, IsDefault = true };
        cancel.Click += (_, _) => dialog.Close();
        ok.Click += (_, _) =>
        {
            string value = secret.Text ?? "";
            string host = "";
            int port = 0;
            if (remotePort != 0 && !TryParseAddress(address.Text, remotePort, out host, out port))
                error.Text = $"Enter an IP or host and port, e.g. 203.0.113.10:{remotePort}.";
            else if (password && (value.Length == 0 || System.Text.Encoding.UTF8.GetByteCount(value) > 4096))
                error.Text = "Enter a password of 1 to 4096 UTF-8 bytes.";
            else if (confirm && repeat.Text != value) error.Text = "The passwords do not match.";
            else dialog.Close(new Reply(value, host, port));
        };
        buttons.Children.Add(cancel);
        buttons.Children.Add(ok);
        body.Children.Add(buttons);
        dialog.Opened += (_, _) => (remotePort != 0 ? (Control)address : password ? secret : cancel).Focus();
        return dialog.ShowDialog<Reply?>(owner);
    }
}
